// VibeZoo native -- Win32 shell-free process execution with per-run Job Objects.
#include "process.hpp"

#include <algorithm>
#include <chrono>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <thread>

#include "platform/platform.hpp"

#ifndef _WIN32
// POSIX posix_spawn backend lands with Phase 3/4; kept a compiling stub.
namespace vibezoo::platform {

std::wstring resolve_executable(const std::wstring&) { return {}; }

std::wstring quote_argument(std::wstring_view) { return {}; }

void register_process_job() {}

ProcessResult ProcessRunner::run(const ProcessSpec&) {
    throw std::runtime_error("platform::ProcessRunner is not implemented on this platform");
}

}  // namespace vibezoo::platform

#else  // _WIN32

#include <windows.h>

namespace vibezoo::platform {

namespace {

// Root job created once; every per-run job is nested inside it so closing the
// root handle at process exit still tears down all descendants.
HANDLE root_job() {
    static HANDLE job = [] {
        HANDLE j = ::CreateJobObjectW(nullptr, nullptr);
        if (j != nullptr) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
            info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            ::SetInformationJobObject(j, JobObjectExtendedLimitInformation, &info,
                                      sizeof(info));
        }
        return j;
    }();
    return job;
}

bool is_absolute_path(const std::wstring& command) {
    if (command.empty()) return false;
    // "X:\..." / "X:/..." (drive + rooted) or UNC "\\server\share".
    if (command.size() >= 3 && command[1] == L':' &&
        (command[2] == L'\\' || command[2] == L'/')) {
        return true;
    }
    if (command.size() >= 2 && command[0] == L'\\' && command[1] == L'\\') return true;
    return false;
}

struct PipePair {
    HANDLE read = nullptr;
    HANDLE write = nullptr;
};

bool create_pipe(PipePair& pair) {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;  // child inherits the write end
    sa.lpSecurityDescriptor = nullptr;
    if (::CreatePipe(&pair.read, &pair.write, &sa, 0) == 0) return false;
    // parent read end must NOT leak into grandchildren
    if (::SetHandleInformation(pair.read, HANDLE_FLAG_INHERIT, 0) == 0) {
        ::CloseHandle(pair.read);
        ::CloseHandle(pair.write);
        pair.read = pair.write = nullptr;
        return false;
    }
    return true;
}

void drain_thread(HANDLE read, std::size_t cap, std::string& sink) {
    char buf[8192];
    while (true) {
        DWORD got = 0;
        if (::ReadFile(read, buf, sizeof(buf), &got, nullptr) == 0 || got == 0) break;
        if (sink.size() < cap) {
            const std::size_t room = cap - sink.size();
            sink.append(buf, buf + std::min<std::size_t>(room, got));
        }
        // beyond the cap: keep reading (discarding) so the child never blocks
    }
}

}  // namespace

void register_process_job() {
    HANDLE root = root_job();
    if (root == nullptr) return;
    // Put the server process itself in the root job (best effort): per-run
    // jobs then nest under it automatically (Windows 8+ nested jobs), so
    // KILL_ON_JOB_CLOSE on the root handle tears down every descendant when
    // vibezoo exits, while each run() timeout still kills only its own job.
    ::AssignProcessToJobObject(root, ::GetCurrentProcess());
}

