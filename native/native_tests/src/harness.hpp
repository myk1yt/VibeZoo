// VibeZoo native_tests -- shared harness: CHECK framework, TempDir sandboxes,
// shell-free ChildSession (piped NDJSON stdio), env isolation, fixtures.
// Windows: CreateProcessW + UTF-16 argv. POSIX: fork + execve + UTF-8 argv
// (the wide-arg API is converted at the spawn boundary).
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "nlohmann/json.hpp"

namespace vztest {

using json = nlohmann::json;

// ---------------------------------------------------------------------------
// CHECK framework: counts failures, prints concise output, nonzero exit.
// ---------------------------------------------------------------------------
void check(bool ok, std::string_view what);
void logf(const char* fmt, ...);

#define VZ_CHECK(cond) ::vztest::check((cond), #cond)
#define VZ_CHECK_MSG(cond, msg) ::vztest::check((cond), (msg))

// Prints "[PASS]/[FAIL] <suite>: N checks, M failed, X ms" and returns
// 0 when every check passed.
int report(const char* suite);

class Stopwatch {
public:
    Stopwatch() : start_(std::chrono::steady_clock::now()) {}
    long long elapsed_ms() const {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - start_)
            .count();
    }
    long long elapsed_us() const {
        return std::chrono::duration_cast<std::chrono::microseconds>(
                   std::chrono::steady_clock::now() - start_)
            .count();
    }
    void reset() { start_ = std::chrono::steady_clock::now(); }

private:
    std::chrono::steady_clock::time_point start_;
};

// ---------------------------------------------------------------------------
// TempDir: isolated sandbox under %TEMP%\vibezoo_native_tests\<name>.
// The directory is recreated fresh on construction (only ever deletes this
// test's own tree inside %TEMP%).
// ---------------------------------------------------------------------------
class TempDir {
public:
    explicit TempDir(std::string_view name);
    ~TempDir() = default;
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    const std::filesystem::path& path() const { return path_; }
    // Creates and returns <path>/<rel>.
    std::filesystem::path sub(std::string_view rel) const;

private:
    std::filesystem::path path_;
};

// Redirects USERPROFILE / VIBEZOO_HOME / APPDATA / LOCALAPPDATA of the CURRENT
// process (and everything it spawns) into `home`. Home-based production paths
// (~/.vibezoo-errors, ~/.vibezoo-backup, ~/.vibezoo-*.json IPC files, VS Code
// globalStorage discovery) all resolve inside the sandbox. POSIX additionally
// sets HOME, which is what platform::home_dir() reads there.
void isolate_user_env(const std::filesystem::path& home);

// Portable process-environment access. Windows: GetEnvironmentVariableW /
// SetEnvironmentVariableW (mirrored into the CRT environment so in-process
// std::getenv() readers see the change). POSIX: getenv/setenv/unsetenv.
// std::nullopt clears the variable.
std::optional<std::wstring> get_env(const std::wstring& name);
void set_env(const std::wstring& name, const std::optional<std::wstring>& value);

std::filesystem::path exe_path();  // VIBEZOO_EXE_PATH (build vibezoo binary)

// ---------------------------------------------------------------------------
// Child process execution (shell-free: CreateProcessW on Windows, fork+execve
// on POSIX). Args are wide on both platforms; POSIX converts them to UTF-8.
// ---------------------------------------------------------------------------
struct RunResult {
    long long exit_code = -1;
    std::string out;   // UTF-8 stdout
    std::string err;   // UTF-8 stderr
    long long ms = 0;
    bool timed_out = false;
};

// Runs exe to completion with a drained pipe pair; closes stdin immediately.
RunResult run_exe(const std::filesystem::path& exe,
                  const std::vector<std::wstring>& args,
                  const std::filesystem::path& cwd, int timeout_ms = 60000);

// Extra environment overrides applied on top of the inherited environment.
using EnvOverrides = std::vector<std::pair<std::wstring, std::wstring>>;

