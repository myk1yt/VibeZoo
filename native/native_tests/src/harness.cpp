// VibeZoo native_tests -- harness implementation.
#include "harness.hpp"

#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#else
#include <cerrno>
#include <cctype>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <crt_externs.h>
#endif
#endif

#include <algorithm>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <system_error>
#include <thread>

#include "platform/platform.hpp"
#include "miniz.h"

#if !defined(_WIN32) && !defined(__APPLE__)
extern char** environ;
#endif

#ifndef VIBEZOO_EXE_PATH
#error "VIBEZOO_EXE_PATH must be defined by the build (path to vibezoo binary)"
#endif

namespace vztest {
namespace {

std::mutex g_check_mutex;
int g_checks = 0;
int g_failures = 0;
std::vector<std::string> g_failure_msgs;
const std::chrono::steady_clock::time_point g_start = std::chrono::steady_clock::now();

#ifdef _WIN32
std::wstring to_wide(const std::filesystem::path& p) { return p.wstring(); }

std::wstring build_env_block(const EnvOverrides& overrides) {
    std::wstring block;
    LPWCH raw = GetEnvironmentStringsW();
    if (raw != nullptr) {
        for (const wchar_t* entry = raw; *entry != L'\0';) {
            const std::wstring item(entry);
            entry += item.size() + 1;
            const std::size_t eq = item.find(L'=');
            const std::wstring key = eq == std::wstring::npos ? item : item.substr(0, eq);
            bool overridden = false;
            for (const auto& [ok, ov] : overrides) {
                if (_wcsicmp(key.c_str(), ok.c_str()) == 0) {
                    overridden = true;
                    break;
                }
            }
            if (!overridden) block.append(item).push_back(L'\0');
        }
        FreeEnvironmentStringsW(raw);
    }
    for (const auto& [key, value] : overrides) {
        block.append(key).push_back(L'=');
        block.append(value).push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
}

std::wstring quote_arg(const std::wstring& arg) {
    if (arg.empty()) return L"\"\"";
    if (arg.find_first_of(L" \t\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (const wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
        } else if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            backslashes = 0;
            out.push_back(c);
        }
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}
#else
char** parent_environ() {
#if defined(__APPLE__)
    return *_NSGetEnviron();
#else
    return ::environ;
#endif
}

void ignore_sigpipe_once() {
    static const bool registered = [] {
        // A child that closes stdin early would otherwise raise SIGPIPE in
        // this process. Children reset the disposition to SIG_DFL before exec.
        ::signal(SIGPIPE, SIG_IGN);
        return true;
    }();
    (void)registered;
}

bool make_pipe_cloexec(int fds[2]) {
#if defined(__linux__) || defined(__FreeBSD__) || defined(__OpenBSD__) || \
    defined(__NetBSD__) || defined(__DragonFly__)
    return ::pipe2(fds, O_CLOEXEC) == 0;
#else
    if (::pipe(fds) != 0) return false;
    if (::fcntl(fds[0], F_SETFD, FD_CLOEXEC) != 0 ||
        ::fcntl(fds[1], F_SETFD, FD_CLOEXEC) != 0) {
        ::close(fds[0]);
        ::close(fds[1]);
        fds[0] = -1;
        fds[1] = -1;
        return false;
    }
    return true;
#endif
}

// Moves a descriptor above stderr so the child's dup2() onto 0/1/2 cannot
// clobber another pipe end when the parent has closed stdio descriptors.
void move_above_stdio(int* fd) {
    if (*fd < 0 || *fd > 2) return;
    const int moved = ::fcntl(*fd, F_DUPFD_CLOEXEC, 3);
    if (moved >= 0) {
        ::close(*fd);
        *fd = moved;
    }
}

// Resolves a bare command through the parent's PATH (CreateProcessW searches
// PATH on Windows; execve does not).
std::string resolve_command_for_exec(const std::string& command) {
    if (command.empty()) return {};
    if (command.find('/') != std::string::npos) return command;
    const char* path_env = ::getenv("PATH");
    if (path_env == nullptr) return {};
    const std::string_view path(path_env);
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t colon = path.find(':', start);
        const std::string_view entry = path.substr(
            start, colon == std::string_view::npos ? std::string_view::npos : colon - start);
        if (!entry.empty()) {
            std::string candidate(entry);
            if (candidate.back() != '/') candidate.push_back('/');
            candidate += command;
            if (::access(candidate.c_str(), X_OK) == 0) return candidate;
        }
        if (colon == std::string_view::npos) break;
        start = colon + 1;
    }
    return {};
}

std::vector<std::string> build_posix_argv(const std::string& resolved,
                                          const std::vector<std::wstring>& args) {
    std::vector<std::string> storage;
    storage.reserve(args.size() + 1);
    storage.push_back(resolved);
    for (const std::wstring& a : args) storage.push_back(vibezoo::platform::utf16_to_utf8(a));
    return storage;
}

std::vector<char*> to_c_argv(std::vector<std::string>& storage) {
    std::vector<char*> argv;
    argv.reserve(storage.size() + 1);
    for (std::string& s : storage) argv.push_back(s.data());
    argv.push_back(nullptr);
    return argv;
}

// Full inherited environment plus overrides replacing same-named entries
// (matches the Windows env block: full parent environment by default).
std::vector<std::string> build_posix_envp_storage(const EnvOverrides& overrides) {
    std::vector<std::string> storage;
    for (char** e = parent_environ(); e != nullptr && *e != nullptr; ++e) {
        storage.emplace_back(*e);
    }
    for (const auto& [wide_name, wide_value] : overrides) {
        const std::string name = vibezoo::platform::utf16_to_utf8(wide_name);
        if (name.empty()) continue;
        const std::string value = vibezoo::platform::utf16_to_utf8(wide_value);
        const std::string entry_prefix = name + "=";
        bool replaced = false;
        for (std::string& entry : storage) {
            if (entry.compare(0, entry_prefix.size(), entry_prefix) == 0) {
                entry = entry_prefix + value;
                replaced = true;
                break;
            }
        }
        if (!replaced) storage.push_back(entry_prefix + value);
    }
    return storage;
}
#endif

}  // namespace

// ---------------------------------------------------------------------------
// CHECK framework
// ---------------------------------------------------------------------------
void check(bool ok, std::string_view what) {
    std::lock_guard<std::mutex> lock(g_check_mutex);
    ++g_checks;
    if (!ok) {
        ++g_failures;
        if (g_failure_msgs.size() < 40) g_failure_msgs.emplace_back(what);
        std::fprintf(stderr, "[FAIL] %.*s\n", static_cast<int>(what.size()), what.data());
    }
}

void logf(const char* fmt, ...) {
    std::va_list args;
    va_start(args, fmt);
    std::vfprintf(stdout, fmt, args);
    va_end(args);
    std::fflush(stdout);
}

int report(const char* suite) {
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - g_start)
                        .count();
    if (g_failures == 0) {
        std::printf("[PASS] %s: %d checks, 0 failed, %lld ms\n", suite, g_checks,
                    static_cast<long long>(ms));
        return 0;
    }
    std::printf("[FAIL] %s: %d checks, %d failed, %lld ms\n", suite, g_checks, g_failures,
                static_cast<long long>(ms));
    for (const std::string& m : g_failure_msgs) std::printf("  - %s\n", m.c_str());
    return 1;
}