std::wstring resolve_executable(const std::wstring& name) {
    if (name.empty()) return {};
    // Already absolute (callers pass a known absolute path): keep as-is.
    if (is_absolute_path(name)) return name;

    std::wstring file_name = name;
    if (file_name.find(L'.') == std::wstring::npos) file_name += L".exe";

    // Enumerate PATH directories explicitly. GetEnvironmentVariableW is
    // case-insensitive on Windows; the CWD and the app dir are never probed.
    const DWORD needed = ::GetEnvironmentVariableW(L"PATH", nullptr, 0);
    std::wstring path_value;
    if (needed > 0) {
        path_value.resize(needed);
        const DWORD written =
            ::GetEnvironmentVariableW(L"PATH", path_value.data(), needed);
        if (written == 0) path_value.clear();
        while (!path_value.empty() && path_value.back() == L'\0') path_value.pop_back();
    }

    std::wstring cwd;
    {
        DWORD n = ::GetCurrentDirectoryW(0, nullptr);
        if (n > 0) {
            cwd.resize(n);
            n = ::GetCurrentDirectoryW(n, cwd.data());
            cwd.resize(n);
        }
    }
    auto fold = [](std::wstring s) {
        for (wchar_t& c : s) c = static_cast<wchar_t>(::towlower(c));
        return s;
    };
    const std::wstring folded_cwd = fold(cwd);
    auto is_cwd = [&](const std::wstring& dir) {
        std::wstring d = dir;
        while (!d.empty() && (d.back() == L'\\' || d.back() == L'/')) d.pop_back();
        return !folded_cwd.empty() && fold(d) == folded_cwd;
    };

    auto probe = [&](const std::wstring& dir, std::wstring& out) -> bool {
        if (dir.empty()) return false;
        std::wstring candidate = dir;
        if (candidate.back() != L'\\' && candidate.back() != L'/') candidate.push_back(L'\\');
        candidate += file_name;
        const DWORD attrs = ::GetFileAttributesW(candidate.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) return false;
        if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) return false;
        wchar_t full[MAX_PATH * 4];
        const DWORD len = ::GetFullPathNameW(candidate.c_str(), static_cast<DWORD>(std::size(full)),
                                             full, nullptr);
        if (len == 0 || len >= std::size(full)) return false;
        out.assign(full, len);
        return true;
    };

    std::size_t start = 0;
    while (start <= path_value.size()) {
        const std::size_t semi = path_value.find(L';', start);
        std::wstring dir = path_value.substr(start, semi == std::wstring::npos ? std::wstring::npos
                                                                                 : semi - start);
        // quoted PATH entries (e.g. "C:\Program Files\...")
        if (dir.size() >= 2 && dir.front() == L'"' && dir.back() == L'"') {
            dir = dir.substr(1, dir.size() - 2);
        }
        while (!dir.empty() && (dir.front() == L' ' || dir.front() == L'\t')) dir.erase(dir.begin());
        while (!dir.empty() && (dir.back() == L' ' || dir.back() == L'\t')) dir.pop_back();
        // Only absolute PATH entries are probed: a relative entry (".", "bin")
        // would resolve against the workspace CWD, the very thing this
        // resolver exists to avoid.
        if (!dir.empty() && is_absolute_path(dir) && !is_cwd(dir)) {
            std::wstring resolved;
            if (probe(dir, resolved)) return resolved;
        }
        if (semi == std::wstring::npos) break;
        start = semi + 1;
    }

    // Fallback: well-known System directories (never CWD-relative).
    for (const wchar_t* env_name : {L"SystemRoot", L"windir"}) {
        const DWORD n = ::GetEnvironmentVariableW(env_name, nullptr, 0);
        if (n == 0) continue;
        std::wstring root(n, L'\0');
        const DWORD w = ::GetEnvironmentVariableW(env_name, root.data(), n);
        if (w == 0) continue;
        while (!root.empty() && root.back() == L'\0') root.pop_back();
        for (const wchar_t* sub : {L"\\System32", L"\\Sysnative", L""}) {
            std::wstring resolved;
            if (probe(root + sub, resolved)) return resolved;
        }
    }
    return {};
}

std::wstring quote_argument(std::wstring_view arg) {
    if (arg.find(L'\0') != std::wstring_view::npos ||
        arg.find(L'\r') != std::wstring_view::npos ||
        arg.find(L'\n') != std::wstring_view::npos) {
        throw std::invalid_argument("process argument contains forbidden control character");
    }
    const bool needs_quotes =
        arg.empty() ||
        arg.find_first_of(L" \t\"") != std::wstring_view::npos;
    if (!needs_quotes) return std::wstring(arg);

    std::wstring out;
    out.reserve(arg.size() + 2);
    out.push_back(L'"');
    std::size_t i = 0;
    const std::size_t n = arg.size();
    while (i < n) {
        std::size_t backslashes = 0;
        while (i < n && arg[i] == L'\\') {
            ++backslashes;
            ++i;
        }
        if (i == n) {
            out.append(backslashes * 2, L'\\');  // before the closing quote
            break;
        }
        if (arg[i] == L'"') {
            out.append(backslashes * 2 + 1, L'\\');  // 2N+1 before literal quote
            out.push_back(L'"');
            ++i;
        } else {
            out.append(backslashes, L'\\');
            out.push_back(arg[i]);
            ++i;
        }
    }
    out.push_back(L'"');
    return out;
}