class ChildSession {
public:
    // Spawns exe with args, redirected stdin/stdout/stderr (no console window
    // on Windows). Returns nullptr and fills *error on failure.
    static std::unique_ptr<ChildSession> spawn(const std::filesystem::path& exe,
                                               const std::vector<std::wstring>& args,
                                               const std::filesystem::path& cwd,
                                               const EnvOverrides& env_overrides,
                                               std::string* error);
    ~ChildSession();
    ChildSession(const ChildSession&) = delete;
    ChildSession& operator=(const ChildSession&) = delete;

    bool send_line(std::string_view utf8_line);  // appends '\n'
    bool send_raw(std::string_view bytes);       // no newline appended

    // Next stdout line within timeout_ms. Every line is CR-checked: a raw
    // '\r' anywhere records a harness failure (Zoo Code NDJSON contract).
    bool read_line(std::string& line, int timeout_ms);

    void close_stdin();
    // Waits up to timeout_ms for exit; returns false on timeout.
    bool wait_exit(int timeout_ms, long long* exit_code);

    std::string stderr_text() const;
    unsigned long pid() const { return pid_; }
    bool running() const { return running_.load(); }

private:
    ChildSession() = default;
    void pump_stdout();
    void pump_stderr();

#ifdef _WIN32
    void* process_ = nullptr;  // HANDLE
    void* stdin_write_ = nullptr;
    void* stdout_read_ = nullptr;
    void* stderr_read_ = nullptr;
#else
    int process_ = -1;      // child pid (-1 once reaped)
    int stdin_write_ = -1;  // pipe fds (-1 when closed)
    int stdout_read_ = -1;
    int stderr_read_ = -1;
#endif
    unsigned long pid_ = 0;

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::string> lines_;
    std::string stderr_buf_;
    bool stdout_eof_ = false;
    std::atomic<bool> running_{false};
    std::atomic<bool> stdin_closed_{false};
    std::thread stdout_thread_;
    std::thread stderr_thread_;
};

// ---------------------------------------------------------------------------
// NDJSON helpers over a ChildSession.
// ---------------------------------------------------------------------------
struct RpcReply {
    bool ok = false;      // a line was read and parsed as JSON
    json msg = json{};
    std::string error;    // parse failure detail
};

// Sends req (dumped + '\n') and reads exactly one reply line.
RpcReply rpc_roundtrip(ChildSession& s, const json& req, int timeout_ms = 15000);

// initialize handshake: protocolVersion "2025-11-25" must be echoed.
bool do_initialize(ChildSession& s, int id, std::string* error);

// tools/call request/reply.
RpcReply tool_call(ChildSession& s, int id, std::string_view tool, const json& args,
                   int timeout_ms = 30000);

// Result text of a successful tool reply (content[0].text); empty on error.
std::string result_text(const RpcReply& r);
bool result_is_error(const RpcReply& r);

// ---------------------------------------------------------------------------
// Fixtures.
// ---------------------------------------------------------------------------
void write_text(const std::filesystem::path& p, std::string_view content);
std::string read_text(const std::filesystem::path& p);

// Synthetic multi-language workspace with known symbols and a TS circular
// import pair (src/app.ts <-> src/util.ts).
void make_multilang_workspace(const std::filesystem::path& ws);

// Valid 8-bit RGB PNG, every pixel (r,g,b). Uses vendored miniz (zlib +
// crc32), so no checked-in binary fixtures are needed.
std::vector<std::uint8_t> solid_png(int width, int height, int r, int g, int b);

// Recursively counts files with the given extension under root.
std::size_t count_files(const std::filesystem::path& root, std::string_view ext);

// ---------------------------------------------------------------------------
// Process snapshot for zombie checks (Toolhelp32 on Windows, /proc on Linux;
// other POSIX hosts report 0).
// ---------------------------------------------------------------------------
int count_processes_named(const std::wstring& exe_name);  // case-insensitive
bool pid_alive(unsigned long pid);

}  // namespace vztest