// ---------------------------------------------------------------------------
// TempDir / env isolation
// ---------------------------------------------------------------------------
TempDir::TempDir(std::string_view name) {
    std::error_code ec;
    std::filesystem::path root = std::filesystem::temp_directory_path(ec);
    if (ec) root = ".";
    path_ = root / "vibezoo_native_tests" / std::string(name);
    std::filesystem::remove_all(path_, ec);
    ec.clear();
    std::filesystem::create_directories(path_, ec);
    // CI runners expose %TEMP% in 8.3 short-name form (C:\Users\RUNNER~1\...)
    // while the code under test canonicalizes paths to long names; normalize
    // the sandbox root so literal path comparisons and workspace-key
    // derivation agree on every machine.
    const std::filesystem::path canon = std::filesystem::weakly_canonical(path_, ec);
    if (!ec && !canon.empty()) path_ = canon;
}

std::filesystem::path TempDir::sub(std::string_view rel) const {
    const std::filesystem::path p = path_ / std::string(rel);
    std::error_code ec;
    std::filesystem::create_directories(p, ec);
    return p;
}

#ifdef _WIN32
std::optional<std::wstring> get_env(const std::wstring& name) {
    const DWORD needed = ::GetEnvironmentVariableW(name.c_str(), nullptr, 0);
    if (needed == 0) return std::nullopt;
    std::wstring value(needed, L'\0');
    const DWORD written = ::GetEnvironmentVariableW(name.c_str(), value.data(), needed);
    if (written == 0 || written >= needed) return std::nullopt;
    value.resize(written);
    return value;
}

void set_env(const std::wstring& name, const std::optional<std::wstring>& value) {
    ::SetEnvironmentVariableW(name.c_str(), value ? value->c_str() : nullptr);
    // MSVC getenv() reads the CRT's cached environment, which
    // SetEnvironmentVariableW does not update; mirror ASCII-named entries so
    // in-process std::getenv() readers see the change too.
    const std::string narrow_name = vibezoo::platform::utf16_to_utf8(name);
    if (narrow_name.empty() || narrow_name.find('=') != std::string::npos) return;
    const std::string narrow_value =
        value ? vibezoo::platform::utf16_to_utf8(*value) : std::string();
    _putenv_s(narrow_name.c_str(), narrow_value.c_str());
}

void isolate_user_env(const std::filesystem::path& home) {
    std::error_code ec;
    std::filesystem::create_directories(home / "AppData" / "Roaming", ec);
    std::filesystem::create_directories(home / "AppData" / "Local", ec);
    const std::wstring w = home.wstring();
    SetEnvironmentVariableW(L"USERPROFILE", w.c_str());
    SetEnvironmentVariableW(L"VIBEZOO_HOME", w.c_str());
    SetEnvironmentVariableW(L"APPDATA", (home / L"AppData" / L"Roaming").wstring().c_str());
    SetEnvironmentVariableW(L"LOCALAPPDATA", (home / L"AppData" / L"Local").wstring().c_str());
    // MSVC getenv() reads the CRT's cached environment, which
    // SetEnvironmentVariableW does NOT update. Mirror the overrides through
    // _putenv_s so in-process home_dir()/vibezoo_home() hit the sandbox too
    // (child processes already inherit the Win32 block updated above).
    // Sandbox paths are ASCII on this machine, so narrow conversion is safe.
    const std::string narrow = home.string();
    _putenv_s("USERPROFILE", narrow.c_str());
    _putenv_s("VIBEZOO_HOME", narrow.c_str());
    _putenv_s("APPDATA", (home / "AppData" / "Roaming").string().c_str());
    _putenv_s("LOCALAPPDATA", (home / "AppData" / "Local").string().c_str());
}
#else
std::optional<std::wstring> get_env(const std::wstring& name) {
    const std::string narrow_name = vibezoo::platform::utf16_to_utf8(name);
    if (narrow_name.empty()) return std::nullopt;
    const char* value = std::getenv(narrow_name.c_str());
    if (value == nullptr) return std::nullopt;
    return vibezoo::platform::utf8_to_utf16(value);
}

