// VibeZoo native -- shell-free process execution.
// Win32: CreateProcessW + per-run Job Objects. POSIX: fork + execve with a
// per-run process group. The public API is UTF-8 (see process.hpp).
#include "process.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

#include "platform/platform.hpp"

namespace vibezoo::platform {

namespace {

// Environment allowlist for child processes (inherit_secrets == false).
// Deliberately excludes every credential-bearing variable (EXA_API_KEY,
// AWS_*, GITHUB_*, OPENAI_*, ANTHROPIC_*, *_TOKEN, *_SECRET, *_KEY).
// One UTF-8 list serves both backends: PATHEXT / ProgramFiles(x86) are only
// ever set on Windows, TMPDIR / XDG_* only on POSIX, so the union keeps a
// single literal while each backend simply never sees the other's names.
constexpr const char* const kAllowedEnvNames[] = {
    "PATH",       "PATHEXT",         "SystemRoot",   "ComSpec",
    "TEMP",       "TMP",             "USERPROFILE",  "HOME",
    "APPDATA",    "LOCALAPPDATA",    "ProgramFiles", "ProgramFiles(x86)",
    "NUMBER_OF_PROCESSORS", "LANG",  "LC_ALL",       "TESSDATA_PREFIX",
    "GOPATH",     "GOROOT",          "GOCACHE",      "NODE_PATH",
    "TMPDIR",     "XDG_CONFIG_HOME", "XDG_DATA_HOME",
};

}  // namespace

}  // namespace vibezoo::platform

#if !defined(_WIN32)

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>

#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <crt_externs.h>
#else
extern char** environ;
#endif
#ifdef __linux__
#include <sys/prctl.h>
#endif

namespace vibezoo::platform {

namespace {

bool is_absolute_path(const std::string& command) {
    return !command.empty() && command.front() == '/';
}

char** parent_environ() {
#if defined(__APPLE__)
    return *_NSGetEnviron();
#else
    return ::environ;
#endif
}

// Process group of the run currently executing in this process. The atexit
// handler kills it so a runaway child tree cannot outlive an exit() taken
// while run() is still blocked in its poll loop.
std::atomic<pid_t> g_active_group{0};

void kill_active_group() {
    const pid_t pgid = g_active_group.load();
    if (pgid > 0) ::killpg(pgid, SIGKILL);
}

void ensure_process_cleanup_registered() {
    static const bool registered = [] {
        // A child that closes stdin early (payload larger than the pipe
        // buffer) would otherwise raise SIGPIPE in THIS process and kill it.
        // Children reset the disposition to SIG_DFL right before execve so
        // they keep the default behaviour.
        ::signal(SIGPIPE, SIG_IGN);
        std::atexit(kill_active_group);
        return true;
    }();
    (void)registered;
}

struct ActiveGroupGuard {
    explicit ActiveGroupGuard(pid_t pgid) { g_active_group.store(pgid); }
    ~ActiveGroupGuard() { g_active_group.store(0); }
    ActiveGroupGuard(const ActiveGroupGuard&) = delete;
    ActiveGroupGuard& operator=(const ActiveGroupGuard&) = delete;
};

void upsert_env(std::vector<std::pair<std::string, std::string>>& entries,
                const std::string& name, const std::string& value) {
    for (auto& entry : entries) {
        if (entry.first == name) {
            entry.second = value;
            return;
        }
    }
    entries.emplace_back(name, value);
}

// Builds the "NAME=VALUE" strings handed to execve. inherit_secrets=false
// starts from the allowlist only; true starts from the full parent environ.
// extra_env is merged on top in both modes and wins on name collisions.
std::vector<std::string> build_environment(const ProcessSpec& spec) {
    std::vector<std::pair<std::string, std::string>> entries;
    if (spec.inherit_secrets) {
        for (char** e = parent_environ(); e != nullptr && *e != nullptr; ++e) {
            const std::string_view entry(*e);
            const std::size_t eq = entry.find('=');
            if (eq == std::string_view::npos || eq == 0) continue;
            entries.emplace_back(std::string(entry.substr(0, eq)),
                                 std::string(entry.substr(eq + 1)));
        }
    } else {
        for (const char* name : kAllowedEnvNames) {
            const char* value = ::getenv(name);
            if (value != nullptr) entries.emplace_back(name, value);
        }
    }
    for (const auto& [name, value] : spec.extra_env) {
        if (name.empty() || name.front() == '=' || name.find('=') != std::string::npos ||
            name.find('\0') != std::string::npos || value.find('\0') != std::string::npos) {
            throw std::invalid_argument("invalid extra_env entry for child process");
        }
        upsert_env(entries, name, value);
    }
    std::vector<std::string> out;
    out.reserve(entries.size());
    for (const auto& [name, value] : entries) out.push_back(name + "=" + value);
    return out;
}

// pipe2(O_CLOEXEC) where the platform has it (Linux, the BSDs); macOS only
// offers pipe() + FD_CLOEXEC (POSIX.1-2008 equivalent modulo concurrent forks).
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

}  // namespace

void register_process_job() {}

std::string resolve_executable(const std::string& name) {
    if (name.empty()) return {};
    // Already absolute (callers pass a known absolute path): keep as-is.
    if (is_absolute_path(name)) return name;
    // Reject path separators (e.g. "../evil", "sub/tool", "a\\b") so they can
    // never be appended to a PATH directory. Nothing is appended to the name
    // (no ".exe" equivalent), so the PATH entry must contain it verbatim.
    if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos) return {};

