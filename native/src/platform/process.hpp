// VibeZoo native -- shell-free child process execution.
// Never spawns cmd.exe /c or sh -c. Win32: exact CommandLineToArgvW-inverse
// quoting, CREATE_SUSPENDED -> AssignProcessToJobObject -> ResumeThread;
// POSIX: fork + execve with a per-run process group (setpgid). Both backends
// drain both streams with a 4 MiB cap, kill the whole child tree on
// wall-clock timeout, and never copy the parent's credentials into the child.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vibezoo::platform {

// UTF-8 contract: every string in this header (executable path, argv tokens,
// working directory, extra_env names/values, captured stdout/stderr bytes) is
// UTF-8. Win32 converts to UTF-16 only at the CreateProcessW boundary; POSIX
// hands the bytes to execve untouched.
//
// Resolves a bare executable name (e.g. "git") against the PATH directories
// only. The process CWD and the application directory are never searched, so
// a planted git.exe next to the workspace cannot hijack resolution.
// Returns an absolute path, or an empty string when nothing was found.
std::string resolve_executable(const std::string& name);

struct ProcessSpec {
    std::string command;  // absolute executable path (see resolve_executable)
    std::vector<std::string> args;
    std::optional<std::string> cwd;         // UTF-8; none -> inherit parent cwd
    std::optional<std::string> stdin_data;  // none -> child stdin is the NUL device
    std::size_t max_output_bytes = 4 * 1024 * 1024;  // per-stream cap
    std::uint32_t timeout_ms = 15000;                // wall-clock
    // Environment handed to the child. Inheritance is off by default: only a
    // minimal allowlist (PATH, PATHEXT, SystemRoot, ComSpec, TEMP, TMP,
    // USERPROFILE, HOME, APPDATA, LOCALAPPDATA, ProgramFiles,
    // ProgramFiles(x86), NUMBER_OF_PROCESSORS, LANG, LC_ALL, TESSDATA_PREFIX,
    // GOPATH, GOROOT, GOCACHE, NODE_PATH, TMPDIR, XDG_CONFIG_HOME,
    // XDG_DATA_HOME) is copied from the parent, so EXA_API_KEY, AWS_*,
    // GITHUB_*, OPENAI_*, ANTHROPIC_*, *_TOKEN, *_SECRET and *_KEY never
    // reach child tools. Set inherit_secrets=true to opt into the full parent
    // environment; extra_env entries are merged on top of whichever base is
    // selected.
    bool inherit_secrets = false;
    std::vector<std::pair<std::string, std::string>> extra_env;
};

struct ProcessResult {
    std::uint32_t exit_code = 0;
    std::string stdout_text;  // raw bytes (callers decode)
    std::string stderr_text;
    bool timed_out = false;
};

// Win32: quotes one argument exactly as CommandLineToArgvW expects (MSVCRT
// rules: 2*N+1 backslashes before a literal quote, 2*N before the closing
// quote). POSIX: single-quote rendering ('...' with '\'' escapes); execve
// takes an argv array, so the result is defensive only.
// Both backends throw std::invalid_argument on embedded NUL/CR/LF (fail-closed).
std::string quote_argument(std::string_view arg);

// Creates (once) the process-wide Job Object with
// JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE. Called at serve-stdio startup; it is
// the root of the per-run child jobs, so every descendant dies with the
// process while a single run() timeout only terminates its own job.
// POSIX: no-op (each run owns a process group and an atexit cleanup kills it).
void register_process_job();

class ProcessRunner {
public:
    // Runs spec to completion; throws std::runtime_error only on OS-level
    // spawn failure. Bare command names are rejected fail-closed. Timeout
    // kills the run's own job tree and sets timed_out.
    static ProcessResult run(const ProcessSpec& spec);
};

}  // namespace vibezoo::platform