void set_env(const std::wstring& name, const std::optional<std::wstring>& value) {
    const std::string narrow_name = vibezoo::platform::utf16_to_utf8(name);
    if (narrow_name.empty()) return;
    if (value) {
        const std::string narrow_value = vibezoo::platform::utf16_to_utf8(*value);
        ::setenv(narrow_name.c_str(), narrow_value.c_str(), 1);
    } else {
        ::unsetenv(narrow_name.c_str());
    }
}

void isolate_user_env(const std::filesystem::path& home) {
    std::error_code ec;
    std::filesystem::create_directories(home / "AppData" / "Roaming", ec);
    std::filesystem::create_directories(home / "AppData" / "Local", ec);
    const std::string narrow = home.string();
    ::setenv("HOME", narrow.c_str(), 1);
    ::setenv("USERPROFILE", narrow.c_str(), 1);
    ::setenv("VIBEZOO_HOME", narrow.c_str(), 1);
    ::setenv("APPDATA", (home / "AppData" / "Roaming").string().c_str(), 1);
    ::setenv("LOCALAPPDATA", (home / "AppData" / "Local").string().c_str(), 1);
}
#endif

std::filesystem::path exe_path() { return std::filesystem::path(VIBEZOO_EXE_PATH); }

// ---------------------------------------------------------------------------
// run_exe
// ---------------------------------------------------------------------------
#ifdef _WIN32
RunResult run_exe(const std::filesystem::path& exe, const std::vector<std::wstring>& args,
                  const std::filesystem::path& cwd, int timeout_ms) {
    RunResult result;
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE stdin_r = nullptr, stdin_w = nullptr;
    HANDLE stdout_r = nullptr, stdout_w = nullptr;
    HANDLE stderr_r = nullptr, stderr_w = nullptr;
    if (!CreatePipe(&stdin_r, &stdin_w, &sa, 0) || !CreatePipe(&stdout_r, &stdout_w, &sa, 0) ||
        !CreatePipe(&stderr_r, &stderr_w, &sa, 0)) {
        result.err = "CreatePipe failed";
        return result;
    }
    SetHandleInformation(stdin_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(stdout_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(stderr_r, HANDLE_FLAG_INHERIT, 0);

    std::wstring cmd = L"\"" + to_wide(exe) + L"\"";
    for (const std::wstring& a : args) cmd += L" " + quote_arg(a);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = stdin_r;
    si.hStdOutput = stdout_w;
    si.hStdError = stderr_w;
    PROCESS_INFORMATION pi{};

    std::wstring env_block = build_env_block({});
    const std::wstring cwd_str = to_wide(cwd);
    const Stopwatch sw;
    const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                                   env_block.data(), cwd.empty() ? nullptr : cwd_str.c_str(), &si,
                                   &pi);
    CloseHandle(stdin_r);
    CloseHandle(stdout_w);
    CloseHandle(stderr_w);
    if (!ok) {
        CloseHandle(stdin_w);
        CloseHandle(stdout_r);
        CloseHandle(stderr_r);
        result.err = "CreateProcessW failed for " + exe.string();
        return result;
    }
    CloseHandle(stdin_w);  // EOF for CLI commands

    auto drain = [](HANDLE h, std::string& out) {
        char buf[4096];
        DWORD got = 0;
        while (ReadFile(h, buf, sizeof(buf), &got, nullptr) && got > 0) out.append(buf, got);
    };
    drain(stdout_r, result.out);
    drain(stderr_r, result.err);
    CloseHandle(stdout_r);
    CloseHandle(stderr_r);

    const DWORD wait = WaitForSingleObject(pi.hProcess, static_cast<DWORD>(timeout_ms));
    if (wait == WAIT_TIMEOUT) {
        result.timed_out = true;
        TerminateProcess(pi.hProcess, 99);
        WaitForSingleObject(pi.hProcess, 3000);
        result.exit_code = 99;
    } else {
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        result.exit_code = code;
    }
    result.ms = sw.elapsed_ms();
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return result;
}
#else
RunResult run_exe(const std::filesystem::path& exe, const std::vector<std::wstring>& args,
                  const std::filesystem::path& cwd, int timeout_ms) {
    RunResult result;
    ignore_sigpipe_once();
    const std::string command = vibezoo::platform::path_to_utf8(exe);
    const std::string resolved = resolve_command_for_exec(command);
    if (resolved.empty()) {
        result.err = "cannot resolve executable: " + command;
        return result;
    }
    std::vector<std::string> argv_storage = build_posix_argv(resolved, args);
    std::vector<char*> argv = to_c_argv(argv_storage);
    const std::string cwd_str = cwd.empty() ? std::string() : vibezoo::platform::path_to_utf8(cwd);

    int in_fds[2] = {-1, -1};
    int out_fds[2] = {-1, -1};
    int err_fds[2] = {-1, -1};
    auto close_all = [&] {
        for (int* fd : {&in_fds[0], &in_fds[1], &out_fds[0], &out_fds[1], &err_fds[0],
                        &err_fds[1]}) {
            if (*fd >= 0) {
                ::close(*fd);
                *fd = -1;
            }
        }
    };
    if (!make_pipe_cloexec(in_fds) || !make_pipe_cloexec(out_fds) ||
        !make_pipe_cloexec(err_fds)) {
        close_all();
        result.err = "pipe failed";
        return result;
    }
    for (int* fd : {&in_fds[0], &in_fds[1], &out_fds[0], &out_fds[1], &err_fds[0], &err_fds[1]}) {
        move_above_stdio(fd);
    }

    const Stopwatch sw;
    const pid_t pid = ::fork();
    if (pid < 0) {
        close_all();
        result.err = "fork failed";
        return result;
    }
    if (pid == 0) {
        ::setpgid(0, 0);
        ::signal(SIGPIPE, SIG_DFL);
        if (::dup2(in_fds[0], STDIN_FILENO) < 0 || ::dup2(out_fds[1], STDOUT_FILENO) < 0 ||
            ::dup2(err_fds[1], STDERR_FILENO) < 0) {
            ::_exit(127);
        }
        long open_max = ::sysconf(_SC_OPEN_MAX);
        if (open_max < 64) open_max = 64;
        const int limit = static_cast<int>(std::min<long>(open_max, 65536));
        for (int fd = 3; fd < limit; ++fd) ::close(fd);
        if (!cwd_str.empty() && ::chdir(cwd_str.c_str()) != 0) ::_exit(127);
        ::execve(resolved.c_str(), argv.data(), parent_environ());
        ::_exit(127);
    }
    ::close(in_fds[0]);
    ::close(out_fds[1]);
    ::close(err_fds[1]);
    ::close(in_fds[1]);  // EOF for CLI commands

    auto drain = [](int fd, std::string& out) {
        char buf[4096];
        for (;;) {
            const ssize_t got = ::read(fd, buf, sizeof(buf));
            if (got > 0) {
                out.append(buf, static_cast<std::size_t>(got));
                continue;
            }
            if (got < 0 && errno == EINTR) continue;
            break;
        }
    };
    drain(out_fds[0], result.out);
    drain(err_fds[0], result.err);
    ::close(out_fds[0]);
    ::close(err_fds[0]);

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 0);
    int status = 0;
    bool exited = false;
    bool timed_out = false;
    for (;;) {
        const pid_t reaped = ::waitpid(pid, &status, WNOHANG);
        if (reaped == pid) {
            exited = true;
            break;
        }
        if (reaped < 0) {
            if (errno == EINTR) continue;
            exited = true;  // ECHILD: nothing left to reap
            break;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            timed_out = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (timed_out) {
        result.timed_out = true;
        ::killpg(pid, SIGKILL);
        ::kill(pid, SIGKILL);
        for (;;) {
            const pid_t r = ::waitpid(pid, &status, 0);
            if (r == pid || (r < 0 && errno != EINTR)) break;
        }
        result.exit_code = 99;
    } else if (exited) {
        if (WIFEXITED(status)) {
            result.exit_code = WEXITSTATUS(status);
        } else if (WIFSIGNALED(status)) {
            result.exit_code = 128 + WTERMSIG(status);
        }
    }
    result.ms = sw.elapsed_ms();
    return result;
}
#endif

// ---------------------------------------------------------------------------
// ChildSession
// ---------------------------------------------------------------------------
#ifdef _WIN32
std::unique_ptr<ChildSession> ChildSession::spawn(const std::filesystem::path& exe,
                                                  const std::vector<std::wstring>& args,
                                                  const std::filesystem::path& cwd,
                                                  const EnvOverrides& env_overrides,
                                                  std::string* error) {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE stdin_r = nullptr, stdin_w = nullptr;
    HANDLE stdout_r = nullptr, stdout_w = nullptr;
    HANDLE stderr_r = nullptr, stderr_w = nullptr;
    if (!CreatePipe(&stdin_r, &stdin_w, &sa, 0) || !CreatePipe(&stdout_r, &stdout_w, &sa, 0) ||
        !CreatePipe(&stderr_r, &stderr_w, &sa, 0)) {
        if (error) *error = "CreatePipe failed";
        return nullptr;
    }
    SetHandleInformation(stdin_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(stdout_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(stderr_r, HANDLE_FLAG_INHERIT, 0);

    std::wstring cmd = L"\"" + to_wide(exe) + L"\"";
    for (const std::wstring& a : args) cmd += L" " + quote_arg(a);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = stdin_r;
    si.hStdOutput = stdout_w;
    si.hStdError = stderr_w;
    PROCESS_INFORMATION pi{};

    std::wstring env_block = build_env_block(env_overrides);
    const std::wstring cwd_str = to_wide(cwd);
    const BOOL ok =
        CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                       CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, env_block.data(),
                       cwd.empty() ? nullptr : cwd_str.c_str(), &si, &pi);
    CloseHandle(stdin_r);
    CloseHandle(stdout_w);
    CloseHandle(stderr_w);
    if (!ok) {
        CloseHandle(stdin_w);
        CloseHandle(stdout_r);
        CloseHandle(stderr_r);
        if (error) *error = "CreateProcessW failed for " + exe.string();
        return nullptr;
    }

    auto session = std::unique_ptr<ChildSession>(new ChildSession());
    session->process_ = pi.hProcess;
    session->stdin_write_ = stdin_w;
    session->stdout_read_ = stdout_r;
    session->stderr_read_ = stderr_r;
    session->pid_ = pi.dwProcessId;
    session->running_.store(true);
    CloseHandle(pi.hThread);
    session->stdout_thread_ = std::thread(&ChildSession::pump_stdout, session.get());
    session->stderr_thread_ = std::thread(&ChildSession::pump_stderr, session.get());
    return session;
}

ChildSession::~ChildSession() {
    if (running_.load()) {
        close_stdin();
        WaitForSingleObject(static_cast<HANDLE>(process_), 1500);
        if (running_.load()) {
            TerminateProcess(static_cast<HANDLE>(process_), 99);
            WaitForSingleObject(static_cast<HANDLE>(process_), 3000);
        }
    }
    if (stdout_thread_.joinable()) stdout_thread_.join();
    if (stderr_thread_.joinable()) stderr_thread_.join();
    if (stdin_write_ != nullptr) CloseHandle(static_cast<HANDLE>(stdin_write_));
    if (stdout_read_ != nullptr) CloseHandle(static_cast<HANDLE>(stdout_read_));
    if (stderr_read_ != nullptr) CloseHandle(static_cast<HANDLE>(stderr_read_));
    if (process_ != nullptr) CloseHandle(static_cast<HANDLE>(process_));
}

void ChildSession::pump_stdout() {
    HANDLE h = static_cast<HANDLE>(stdout_read_);
    char buf[8192];
    std::string pending;
    DWORD got = 0;
    while (ReadFile(h, buf, sizeof(buf), &got, nullptr) && got > 0) {
        pending.append(buf, got);
        std::size_t nl = 0;
        while ((nl = pending.find('\n')) != std::string::npos) {
            std::string line = pending.substr(0, nl);
            pending.erase(0, nl + 1);
            std::lock_guard<std::mutex> lock(mutex_);
            lines_.push_back(std::move(line));
            cv_.notify_all();
        }
    }
    if (!pending.empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        lines_.push_back(std::move(pending));
        cv_.notify_all();
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stdout_eof_ = true;
    }
    cv_.notify_all();
    running_.store(false);
}

void ChildSession::pump_stderr() {
    HANDLE h = static_cast<HANDLE>(stderr_read_);
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(h, buf, sizeof(buf), &got, nullptr) && got > 0) {
        std::lock_guard<std::mutex> lock(mutex_);
        stderr_buf_.append(buf, got);
    }
}

bool ChildSession::send_line(std::string_view utf8_line) {
    std::string frame(utf8_line);
    frame.push_back('\n');
    return send_raw(frame);
}

bool ChildSession::send_raw(std::string_view bytes) {
    if (stdin_write_ == nullptr || stdin_closed_.load()) return false;
    HANDLE h = static_cast<HANDLE>(stdin_write_);
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        DWORD written = 0;
        const DWORD chunk = static_cast<DWORD>(
            std::min<std::size_t>(bytes.size() - offset, 1u << 20));
        if (!WriteFile(h, bytes.data() + offset, chunk, &written, nullptr) || written == 0) {
            return false;
        }
        offset += written;
    }
    return true;
}

bool ChildSession::read_line(std::string& line, int timeout_ms) {
    std::unique_lock<std::mutex> lock(mutex_);
    const bool got = cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                                  [&] { return !lines_.empty() || stdout_eof_; });
    if (!got || lines_.empty()) return false;
    line = std::move(lines_.front());
    lines_.pop_front();
    lock.unlock();
    // Zoo Code NDJSON contract: stdout lines are LF-only, never CRLF.
    if (line.find('\r') != std::string::npos) {
        check(false, "raw CR byte found in stdout NDJSON line");
    }
    return true;
}