    const char* path_env = ::getenv("PATH");
    if (path_env == nullptr) return {};

    auto strip_trailing_slashes = [](std::string s) {
        while (s.size() > 1 && s.back() == '/') s.pop_back();
        return s;
    };

    std::string cwd;
    {
        std::error_code ec;
        const std::filesystem::path current = std::filesystem::current_path(ec);
        if (!ec) cwd = strip_trailing_slashes(current.string());
    }

    auto probe = [](const std::string& dir, const std::string& file, std::string& out) -> bool {
        if (dir.empty()) return false;
        std::string candidate = dir;
        if (candidate.back() != '/') candidate.push_back('/');
        candidate += file;
        struct stat st {};
        if (::stat(candidate.c_str(), &st) != 0) return false;
        if (!S_ISREG(st.st_mode)) return false;
        if (::access(candidate.c_str(), X_OK) != 0) return false;
        out = std::move(candidate);
        return true;
    };

    // Enumerate PATH entries explicitly. Only absolute entries are probed and
    // the process CWD is skipped: ".", "" or "bin" would resolve against the
    // workspace, the very thing this resolver exists to avoid.
    const std::string_view path(path_env);
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t colon = path.find(':', start);
        const std::string_view entry =
            path.substr(start, colon == std::string_view::npos ? std::string_view::npos
                                                               : colon - start);
        const std::string dir = strip_trailing_slashes(std::string(entry));
        if (!dir.empty() && dir.front() == '/' && dir != cwd) {
            std::string resolved;
            if (probe(dir, name, resolved)) return resolved;
        }
        if (colon == std::string_view::npos) break;
        start = colon + 1;
    }
    return {};
}