ProcessResult ProcessRunner::run(const ProcessSpec& spec) {
    if (spec.command.empty()) throw std::invalid_argument("empty process command");
    // Fail closed on bare names: CreateProcessW would otherwise search the
    // application dir and the process CWD first (planted git.exe = RCE).
    if (!is_absolute_path(spec.command)) {
        throw std::runtime_error("process command must be an absolute path (resolve_executable): " +
                                 utf16_to_utf8(spec.command));
    }

    // Build the command line: command token + quoted args (CreateProcessW
    // parses it back via CommandLineToArgvW rules, so the command itself must
    // be quoted the same way when it contains spaces).
    std::wstring cmdline = quote_argument(spec.command);
    for (const std::wstring& a : spec.args) {
        cmdline.push_back(L' ');
        cmdline += quote_argument(a);
    }

    PipePair out_pipe;
    PipePair err_pipe;
    if (!create_pipe(out_pipe) || !create_pipe(err_pipe)) {
        if (out_pipe.read) ::CloseHandle(out_pipe.read);
        if (out_pipe.write) ::CloseHandle(out_pipe.write);
        if (err_pipe.read) ::CloseHandle(err_pipe.read);
        if (err_pipe.write) ::CloseHandle(err_pipe.write);
        throw std::runtime_error("CreatePipe failed for child process");
    }

    // Child stdin: NUL device by default (never the parent's MCP stdin pipe,
    // which grandchild git hooks could otherwise read), or a pipe carrying
    // explicit stdin_data.
    HANDLE stdin_child = INVALID_HANDLE_VALUE;
    HANDLE stdin_parent_write = nullptr;
    std::thread stdin_writer;
    if (spec.stdin_data.has_value()) {
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        if (::CreatePipe(&stdin_child, &stdin_parent_write, &sa, 0) != 0) {
            ::SetHandleInformation(stdin_parent_write, HANDLE_FLAG_INHERIT, 0);
        } else {
            stdin_child = INVALID_HANDLE_VALUE;
            stdin_parent_write = nullptr;
        }
    }
    HANDLE nul_stdin = INVALID_HANDLE_VALUE;
    if (stdin_child == INVALID_HANDLE_VALUE) {
        nul_stdin = ::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (nul_stdin == INVALID_HANDLE_VALUE) {
            ::CloseHandle(out_pipe.read);
            ::CloseHandle(out_pipe.write);
            ::CloseHandle(err_pipe.read);
            ::CloseHandle(err_pipe.write);
            throw std::runtime_error("cannot open NUL device for child stdin");
        }
        ::SetHandleInformation(nul_stdin, HANDLE_FLAG_INHERIT, TRUE);
        stdin_child = nul_stdin;
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = stdin_child;
    si.hStdOutput = out_pipe.write;
    si.hStdError = err_pipe.write;

    // Inherit ONLY the three child-side pipe handles (no MCP stdin leak).
    HANDLE inherit_list[3] = {stdin_child, out_pipe.write, err_pipe.write};
    SIZE_T attr_size = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    std::vector<unsigned char> attr_storage(attr_size);
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = attr_size > 0
        ? reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_storage.data())
        : nullptr;
    bool attrs_ok = attrs != nullptr && ::InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size) != 0;
    if (attrs_ok) {
        attrs_ok = ::UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                               inherit_list, sizeof(inherit_list), nullptr,
                                               nullptr) != 0;
        if (!attrs_ok) {
            ::DeleteProcThreadAttributeList(attrs);
        }
    }
    // Fallback when the attribute list cannot be built: temporarily hide the
    // parent's own std handles from inheritance for the duration of the call.
    HANDLE hidden[3] = {INVALID_HANDLE_VALUE, INVALID_HANDLE_VALUE, INVALID_HANDLE_VALUE};
    bool hidden_flags[3] = {false, false, false};
    if (!attrs_ok) {
        attrs = nullptr;
        const DWORD ids[3] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
        for (int k = 0; k < 3; ++k) {
            HANDLE h = ::GetStdHandle(ids[k]);
            DWORD flags = 0;
            if (h != nullptr && h != INVALID_HANDLE_VALUE &&
                ::GetHandleInformation(h, &flags) != 0 && (flags & HANDLE_FLAG_INHERIT) != 0) {
                if (::SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0) != 0) {
                    hidden[k] = h;
                    hidden_flags[k] = true;
                }
            }
        }
    }

    PROCESS_INFORMATION pi{};
    const DWORD base_creation = CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT;
    const DWORD creation =
        attrs != nullptr ? (base_creation | EXTENDED_STARTUPINFO_PRESENT) : base_creation;
    STARTUPINFOEXW six{};
    six.StartupInfo = si;
    six.StartupInfo.cb = static_cast<DWORD>(sizeof(STARTUPINFOEXW));  // required with EXTENDED_STARTUPINFO_PRESENT
    six.lpAttributeList = attrs;
    const BOOL ok = ::CreateProcessW(
        nullptr, cmdline.data(), nullptr, nullptr, TRUE, creation, nullptr,
        spec.cwd.has_value() ? spec.cwd->c_str() : nullptr,
        attrs != nullptr ? reinterpret_cast<LPSTARTUPINFOW>(&six) : &si, &pi);

    // parent copies of the child-side pipe ends are closed immediately
    ::CloseHandle(out_pipe.write);
    ::CloseHandle(err_pipe.write);
    if (nul_stdin != INVALID_HANDLE_VALUE) ::CloseHandle(nul_stdin);
    if (attrs != nullptr) ::DeleteProcThreadAttributeList(attrs);
    for (int k = 0; k < 3; ++k) {
        if (hidden_flags[k]) ::SetHandleInformation(hidden[k], HANDLE_FLAG_INHERIT, TRUE);
    }

    if (!ok) {
        if (stdin_child != INVALID_HANDLE_VALUE && stdin_child != nul_stdin) {
            ::CloseHandle(stdin_child);
        }
        if (stdin_parent_write != nullptr) ::CloseHandle(stdin_parent_write);
        ::CloseHandle(out_pipe.read);
        ::CloseHandle(err_pipe.read);
        throw std::runtime_error("CreateProcessW failed for: " +
                                 utf16_to_utf8(spec.command));
    }

    ::ResumeThread(pi.hThread);
    ::CloseHandle(pi.hThread);
    if (stdin_child != INVALID_HANDLE_VALUE && stdin_child != nul_stdin) {
        ::CloseHandle(stdin_child);  // parent copy of the child-side read end
    }
    if (stdin_parent_write != nullptr && spec.stdin_data.has_value()) {
        const std::string data = *spec.stdin_data;
        stdin_writer = std::thread([h = stdin_parent_write, data] {
            std::size_t written = 0;
            while (written < data.size()) {
                DWORD chunk = 0;
                if (::WriteFile(h, data.data() + written,
                                static_cast<DWORD>(data.size() - written), &chunk, nullptr) == 0 ||
                    chunk == 0) {
                    break;
                }
                written += chunk;
            }
            ::CloseHandle(h);
        });
        stdin_parent_write = nullptr;  // owned by writer thread
    }

    // Per-run job with KILL_ON_JOB_CLOSE: one run() timeout kills only this
    // run's tree (concurrent children of another run() are untouched), and
    // Windows closes every handle at process exit, which still tears down all
    // descendants when vibezoo dies.
    HANDLE job = ::CreateJobObjectW(nullptr, nullptr);
    if (job != nullptr) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        ::SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof(info));
    }
    bool assigned = false;
    if (job != nullptr) {
        assigned = ::AssignProcessToJobObject(job, pi.hProcess) != 0;
        if (!assigned) {
            ::CloseHandle(job);
            job = nullptr;
        }
    }

    ProcessResult result;
    std::thread out_reader(drain_thread, out_pipe.read, spec.max_output_bytes,
                           std::ref(result.stdout_text));
    std::thread err_reader(drain_thread, err_pipe.read, spec.max_output_bytes,
                           std::ref(result.stderr_text));

    const DWORD wait = ::WaitForSingleObject(pi.hProcess, spec.timeout_ms);
    if (wait == WAIT_TIMEOUT) {
        result.timed_out = true;
        if (assigned) {
            ::TerminateJobObject(job, 1);  // kill this run's whole child tree
        } else {
            ::TerminateProcess(pi.hProcess, 1);  // fallback: AssignProcessToJobObject failed
        }
        ::WaitForSingleObject(pi.hProcess, 5000);
    }

    // A grandchild that survived (e.g. detached from the job, or a hook that
    // outlives git) can hold the pipe write ends open forever, leaving the
    // reader threads blocked in ReadFile long after the child exited. Give
    // them a short grace period for the natural EOF, then CancelSynchronousIo
    // (the documented way to abort a stuck synchronous ReadFile) in a bounded
    // retry loop, and only close the pipe handles after the threads exit.
    const HANDLE out_thread = out_reader.native_handle();
    const HANDLE err_thread = err_reader.native_handle();
    if (!result.timed_out) {
        ::WaitForSingleObject(out_thread, 250);
        ::WaitForSingleObject(err_thread, 250);
    }
    for (int attempt = 0; attempt < 20; ++attempt) {
        const bool out_done = ::WaitForSingleObject(out_thread, 0) == WAIT_OBJECT_0;
        const bool err_done = ::WaitForSingleObject(err_thread, 0) == WAIT_OBJECT_0;
        if (out_done && err_done) break;
        if (!out_done) ::CancelSynchronousIo(out_thread);
        if (!err_done) ::CancelSynchronousIo(err_thread);
        ::WaitForSingleObject(out_thread, 50);
        ::WaitForSingleObject(err_thread, 50);
    }
    if (out_reader.joinable()) out_reader.join();
    if (err_reader.joinable()) err_reader.join();
    if (out_pipe.read != nullptr) ::CloseHandle(out_pipe.read);
    if (err_pipe.read != nullptr) ::CloseHandle(err_pipe.read);
    if (stdin_writer.joinable()) stdin_writer.join();
    if (stdin_parent_write != nullptr) ::CloseHandle(stdin_parent_write);
    if (job != nullptr) ::CloseHandle(job);  // KILL_ON_JOB_CLOSE reaps stragglers

    DWORD code = 0;
    ::GetExitCodeProcess(pi.hProcess, &code);
    result.exit_code = static_cast<std::uint32_t>(code);
    ::CloseHandle(pi.hProcess);
    return result;
}

}  // namespace vibezoo::platform

#endif  // _WIN32