void ChildSession::close_stdin() {
    if (stdin_write_ != nullptr && !stdin_closed_.exchange(true)) {
        CloseHandle(static_cast<HANDLE>(stdin_write_));
        stdin_write_ = nullptr;
    }
}

bool ChildSession::wait_exit(int timeout_ms, long long* exit_code) {
    HANDLE h = static_cast<HANDLE>(process_);
    if (WaitForSingleObject(h, static_cast<DWORD>(timeout_ms)) != WAIT_OBJECT_0) return false;
    DWORD code = 0;
    GetExitCodeProcess(h, &code);
    if (exit_code != nullptr) *exit_code = code;
    running_.store(false);
    return true;
}
#else
std::unique_ptr<ChildSession> ChildSession::spawn(const std::filesystem::path& exe,
                                                  const std::vector<std::wstring>& args,
                                                  const std::filesystem::path& cwd,
                                                  const EnvOverrides& env_overrides,
                                                  std::string* error) {
    ignore_sigpipe_once();
    const std::string command = vibezoo::platform::path_to_utf8(exe);
    const std::string resolved = resolve_command_for_exec(command);
    if (resolved.empty()) {
        if (error) *error = "cannot resolve executable: " + command;
        return nullptr;
    }
    std::vector<std::string> argv_storage = build_posix_argv(resolved, args);
    std::vector<char*> argv = to_c_argv(argv_storage);
    std::vector<std::string> env_storage = build_posix_envp_storage(env_overrides);
    std::vector<char*> envp = to_c_argv(env_storage);
    const std::string cwd_str = cwd.empty() ? std::string() : vibezoo::platform::path_to_utf8(cwd);

    int in_fds[2] = {-1, -1};
    int out_fds[2] = {-1, -1};
    int err_fds[2] = {-1, -1};
    auto close_all = [&] {
        for (int* fd : {&in_fds[0], &in_fds[1], &out_fds[0], &out_fds[1], &err_fds[0],
                        &err_fds[1]}) {
            if (*fd >= 0) {
                ::close(*fd);
                *fd = -1;
            }
        }
    };
    if (!make_pipe_cloexec(in_fds) || !make_pipe_cloexec(out_fds) ||
        !make_pipe_cloexec(err_fds)) {
        close_all();
        if (error) *error = "pipe failed";
        return nullptr;
    }
    for (int* fd : {&in_fds[0], &in_fds[1], &out_fds[0], &out_fds[1], &err_fds[0], &err_fds[1]}) {
        move_above_stdio(fd);
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        close_all();
        if (error) *error = "fork failed";
        return nullptr;
    }
    if (pid == 0) {
        ::setpgid(0, 0);
        ::signal(SIGPIPE, SIG_DFL);
        if (::dup2(in_fds[0], STDIN_FILENO) < 0 || ::dup2(out_fds[1], STDOUT_FILENO) < 0 ||
            ::dup2(err_fds[1], STDERR_FILENO) < 0) {
            ::_exit(127);
        }
        long open_max = ::sysconf(_SC_OPEN_MAX);
        if (open_max < 64) open_max = 64;
        const int limit = static_cast<int>(std::min<long>(open_max, 65536));
        for (int fd = 3; fd < limit; ++fd) ::close(fd);
        if (!cwd_str.empty() && ::chdir(cwd_str.c_str()) != 0) ::_exit(127);
        ::execve(resolved.c_str(), argv.data(), envp.data());
        ::_exit(127);
    }
    ::close(in_fds[0]);
    ::close(out_fds[1]);
    ::close(err_fds[1]);

    auto session = std::unique_ptr<ChildSession>(new ChildSession());
    session->process_ = static_cast<int>(pid);
    session->stdin_write_ = in_fds[1];
    session->stdout_read_ = out_fds[0];
    session->stderr_read_ = err_fds[0];
    session->pid_ = static_cast<unsigned long>(pid);
    session->running_.store(true);
    session->stdout_thread_ = std::thread(&ChildSession::pump_stdout, session.get());
    session->stderr_thread_ = std::thread(&ChildSession::pump_stderr, session.get());
    return session;
}

