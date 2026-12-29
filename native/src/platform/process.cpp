// VibeZoo native -- Win32 shell-free process execution with per-run Job Objects.
#include "process.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cwctype>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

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

// Owning wrapper for a Win32 HANDLE. Closes on scope exit so every error path
// (CreatePipe/SetInformation/Assign/Resume/thread-creation failures) leaks
// nothing. Never stores INVALID_HANDLE_VALUE.
class UniqueHandle {
public:
    UniqueHandle() = default;
    ~UniqueHandle() { reset(); }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;

    HANDLE get() const { return handle_; }
    bool valid() const { return handle_ != nullptr; }

    void reset(HANDLE next = nullptr) {
        if (handle_ != nullptr) ::CloseHandle(handle_);
        handle_ = next;
    }
    HANDLE release() {
        HANDLE released = handle_;
        handle_ = nullptr;
        return released;
    }

private:
    HANDLE handle_ = nullptr;
};

struct PipePair {
    UniqueHandle read;
    UniqueHandle write;
};

bool create_pipe(PipePair& pair) {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;  // child inherits the write end
    sa.lpSecurityDescriptor = nullptr;
    HANDLE read_end = nullptr;
    HANDLE write_end = nullptr;
    if (::CreatePipe(&read_end, &write_end, &sa, 0) == 0) return false;
    pair.read.reset(read_end);
    pair.write.reset(write_end);
    // parent read end must NOT leak into grandchildren
    if (::SetHandleInformation(pair.read.get(), HANDLE_FLAG_INHERIT, 0) == 0) {
        pair.read.reset();
        pair.write.reset();
        return false;
    }
    return true;
}

// Aborts a thread stuck in synchronous pipe I/O (ReadFile/WriteFile) with the
// documented cancellation API, then joins it. Bounded so a stubborn kernel
// wait can never turn into an unbounded join.
class ThreadGuard {
public:
    ThreadGuard() = default;
    ~ThreadGuard() {
        if (!thread_.joinable()) return;
        cancel_synchronous();
        thread_.join();
    }
    ThreadGuard(const ThreadGuard&) = delete;
    ThreadGuard& operator=(const ThreadGuard&) = delete;

    template <typename Fn, typename... Args>
    void start(Fn&& fn, Args&&... args) {
        thread_ = std::thread(std::forward<Fn>(fn), std::forward<Args>(args)...);
    }
    bool joinable() const { return thread_.joinable(); }
    HANDLE native_handle() { return thread_.native_handle(); }
    void join() {
        if (thread_.joinable()) thread_.join();
    }
    // Bounded CancelSynchronousIo retry loop until the thread signal is set.
    void cancel_synchronous() {
        if (!thread_.joinable()) return;
        const HANDLE th = thread_.native_handle();
        for (int attempt = 0; attempt < 20; ++attempt) {
            if (::WaitForSingleObject(th, 0) == WAIT_OBJECT_0) break;
            ::CancelSynchronousIo(th);
            ::WaitForSingleObject(th, 50);
        }
    }

private:
    std::thread thread_;
};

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

// Environment allowlist for child processes (inherit_secrets == false).
// Deliberately excludes every credential-bearing variable (EXA_API_KEY,
// AWS_*, GITHUB_*, OPENAI_*, ANTHROPIC_*, *_TOKEN, *_SECRET, *_KEY).
constexpr const wchar_t* const kAllowedEnvNames[] = {
    L"PATH",         L"PATHEXT",   L"SystemRoot", L"ComSpec", L"TEMP",
    L"TMP",          L"USERPROFILE", L"HOME",     L"APPDATA", L"LOCALAPPDATA",
    L"ProgramFiles", L"ProgramFiles(x86)", L"NUMBER_OF_PROCESSORS", L"LANG",
    L"LC_ALL",       L"TESSDATA_PREFIX", L"GOPATH", L"GOROOT", L"GOCACHE",
    L"NODE_PATH",
};

bool env_name_equal(std::wstring_view a, std::wstring_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (::towlower(a[i]) != ::towlower(b[i])) return false;
    }
    return true;
}