std::string quote_argument(std::string_view arg) {
    if (arg.find('\0') != std::string_view::npos ||
        arg.find('\r') != std::string_view::npos ||
        arg.find('\n') != std::string_view::npos) {
        throw std::invalid_argument("process argument contains forbidden control character");
    }
    // execve takes an argv array, so no argument ever passes through a shell.
    // This rendering is defensive: plain shell-safe tokens stay bare, and
    // anything with whitespace, quotes or shell metacharacters is single
    // quoted with the standard '\'' escape.
    bool bare = !arg.empty();
    for (const char c : arg) {
        const bool safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                          (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '/' ||
                          c == '-' || c == '+' || c == ':' || c == '@' || c == '%' || c == '=';
        if (!safe) {
            bare = false;
            break;
        }
    }
    if (bare) return std::string(arg);
    std::string out;
    out.reserve(arg.size() + 2);
    out.push_back('\'');
    for (const char c : arg) {
        if (c == '\'') {
            out += "'\\''";
        } else {
            out.push_back(c);
        }
    }
    out.push_back('\'');
    return out;
}

ProcessResult ProcessRunner::run(const ProcessSpec& spec) {
    if (spec.command.empty()) throw std::invalid_argument("empty process command");
    // Fail closed on bare names: a relative command would resolve against the
    // workspace CWD (planted tool = RCE), and execve never searches PATH.
    if (!is_absolute_path(spec.command)) {
        throw std::runtime_error(
            "process command must be an absolute path (resolve_executable): " + spec.command);
    }
    ensure_process_cleanup_registered();

    // argv/envp are built BEFORE fork: between fork and execve the child may
    // only call async-signal-safe functions (no allocation, no locks), so it
    // must not build any of these itself.
    std::vector<std::string> argv_storage;
    argv_storage.reserve(spec.args.size() + 1);
    argv_storage.push_back(spec.command);
    for (const std::string& a : spec.args) argv_storage.push_back(a);
    std::vector<char*> argv;
    argv.reserve(argv_storage.size() + 1);
    for (std::string& s : argv_storage) argv.push_back(s.data());
    argv.push_back(nullptr);

    std::vector<std::string> env_storage = build_environment(spec);
    std::vector<char*> envp;
    envp.reserve(env_storage.size() + 1);
    for (std::string& s : env_storage) envp.push_back(s.data());
    envp.push_back(nullptr);

    const std::string cwd = spec.cwd.value_or(std::string{});
    std::string stdin_payload;
    if (spec.stdin_data.has_value()) stdin_payload = *spec.stdin_data;

    int out_r = -1, out_w = -1, err_r = -1, err_w = -1;
    int in_r = -1, in_w = -1, rep_r = -1, rep_w = -1;
    auto close_pre_fork = [&] {
        for (int* fd : {&out_r, &out_w, &err_r, &err_w, &in_r, &in_w, &rep_r, &rep_w}) {
            if (*fd >= 0) {
                ::close(*fd);
                *fd = -1;
            }
        }
    };
    auto make_pipe = [](int& r, int& w) -> bool {
        int fds[2] = {-1, -1};
        if (!make_pipe_cloexec(fds)) return false;
        r = fds[0];
        w = fds[1];
        return true;
    };

    if (!make_pipe(out_r, out_w) || !make_pipe(err_r, err_w) || !make_pipe(rep_r, rep_w)) {
        close_pre_fork();
        throw std::runtime_error("pipe failed for child process");
    }
    if (spec.stdin_data.has_value()) {
        if (!make_pipe(in_r, in_w)) {
            close_pre_fork();
            throw std::runtime_error("pipe failed for child process stdin");
        }
    } else {
        // Child stdin defaults to /dev/null: never the parent's own stdin,
        // which a grandchild could otherwise read.
        in_r = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (in_r < 0) {
            close_pre_fork();
            throw std::runtime_error("cannot open /dev/null for child stdin");
        }
    }

    // If the parent has a closed standard descriptor, pipe() can hand back
    // 0/1/2; the three dup2() calls below would then clobber each other. Move
    // every child-side end above stderr first.
    auto move_above_stdio = [](int& fd) -> bool {
        if (fd < 0 || fd > 2) return true;
        const int moved = ::fcntl(fd, F_DUPFD_CLOEXEC, 3);
        if (moved < 0) return false;
        ::close(fd);
        fd = moved;
        return true;
    };
    if (!move_above_stdio(in_r) || !move_above_stdio(out_w) || !move_above_stdio(err_w) ||
        !move_above_stdio(rep_w)) {
        close_pre_fork();
        throw std::runtime_error("fcntl(F_DUPFD_CLOEXEC) failed for child descriptors");
    }

#ifdef __linux__
    const pid_t parent_pid = ::getpid();
#endif
    const pid_t pid = ::fork();
    if (pid < 0) {
        close_pre_fork();
        throw std::runtime_error("fork failed for child process");
    }

    if (pid == 0) {
        // ---- child: async-signal-safe calls only (no allocation, no locks) ----
        // Own process group: a timeout (or the parent's exit) can killpg() the
        // run's whole tree without touching the parent.
        ::setpgid(0, 0);
#ifdef __linux__
        // Nice-to-have: take the child down when the parent dies mid-run.
        ::prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (::getppid() != parent_pid) ::_exit(127);
#endif
        // Undo the parent's SIG_IGN so the child keeps the default disposition.
        ::signal(SIGPIPE, SIG_DFL);
        auto report_and_exit = [&](int err) {
            const int code = err;
            const ssize_t ignored = ::write(rep_w, &code, sizeof(code));
            (void)ignored;
            ::_exit(127);
        };
        if (::dup2(in_r, STDIN_FILENO) < 0 || ::dup2(out_w, STDOUT_FILENO) < 0 ||
            ::dup2(err_w, STDERR_FILENO) < 0) {
            report_and_exit(errno);
        }
        // Close every inherited descriptor above stderr (the parent's MCP
        // stdio, sockets, file handles). Our own pipe ends are O_CLOEXEC too,
        // so execve closes them even if the loop is capped.
        long open_max = ::sysconf(_SC_OPEN_MAX);
        if (open_max < 64) open_max = 64;
        const int close_limit = static_cast<int>(std::min<long>(open_max, 65536));
        for (int fd = 3; fd < close_limit; ++fd) {
            if (fd != rep_w) ::close(fd);
        }
        if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) report_and_exit(errno);
        ::execve(argv[0], argv.data(), envp.data());
        report_and_exit(errno);
        ::_exit(127);  // unreachable: report_and_exit never returns
    }

    // ---- parent ----
    const ActiveGroupGuard active_group(pid);
    ::close(out_w);
    out_w = -1;
    ::close(err_w);
    err_w = -1;
    ::close(in_r);
    in_r = -1;
    ::close(rep_w);
    rep_w = -1;

    auto kill_and_reap = [&] {
        ::killpg(pid, SIGKILL);
        int st = 0;
        while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
        }
    };
    auto close_parent_ends = [&] {
        for (int* fd : {&out_r, &err_r, &in_w}) {
            if (*fd >= 0) {
                ::close(*fd);
                *fd = -1;
            }
        }
    };

    // The report pipe is O_CLOEXEC in the child: EOF here means execve
    // succeeded, 4 bytes mean it (or the setup before it) failed.
    int exec_errno = 0;
    {
        struct pollfd report {};
        report.fd = rep_r;
        report.events = POLLIN;
        if (::poll(&report, 1, 10000) > 0) {
            int code = 0;
            if (::read(rep_r, &code, sizeof(code)) == static_cast<ssize_t>(sizeof(code))) {
                exec_errno = code;
            }
        }
        ::close(rep_r);
        rep_r = -1;
    }
    if (exec_errno != 0) {
        close_parent_ends();
        int st = 0;
        while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
        }
        throw std::runtime_error("execve failed for: " + spec.command + ": " +
                                 std::strerror(exec_errno));
    }

    ProcessResult result;
    try {
        auto set_nonblocking = [](int fd) -> bool {
            const int flags = ::fcntl(fd, F_GETFL, 0);
            if (flags < 0) return false;
            return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
        };
        if (!set_nonblocking(out_r) || !set_nonblocking(err_r) ||
            (in_w >= 0 && !set_nonblocking(in_w))) {
            throw std::runtime_error("fcntl(O_NONBLOCK) failed for child process pipes");
        }

        std::size_t stdin_off = 0;
        if (in_w >= 0 && stdin_payload.empty()) {
            ::close(in_w);
            in_w = -1;
        }

        const std::size_t cap = spec.max_output_bytes;
        bool out_eof = false;
        bool err_eof = false;
        bool child_exited = false;
        int status = 0;
        bool group_killed = false;
        std::chrono::steady_clock::time_point give_up_at{};
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(spec.timeout_ms);
        char buf[64 * 1024];

        auto drain = [&](int& fd, std::string& sink, bool& eof) {
            while (true) {
                const ssize_t got = ::read(fd, buf, sizeof(buf));
                if (got > 0) {
                    if (sink.size() < cap) {
                        const std::size_t room = cap - sink.size();
                        sink.append(buf, std::min<std::size_t>(room, static_cast<std::size_t>(got)));
                    }
                    // beyond the cap: keep reading (discarding) so the child never blocks
                    if (static_cast<std::size_t>(got) < sizeof(buf)) return;
                    continue;
                }
                if (got == 0) break;
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) return;
                break;
            }
            eof = true;
            ::close(fd);
            fd = -1;
        };

        auto feed_stdin = [&] {
            while (in_w >= 0 && stdin_off < stdin_payload.size()) {
                const ssize_t wrote = ::write(in_w, stdin_payload.data() + stdin_off,
                                              stdin_payload.size() - stdin_off);
                if (wrote > 0) {
                    stdin_off += static_cast<std::size_t>(wrote);
                    continue;
                }
                if (wrote < 0 && errno == EINTR) continue;
                if (wrote < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
                // EPIPE / any write error: the child closed its stdin early.
                ::close(in_w);
                in_w = -1;
                return;
            }
            if (in_w >= 0 && stdin_off >= stdin_payload.size()) {
                // Close promptly so a child reading stdin to EOF sees EOF now.
                ::close(in_w);
                in_w = -1;
            }
        };

        while (true) {
            struct pollfd pfds[3] = {};
            int nfds = 0;
            int out_slot = -1;
            int err_slot = -1;
            int in_slot = -1;
            if (!out_eof && out_r >= 0) {
                out_slot = nfds;
                pfds[nfds].fd = out_r;
                pfds[nfds].events = POLLIN;
                ++nfds;
            }
            if (!err_eof && err_r >= 0) {
                err_slot = nfds;
                pfds[nfds].fd = err_r;
                pfds[nfds].events = POLLIN;
                ++nfds;
            }
            if (in_w >= 0) {
                in_slot = nfds;
                pfds[nfds].fd = in_w;
                pfds[nfds].events = POLLOUT;
                ++nfds;
            }
            const int ready = ::poll(pfds, static_cast<nfds_t>(nfds), 15);
            if (ready > 0) {
                constexpr short kReady = POLLIN | POLLHUP | POLLERR | POLLNVAL;
                if (out_slot >= 0 && (pfds[out_slot].revents & kReady) != 0) {
                    drain(out_r, result.stdout_text, out_eof);
                }
                if (err_slot >= 0 && (pfds[err_slot].revents & kReady) != 0) {
                    drain(err_r, result.stderr_text, err_eof);
                }
                if (in_slot >= 0 &&
                    (pfds[in_slot].revents & (POLLOUT | POLLERR | POLLHUP | POLLNVAL)) != 0) {
                    feed_stdin();
                }
            }

            if (!child_exited) {
                int st = 0;
                const pid_t reaped = ::waitpid(pid, &st, WNOHANG);
                if (reaped == pid) {
                    child_exited = true;
                    status = st;
                } else if (reaped < 0 && errno == ECHILD) {
                    child_exited = true;
                }
            }

            const auto now = std::chrono::steady_clock::now();
            if (!group_killed && (child_exited || now >= deadline)) {
                if (!child_exited) result.timed_out = true;
                // Mirror the Win32 job close: the run's whole process group
                // dies with the run, so a timeout cancels its own tree and a
                // normal exit still reaps straggler grandchildren.
                ::killpg(pid, SIGKILL);
                group_killed = true;
                give_up_at = now + std::chrono::seconds(5);
            }
            if (child_exited && out_eof && err_eof && in_w < 0) break;
            if (group_killed && now >= give_up_at) break;
        }

        if (!child_exited) {
            int st = 0;
            const pid_t reaped = ::waitpid(pid, &st, WNOHANG);
            if (reaped == pid) {
                child_exited = true;
                status = st;
            }
        }
        close_parent_ends();
        if (child_exited && WIFEXITED(status)) {
            result.exit_code = static_cast<std::uint32_t>(WEXITSTATUS(status));
        } else if (child_exited && WIFSIGNALED(status)) {
            result.exit_code = static_cast<std::uint32_t>(128 + WTERMSIG(status));
        }
        return result;
    } catch (...) {
        kill_and_reap();
        close_parent_ends();
        throw;
    }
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
// merged on top in both modes and wins on name collisions; it arrives as
// UTF-8 (process.hpp contract) and is widened here.
std::vector<wchar_t> build_environment_block(const ProcessSpec& spec) {
    std::vector<std::pair<std::wstring, std::wstring>> entries;
    if (spec.inherit_secrets) {
        entries = collect_parent_environment();
    } else {
        for (const char* name : kAllowedEnvNames) {
            const std::wstring wide_name = utf8_to_utf16(name);
            if (const auto value = read_env_value(wide_name.c_str())) {
                entries.emplace_back(wide_name, *value);
            }
        }
    }
    for (const auto& [name, value] : spec.extra_env) {
        if (name.empty() || name.front() == '=' || name.find('=') != std::string::npos ||
            name.find('\0') != std::string::npos || value.find('\0') != std::string::npos) {
            throw std::invalid_argument("invalid extra_env entry for child process");
        }
        upsert_env(entries, utf8_to_utf16(name), utf8_to_utf16(value));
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

std::wstring resolve_executable_wide(const std::wstring& name) {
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

std::wstring quote_argument_wide(std::wstring_view arg) {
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

std::string resolve_executable(const std::string& name) {
    const std::wstring resolved = resolve_executable_wide(utf8_to_utf16(name));
    if (resolved.empty()) return {};
    return utf16_to_utf8(resolved);
}

std::string quote_argument(std::string_view arg) {
    if (arg.find('\0') != std::string_view::npos ||
        arg.find('\r') != std::string_view::npos ||
        arg.find('\n') != std::string_view::npos) {
        throw std::invalid_argument("process argument contains forbidden control character");
    }
    return utf16_to_utf8(quote_argument_wide(utf8_to_utf16(arg)));
}

ProcessResult ProcessRunner::run(const ProcessSpec& spec) {
    if (spec.command.empty()) throw std::invalid_argument("empty process command");
    // UTF-8 -> UTF-16 happens here, at the CreateProcessW boundary.
    const std::wstring command_w = utf8_to_utf16(spec.command);
    // Fail closed on bare names: CreateProcessW would otherwise search the
    // application dir and the process CWD first (planted git.exe = RCE).
    if (!is_absolute_path(command_w)) {
        throw std::runtime_error("process command must be an absolute path (resolve_executable): " +
                                 spec.command);
    }

    // Build the command line: command token + quoted args (CreateProcessW
    // parses it back via CommandLineToArgvW rules, so the command itself must
    // be quoted the same way when it contains spaces).
    std::wstring cmdline = quote_argument_wide(command_w);
    for (const std::string& a : spec.args) {
        cmdline.push_back(L' ');
        cmdline += quote_argument_wide(utf8_to_utf16(a));
    }

    std::wstring cwd_w;
    if (spec.cwd.has_value()) cwd_w = utf8_to_utf16(*spec.cwd);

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
        cwd_w.empty() ? nullptr : cwd_w.c_str(),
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
        throw std::runtime_error("CreateProcessW failed for: " + spec.command);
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
            throw std::runtime_error("AssignProcessToJobObject failed for: " + spec.command);
        }
    }
    if (::ResumeThread(thread_handle.get()) == static_cast<DWORD>(-1)) {
        ::TerminateJobObject(job.get(), 1);
        throw std::runtime_error("ResumeThread failed for: " + spec.command);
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