ChildSession::~ChildSession() {
    if (running_.load() && process_ > 0) {
        close_stdin();
        auto reap_with_timeout = [&](int ms) -> bool {
            const auto deadline =
                std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
            for (;;) {
                int status = 0;
                const pid_t reaped = ::waitpid(process_, &status, WNOHANG);
                if (reaped == process_ || (reaped < 0 && errno != EINTR)) {
                    process_ = -1;
                    running_.store(false);
                    return true;
                }
                if (std::chrono::steady_clock::now() >= deadline) return false;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        };
        if (!reap_with_timeout(1500)) {
            ::killpg(process_, SIGKILL);
            ::kill(process_, SIGKILL);
            reap_with_timeout(3000);
        }
    } else if (process_ > 0) {
        int status = 0;
        (void)::waitpid(process_, &status, WNOHANG);
        process_ = -1;
    }
    if (stdout_thread_.joinable()) stdout_thread_.join();
    if (stderr_thread_.joinable()) stderr_thread_.join();
    if (stdin_write_ >= 0) {
        ::close(stdin_write_);
        stdin_write_ = -1;
    }
    if (stdout_read_ >= 0) {
        ::close(stdout_read_);
        stdout_read_ = -1;
    }
    if (stderr_read_ >= 0) {
        ::close(stderr_read_);
        stderr_read_ = -1;
    }
}

void ChildSession::pump_stdout() {
    const int fd = stdout_read_;
    char buf[8192];
    std::string pending;
    for (;;) {
        const ssize_t got = ::read(fd, buf, sizeof(buf));
        if (got > 0) {
            pending.append(buf, static_cast<std::size_t>(got));
            std::size_t nl = 0;
            while ((nl = pending.find('\n')) != std::string::npos) {
                std::string line = pending.substr(0, nl);
                pending.erase(0, nl + 1);
                std::lock_guard<std::mutex> lock(mutex_);
                lines_.push_back(std::move(line));
                cv_.notify_all();
            }
            continue;
        }
        if (got < 0 && errno == EINTR) continue;
        break;
    }
    if (!pending.empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        lines_.push_back(std::move(pending));
        cv_.notify_all();
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stdout_eof_ = true;
    }
    cv_.notify_all();
    running_.store(false);
}

void ChildSession::pump_stderr() {
    const int fd = stderr_read_;
    char buf[4096];
    for (;;) {
        const ssize_t got = ::read(fd, buf, sizeof(buf));
        if (got > 0) {
            std::lock_guard<std::mutex> lock(mutex_);
            stderr_buf_.append(buf, static_cast<std::size_t>(got));
            continue;
        }
        if (got < 0 && errno == EINTR) continue;
        break;
    }
}

bool ChildSession::send_line(std::string_view utf8_line) {
    std::string frame(utf8_line);
    frame.push_back('\n');
    return send_raw(frame);
}

bool ChildSession::send_raw(std::string_view bytes) {
    const int fd = stdin_write_;
    if (fd < 0 || stdin_closed_.load()) return false;
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const ssize_t wrote = ::write(fd, bytes.data() + offset, bytes.size() - offset);
        if (wrote > 0) {
            offset += static_cast<std::size_t>(wrote);
            continue;
        }
        if (wrote < 0 && errno == EINTR) continue;
        return false;
    }
    return true;
}