bool env_name_less(const std::wstring& a, const std::wstring& b) {
    const std::size_t n = std::min(a.size(), b.size());
    for (std::size_t i = 0; i < n; ++i) {
        const wint_t la = ::towlower(a[i]);
        const wint_t lb = ::towlower(b[i]);
        if (la != lb) return la < lb;
    }
    return a.size() < b.size();
}

std::optional<std::wstring> read_env_value(const wchar_t* name) {
    const DWORD needed = ::GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) return std::nullopt;
    std::wstring value(needed, L'\0');
    const DWORD written = ::GetEnvironmentVariableW(name, value.data(), needed);
    if (written == 0 || written >= needed) return std::nullopt;
    value.resize(written);
    return value;
}

void upsert_env(std::vector<std::pair<std::wstring, std::wstring>>& entries,
                const std::wstring& name, const std::wstring& value) {
    for (auto& entry : entries) {
        if (env_name_equal(entry.first, name)) {
            entry.second = value;
            return;
        }
    }
    entries.emplace_back(name, value);
}

std::vector<std::pair<std::wstring, std::wstring>> collect_parent_environment() {
    std::vector<std::pair<std::wstring, std::wstring>> entries;
    LPWCH block = ::GetEnvironmentStringsW();
    if (block == nullptr) return entries;
    for (const wchar_t* p = block; *p != L'\0';) {
        const std::wstring_view entry(p);
        p += entry.size() + 1;
        // Keep per-drive pseudo variables ("=C:=C:\...") intact; normal names
        // are split at the first '='.
        const std::size_t eq = entry.front() == L'=' ? entry.find(L'=', 1) : entry.find(L'=');
        if (eq == std::wstring_view::npos || eq == 0) continue;
        entries.emplace_back(std::wstring(entry.substr(0, eq)),
                             std::wstring(entry.substr(eq + 1)));
    }
    ::FreeEnvironmentStringsW(block);
    return entries;
}

// Builds a UTF-16 environment block for CREATE_UNICODE_ENVIRONMENT.
// inherit_secrets=false starts from the allowlist only; true starts from the
// full parent block (only used when extra_env is also set). extra_env is
// merged on top in both modes and wins on name collisions.
std::vector<wchar_t> build_environment_block(const ProcessSpec& spec) {
    std::vector<std::pair<std::wstring, std::wstring>> entries;
    if (spec.inherit_secrets) {
        entries = collect_parent_environment();
    } else {
        for (const wchar_t* name : kAllowedEnvNames) {
            if (const auto value = read_env_value(name)) {
                entries.emplace_back(name, *value);
            }
        }
    }
    for (const auto& [name, value] : spec.extra_env) {
        if (name.empty() || name.front() == L'=' || name.find(L'=') != std::wstring::npos ||
            name.find(L'\0') != std::wstring::npos || value.find(L'\0') != std::wstring::npos) {
            throw std::invalid_argument("invalid extra_env entry for child process");
        }
        upsert_env(entries, name, value);
    }
    std::sort(entries.begin(), entries.end(),
              [](const auto& a, const auto& b) { return env_name_less(a.first, b.first); });

    std::vector<wchar_t> block;
    for (const auto& [name, value] : entries) {
        block.insert(block.end(), name.begin(), name.end());
        block.push_back(L'=');
        block.insert(block.end(), value.begin(), value.end());
        block.push_back(L'\0');
    }
    if (block.empty()) block.push_back(L'\0');
    block.push_back(L'\0');
    return block;
}

// Owns a PROC_THREAD_ATTRIBUTE_LIST built for the STARTUPINFOEX path.
class ProcAttrList {
public:
    ProcAttrList() = default;
    ~ProcAttrList() { reset(); }
    ProcAttrList(const ProcAttrList&) = delete;
    ProcAttrList& operator=(const ProcAttrList&) = delete;

    // Builds a 1-attribute list; returns nullptr when the OS refuses.
    LPPROC_THREAD_ATTRIBUTE_LIST create() {
        SIZE_T attr_size = 0;
        ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
        if (attr_size == 0) return nullptr;
        storage_.resize(attr_size);
        list_ = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage_.data());
        if (::InitializeProcThreadAttributeList(list_, 1, 0, &attr_size) == 0) {
            list_ = nullptr;
            return nullptr;
        }
        initialized_ = true;
        return list_;
    }
    void reset() {
        if (initialized_) ::DeleteProcThreadAttributeList(list_);
        initialized_ = false;
        list_ = nullptr;
    }