bool ChildSession::read_line(std::string& line, int timeout_ms) {
    std::unique_lock<std::mutex> lock(mutex_);
    const bool got = cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                                  [&] { return !lines_.empty() || stdout_eof_; });
    if (!got || lines_.empty()) return false;
    line = std::move(lines_.front());
    lines_.pop_front();
    lock.unlock();
    // Zoo Code NDJSON contract: stdout lines are LF-only, never CRLF.
    if (line.find('\r') != std::string::npos) {
        check(false, "raw CR byte found in stdout NDJSON line");
    }
    return true;
}

void ChildSession::close_stdin() {
    if (stdin_write_ >= 0 && !stdin_closed_.exchange(true)) {
        ::close(stdin_write_);
        stdin_write_ = -1;
    }
}

bool ChildSession::wait_exit(int timeout_ms, long long* exit_code) {
    if (process_ <= 0) return false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    int status = 0;
    for (;;) {
        const pid_t reaped = ::waitpid(process_, &status, WNOHANG);
        if (reaped == process_) {
            if (exit_code != nullptr) {
                if (WIFEXITED(status)) {
                    *exit_code = WEXITSTATUS(status);
                } else if (WIFSIGNALED(status)) {
                    *exit_code = 128 + WTERMSIG(status);
                }
            }
            process_ = -1;
            running_.store(false);
            return true;
        }
        if (reaped < 0 && errno != EINTR) {
            // ECHILD: the child was already reaped elsewhere.
            process_ = -1;
            running_.store(false);
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}
#endif

std::string ChildSession::stderr_text() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stderr_buf_;
}

// ---------------------------------------------------------------------------
// NDJSON helpers
// ---------------------------------------------------------------------------
RpcReply rpc_roundtrip(ChildSession& s, const json& req, int timeout_ms) {
    RpcReply reply;
    if (!s.send_line(req.dump())) {
        reply.error = "send failed (stdin closed)";
        return reply;
    }
    std::string line;
    if (!s.read_line(line, timeout_ms)) {
        reply.error = "timeout waiting for reply";
        return reply;
    }
    reply.msg = json::parse(line, nullptr, false);
    if (reply.msg.is_discarded()) {
        reply.error = "invalid JSON reply: " + line.substr(0, 200);
        return reply;
    }
    reply.ok = true;
    return reply;
}

bool do_initialize(ChildSession& s, int id, std::string* error) {
    json req = {{"jsonrpc", "2.0"},
                {"id", id},
                {"method", "initialize"},
                {"params",
                 {{"protocolVersion", "2025-11-25"},
                  {"clientInfo", {{"name", "vibezoo-native-tests"}, {"version", "0.17.0"}}},
                  {"capabilities", json::object()}}}};
    for (int attempt = 0; attempt < 4; ++attempt) {
        RpcReply reply = rpc_roundtrip(s, req);
        if (!reply.ok) {
            if (error) *error = reply.error;
            return false;
        }
        if (reply.msg.contains("id") && reply.msg["id"] == id) {
            if (!reply.msg.contains("result")) {
                if (error) *error = "initialize returned error: " + reply.msg.dump();
                return false;
            }
            const json& result = reply.msg["result"];
            if (!result.contains("protocolVersion") ||
                result["protocolVersion"].get<std::string>() != "2025-11-25") {
                if (error) *error = "protocolVersion not echoed: " + result.dump();
                return false;
            }
            if (!result.contains("serverInfo") || result["serverInfo"].value("name", "") != "vibezoo") {
                if (error) *error = "bad serverInfo: " + result.dump();
                return false;
            }
            break;
        }
    }
    json note = {{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}};
    if (!s.send_line(note.dump())) {
        if (error) *error = "failed to send notifications/initialized";
        return false;
    }
    return true;
}

RpcReply tool_call(ChildSession& s, int id, std::string_view tool, const json& args,
                   int timeout_ms) {
    json req = {{"jsonrpc", "2.0"},
                {"id", id},
                {"method", "tools/call"},
                {"params", {{"name", std::string(tool)}, {"arguments", args}}}};
    return rpc_roundtrip(s, req, timeout_ms);
}

std::string result_text(const RpcReply& r) {
    if (!r.ok || !r.msg.contains("result")) return {};
    const json& result = r.msg["result"];
    if (!result.contains("content") || !result["content"].is_array() ||
        result["content"].empty()) {
        return {};
    }
    const json& first = result["content"][0];
    if (!first.contains("text") || !first["text"].is_string()) return {};
    return first["text"].get<std::string>();
}

bool result_is_error(const RpcReply& r) {
    if (!r.ok || !r.msg.contains("result")) return false;
    const auto it = r.msg["result"].find("isError");
    return it != r.msg["result"].end() && it->is_boolean() && it->get<bool>();
}

// ---------------------------------------------------------------------------
// Fixtures
// ---------------------------------------------------------------------------
#ifdef _WIN32
void write_text(const std::filesystem::path& p, std::string_view content) {
    std::error_code ec;
    const std::filesystem::path io_path = vibezoo::platform::path_for_io(p);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(vibezoo::platform::path_for_io(p.parent_path()), ec);
    }
    HANDLE h = CreateFileW(io_path.wstring().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        std::fprintf(stderr, "[FAIL] cannot write %s\n", p.string().c_str());
        ++g_failures;
        return;
    }
    DWORD written = 0;
    WriteFile(h, content.data(), static_cast<DWORD>(content.size()), &written, nullptr);
    CloseHandle(h);
}