private:
    std::vector<unsigned char> storage_;
    LPPROC_THREAD_ATTRIBUTE_LIST list_ = nullptr;
    bool initialized_ = false;
};

// Hides the parent's inheritable std handles for the duration of
// CreateProcessW when PROC_THREAD_ATTRIBUTE_HANDLE_LIST is unavailable.
class StdHandleHider {
public:
    StdHandleHider() = default;
    ~StdHandleHider() { restore(); }
    StdHandleHider(const StdHandleHider&) = delete;
    StdHandleHider& operator=(const StdHandleHider&) = delete;

    void hide() {
        const DWORD ids[3] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
        for (int k = 0; k < 3; ++k) {
            HANDLE h = ::GetStdHandle(ids[k]);
            DWORD flags = 0;
            if (h != nullptr && h != INVALID_HANDLE_VALUE &&
                ::GetHandleInformation(h, &flags) != 0 && (flags & HANDLE_FLAG_INHERIT) != 0) {
                if (::SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0) != 0) {
                    hidden_[k] = h;
                    hidden_flags_[k] = true;
                }
            }
        }
    }
    void restore() {
        for (int k = 0; k < 3; ++k) {
            if (hidden_flags_[k]) ::SetHandleInformation(hidden_[k], HANDLE_FLAG_INHERIT, TRUE);
            hidden_flags_[k] = false;
        }
    }