std::string read_text(const std::filesystem::path& p) {
    HANDLE h = CreateFileW(vibezoo::platform::path_for_io(p).wstring().c_str(), GENERIC_READ,
                           FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER size{};
    GetFileSizeEx(h, &size);
    std::string out(static_cast<std::size_t>(size.QuadPart), '\0');
    DWORD got = 0;
    if (!out.empty()) {
        ReadFile(h, out.data(), static_cast<DWORD>(out.size()), &got, nullptr);
    }
    out.resize(got);
    CloseHandle(h);
    return out;
}
#else
void write_text(const std::filesystem::path& p, std::string_view content) {
    std::error_code ec;
    const std::filesystem::path io_path = vibezoo::platform::path_for_io(p);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(vibezoo::platform::path_for_io(p.parent_path()), ec);
    }
    std::ofstream out(io_path, std::ios::binary | std::ios::trunc);
    if (!out) {
        std::fprintf(stderr, "[FAIL] cannot write %s\n", p.string().c_str());
        ++g_failures;
        return;
    }
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

std::string read_text(const std::filesystem::path& p) {
    std::ifstream in(vibezoo::platform::path_for_io(p), std::ios::binary);
    if (!in) return {};
    std::string out;
    char buf[8192];
    for (;;) {
        in.read(buf, sizeof(buf));
        const std::streamsize got = in.gcount();
        if (got <= 0) break;
        out.append(buf, static_cast<std::size_t>(got));
    }
    return out;
}
#endif

void make_multilang_workspace(const std::filesystem::path& ws) {
    write_text(ws / "src" / "app.ts",
               "import { helper } from \"./util\";\n"
               "\n"
               "export function mainEntry(n: number): number {\n"
               "  const label = \"app entry\";\n"
               "  return helper(n);\n"
               "}\n");
    write_text(ws / "src" / "util.ts",
               "import { mainEntry } from \"./app\";\n"
               "\n"
               "export function helper(n: number): number {\n"
               "  // TODO: tighten numeric bounds\n"
               "  return n + 1;\n"
               "}\n"
               "\n"
               "export const roundTrip = mainEntry;\n");
    write_text(ws / "mod.py",
               "def py_helper(a):\n"
               "    return a + 1\n"
               "\n"
               "\n"
               "def py_main(a):\n"
               "    return py_helper(a)\n");
    write_text(ws / "native" / "lib.hpp", "#pragma once\nint cpp_helper(int a);\n");
    write_text(ws / "native" / "lib.cpp",
               "#include \"lib.hpp\"\n"
               "\n"
               "int cpp_helper(int a) {\n"
               "    return a + 1;\n"
               "}\n");
}

std::vector<std::uint8_t> solid_png(int width, int height, int r, int g, int b) {
    std::vector<std::uint8_t> raw(static_cast<std::size_t>(height) * (1 + width * 3));
    std::size_t pos = 0;
    for (int y = 0; y < height; ++y) {
        raw[pos++] = 0;  // filter: none
        for (int x = 0; x < width; ++x) {
            raw[pos++] = static_cast<std::uint8_t>(r);
            raw[pos++] = static_cast<std::uint8_t>(g);
            raw[pos++] = static_cast<std::uint8_t>(b);
        }
    }
    mz_ulong bound = mz_compressBound(static_cast<mz_ulong>(raw.size()));
    std::vector<std::uint8_t> idat(bound);
    mz_ulong idat_len = bound;
    if (mz_compress(idat.data(), &idat_len, raw.data(), static_cast<mz_ulong>(raw.size())) !=
        MZ_OK) {
        return {};
    }
    idat.resize(idat_len);

    auto be32 = [](std::uint32_t v, std::uint8_t* out) {
        out[0] = static_cast<std::uint8_t>(v >> 24);
        out[1] = static_cast<std::uint8_t>(v >> 16);
        out[2] = static_cast<std::uint8_t>(v >> 8);
        out[3] = static_cast<std::uint8_t>(v);
    };
    auto chunk = [&](const char* type, const std::uint8_t* data, std::size_t len,
                     std::vector<std::uint8_t>& out) {
        std::uint8_t header[8];
        be32(static_cast<std::uint32_t>(len), header);
        std::memcpy(header + 4, type, 4);
        out.insert(out.end(), header, header + 8);
        out.insert(out.end(), data, data + len);
        mz_ulong crc = mz_crc32(0, reinterpret_cast<const mz_uint8*>(type), 4);
        crc = mz_crc32(crc, data, len);
        std::uint8_t crc_bytes[4];
        be32(static_cast<std::uint32_t>(crc), crc_bytes);
        out.insert(out.end(), crc_bytes, crc_bytes + 4);
    };

    std::vector<std::uint8_t> png = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    std::uint8_t ihdr[13] = {};
    be32(static_cast<std::uint32_t>(width), ihdr);
    be32(static_cast<std::uint32_t>(height), ihdr + 4);
    ihdr[8] = 8;   // bit depth
    ihdr[9] = 2;   // color type: truecolor
    chunk("IHDR", ihdr, sizeof(ihdr), png);
    chunk("IDAT", idat.data(), idat.size(), png);
    chunk("IEND", nullptr, 0, png);
    return png;
}

std::size_t count_files(const std::filesystem::path& root, std::string_view ext) {
    std::error_code ec;
    std::size_t count = 0;
    for (std::filesystem::recursive_directory_iterator it(root, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (it->is_regular_file(ec) && it->path().extension() == ext) ++count;
    }
    return count;
}

#ifdef _WIN32
int count_processes_named(const std::wstring& exe_name) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    int count = 0;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snap, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, exe_name.c_str()) == 0) ++count;
        } while (Process32NextW(snap, &entry));
    }
    CloseHandle(snap);
    return count;
}

bool pid_alive(unsigned long pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (h == nullptr) return false;
    DWORD code = 0;
    const BOOL ok = GetExitCodeProcess(h, &code);
    CloseHandle(h);
    return ok != 0 && code == STILL_ACTIVE;
}
#else
int count_processes_named(const std::wstring& exe_name) {
#if defined(__linux__)
    std::string target = vibezoo::platform::utf16_to_utf8(exe_name);
    if (target.size() > 4 && target.compare(target.size() - 4, 4, ".exe") == 0) {
        target.resize(target.size() - 4);
    }
    int count = 0;
    std::error_code ec;
    for (std::filesystem::directory_iterator it("/proc", ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code entry_ec;
        if (!it->is_directory(entry_ec)) continue;
        const std::string pid_text = it->path().filename().string();
        if (pid_text.empty() ||
            !std::all_of(pid_text.begin(), pid_text.end(),
                         [](unsigned char c) { return std::isdigit(c) != 0; })) {
            continue;
        }
        char buf[4096];
        const ssize_t n = ::readlink((it->path() / "exe").c_str(), buf, sizeof(buf) - 1);
        if (n <= 0) continue;
        buf[n] = '\0';
        const std::string base = std::filesystem::path(buf).filename().string();
        if (base == target) ++count;
    }
    return count;
#else
    (void)exe_name;
    return 0;  // process snapshot is Linux-only on POSIX
#endif
}

bool pid_alive(unsigned long pid) {
    if (pid == 0) return false;
    if (::kill(static_cast<pid_t>(pid), 0) != 0) return errno == EPERM;
#if defined(__linux__)
    std::ifstream stat("/proc/" + std::to_string(pid) + "/stat");
    std::string line;
    if (std::getline(stat, line)) {
        const std::size_t rparen = line.rfind(')');
        if (rparen != std::string::npos && rparen + 2 < line.size() &&
            line[rparen + 2] == 'Z') {
            return false;  // zombie: not running, only awaiting reaping
        }
    }
#endif
    return true;
}
#endif

}  // namespace vztest