private:
    HANDLE hidden_[3] = {nullptr, nullptr, nullptr};
    bool hidden_flags_[3] = {false, false, false};
};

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
    // Reject relative path separators (e.g. "..\evil.exe", "sub/tool") so
    // they can never be appended to PATH directories.
    if (name.find(L'\\') != std::wstring::npos || name.find(L'/') != std::wstring::npos) {
        return {};
    }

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

    // Child environment: allowlist by default; the full parent block only
    // when explicitly requested and no extras need merging (nullptr inherits).
    std::vector<wchar_t> env_block;
    LPVOID env_ptr = nullptr;
    if (!(spec.inherit_secrets && spec.extra_env.empty())) {
        env_block = build_environment_block(spec);
        env_ptr = env_block.data();
    }

    PipePair out_pipe;
    PipePair err_pipe;
    if (!create_pipe(out_pipe) || !create_pipe(err_pipe)) {
        throw std::runtime_error("CreatePipe failed for child process");
    }

    // Child stdin: NUL device by default (never the parent's MCP stdin pipe,
    // which grandchild git hooks could otherwise read), or a pipe carrying
    // explicit stdin_data. A failed pipe creation is fatal (no silent NUL
    // fallback that would drop the payload).
    UniqueHandle stdin_child;
    UniqueHandle stdin_write;
    if (spec.stdin_data.has_value()) {
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        HANDLE read_end = nullptr;
        HANDLE write_end = nullptr;
        if (::CreatePipe(&read_end, &write_end, &sa, 0) == 0) {
            throw std::runtime_error("CreatePipe failed for child process stdin");
        }
        stdin_child.reset(read_end);
        stdin_write.reset(write_end);
        if (::SetHandleInformation(write_end, HANDLE_FLAG_INHERIT, 0) == 0) {
            throw std::runtime_error("SetHandleInformation failed for child stdin pipe");
        }
    } else {
        HANDLE nul = ::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (nul == INVALID_HANDLE_VALUE) {
            throw std::runtime_error("cannot open NUL device for child stdin");
        }
        if (::SetHandleInformation(nul, HANDLE_FLAG_INHERIT, TRUE) == 0) {
            ::CloseHandle(nul);
            throw std::runtime_error("cannot make NUL device inheritable for child stdin");
        }
        stdin_child.reset(nul);
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = stdin_child.get();
    si.hStdOutput = out_pipe.write.get();
    si.hStdError = err_pipe.write.get();

    // Inherit ONLY the three child-side pipe handles (no MCP stdin leak).
    HANDLE inherit_list[3] = {stdin_child.get(), out_pipe.write.get(), err_pipe.write.get()};
    ProcAttrList attr_list;
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = attr_list.create();
    bool attrs_ok = false;
    if (attrs != nullptr) {
        attrs_ok = ::UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                               inherit_list, sizeof(inherit_list), nullptr,
                                               nullptr) != 0;
        if (!attrs_ok) {
            attr_list.reset();
            attrs = nullptr;
        }
    }
    // Fallback when the attribute list cannot be built: temporarily hide the
    // parent's own std handles from inheritance for the duration of the call.
    StdHandleHider hider;
    if (!attrs_ok) hider.hide();

    PROCESS_INFORMATION pi{};
    const DWORD base_creation = CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT;
    const DWORD creation =
        attrs != nullptr ? (base_creation | EXTENDED_STARTUPINFO_PRESENT) : base_creation;
    STARTUPINFOEXW six{};
    six.StartupInfo = si;
    six.StartupInfo.cb = static_cast<DWORD>(sizeof(STARTUPINFOEXW));  // required with EXTENDED_STARTUPINFO_PRESENT
    six.lpAttributeList = attrs;
    const BOOL ok = ::CreateProcessW(
        nullptr, cmdline.data(), nullptr, nullptr, TRUE, creation, env_ptr,
        spec.cwd.has_value() ? spec.cwd->c_str() : nullptr,
        attrs != nullptr ? reinterpret_cast<LPSTARTUPINFOW>(&six) : &si, &pi);

    // Parent copies of the child-side ends are closed immediately; the hider
    // and attribute list are released on every path (their destructors also
    // cover a throwing allocation earlier in this block).
    out_pipe.write.reset();
    err_pipe.write.reset();
    stdin_child.reset();
    hider.restore();
    attr_list.reset();

    if (!ok) {
        throw std::runtime_error("CreateProcessW failed for: " +
                                 utf16_to_utf8(spec.command));
    }

    UniqueHandle process_handle;
    process_handle.reset(pi.hProcess);
    UniqueHandle thread_handle;
    thread_handle.reset(pi.hThread);

    // Assign the suspended child to its own KILL_ON_JOB_CLOSE job BEFORE the
    // first instruction runs: a fast child can otherwise spawn grandchildren
    // that escape the job and survive a timeout as zombies. Assignment
    // failure is fatal (fail-closed): never run a child outside the job.
    UniqueHandle job;
    {
        HANDLE raw_job = ::CreateJobObjectW(nullptr, nullptr);
        if (raw_job != nullptr) job.reset(raw_job);
        bool assigned = false;
        if (job.valid()) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
            info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            if (::SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &info,
                                          sizeof(info)) != 0 &&
                ::AssignProcessToJobObject(job.get(), pi.hProcess) != 0) {
                assigned = true;
            }
        }
        if (!assigned) {
            ::TerminateProcess(pi.hProcess, 1);
            throw std::runtime_error("AssignProcessToJobObject failed for: " +
                                     utf16_to_utf8(spec.command));
        }
    }
    if (::ResumeThread(thread_handle.get()) == static_cast<DWORD>(-1)) {
        ::TerminateJobObject(job.get(), 1);
        throw std::runtime_error("ResumeThread failed for: " + utf16_to_utf8(spec.command));
    }
    thread_handle.reset();

    ProcessResult result;
    // The stdin write end is owned exclusively by the writer thread once it
    // starts: the thread closes it immediately after flushing the payload (so
    // a child reading stdin to EOF sees EOF promptly) or upon cancellation.
    // The main thread never closes that HANDLE while stdin_writer is running,
    // avoiding Win32 handle-reuse use-after-close races.
    auto cancel_stdin = std::make_shared<std::atomic<bool>>(false);
    ThreadGuard out_reader;
    ThreadGuard err_reader;
    ThreadGuard stdin_writer;
    try {
        out_reader.start(drain_thread, out_pipe.read.get(), spec.max_output_bytes,
                         std::ref(result.stdout_text));
        err_reader.start(drain_thread, err_pipe.read.get(), spec.max_output_bytes,
                         std::ref(result.stderr_text));
        if (spec.stdin_data.has_value()) {
            std::string data = *spec.stdin_data;
            const HANDLE write_end = stdin_write.get();
            stdin_writer.start([write_end, cancel = cancel_stdin,
                                data = std::move(data)] {
                std::size_t written = 0;
                while (written < data.size() &&
                       !cancel->load(std::memory_order_relaxed)) {
                    const std::size_t remaining = data.size() - written;
                    const DWORD want =
                        static_cast<DWORD>(std::min<std::size_t>(remaining, 64 * 1024));
                    DWORD chunk = 0;
                    if (::WriteFile(write_end, data.data() + written, want, &chunk, nullptr) == 0 ||
                        chunk == 0) {
                        break;
                    }
                    written += chunk;
                }
                ::CloseHandle(write_end);
            });
            // Transfer ownership only after thread creation succeeded.
            (void)stdin_write.release();
        }
    } catch (...) {
        // Terminate the child tree first so blocked pipe I/O completes with
        // EOF / ERROR_BROKEN_PIPE, then cancel and join ALL worker threads
        // BEFORE closing any pipe HANDLE.
        ::TerminateJobObject(job.get(), 1);
        cancel_stdin->store(true, std::memory_order_relaxed);
        out_reader.cancel_synchronous();
        err_reader.cancel_synchronous();
        stdin_writer.cancel_synchronous();
        out_reader.join();
        err_reader.join();
        stdin_writer.join();
        out_pipe.read.reset();
        err_pipe.read.reset();
        stdin_write.reset();  // no-op if stdin_writer took ownership
        throw;
    }

    const DWORD wait = ::WaitForSingleObject(process_handle.get(), spec.timeout_ms);
    if (wait == WAIT_TIMEOUT) {
        result.timed_out = true;
        ::TerminateJobObject(job.get(), 1);  // kill this run's whole child tree
        ::WaitForSingleObject(process_handle.get(), 5000);
    }

    // A grandchild that survived (e.g. detached from the job, or a hook that
    // outlives git) can hold the pipe write ends open forever, leaving the
    // reader threads blocked in ReadFile long after the child exited. Give
    // them a short grace period for the natural EOF, then CancelSynchronousIo
    // (the documented way to abort a stuck synchronous ReadFile) in a bounded
    // retry loop, and only close the pipe handles after the threads exit.
    if (!result.timed_out) {
        ::WaitForSingleObject(out_reader.native_handle(), 250);
        ::WaitForSingleObject(err_reader.native_handle(), 250);
    }
    out_reader.cancel_synchronous();
    err_reader.cancel_synchronous();
    out_reader.join();
    err_reader.join();
    out_pipe.read.reset();
    err_pipe.read.reset();

    // stdin_writer can be blocked in WriteFile on a full pipe whose read end a
    // lingering grandchild still owns. Set cancel_stdin + CancelSynchronousIo;
    // if it still survives, terminate the job to close the child read end so
    // WriteFile fails with ERROR_BROKEN_PIPE. Never close write_end from the
    // main thread while stdin_writer is still alive.
    if (stdin_writer.joinable()) {
        if (::WaitForSingleObject(stdin_writer.native_handle(), 250) != WAIT_OBJECT_0) {
            cancel_stdin->store(true, std::memory_order_relaxed);
            const HANDLE th = stdin_writer.native_handle();
            for (int attempt = 0; attempt < 20; ++attempt) {
                if (::WaitForSingleObject(th, 0) == WAIT_OBJECT_0) break;
                ::CancelSynchronousIo(th);
                if (attempt == 4) {
                    ::TerminateJobObject(job.get(), 1);
                }
                ::WaitForSingleObject(th, 50);
            }
        }
        stdin_writer.join();
    }
    stdin_write.reset();  // no-op when the writer took ownership

    DWORD code = 0;
    ::GetExitCodeProcess(process_handle.get(), &code);
    result.exit_code = static_cast<std::uint32_t>(code);
    process_handle.reset();
    job.reset();  // KILL_ON_JOB_CLOSE reaps stragglers
    return result;
}

}  // namespace vibezoo::platform

#endif  // _WIN32
