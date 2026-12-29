// VibeZoo native -- shell-free child process execution.
// Never spawns cmd.exe /c or sh -c: exact CommandLineToArgvW-inverse quoting,
// CREATE_SUSPENDED -> AssignProcessToJobObject -> ResumeThread, async drain
// with a 4 MiB cap, wall-clock timeout kill. Children die with the process.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vibezoo::platform {

// Resolves a bare executable name (e.g. L"git") against the PATH directories
// only. The process CWD and the application directory are never searched, so
// a planted git.exe next to the workspace cannot hijack resolution.
// Returns an absolute path, or an empty string when nothing was found.
std::wstring resolve_executable(const std::wstring& name);

struct ProcessSpec {
    std::wstring command;  // absolute executable path (see resolve_executable)
    std::vector<std::wstring> args;
    std::optional<std::wstring> cwd;
    std::optional<std::string> stdin_data;  // none -> child stdin is the NUL device
    std::size_t max_output_bytes = 4 * 1024 * 1024;  // per-stream cap
    std::uint32_t timeout_ms = 15000;                // wall-clock
    // Environment handed to the child. Inheritance is off by default: only a
    // minimal allowlist (PATH, PATHEXT, SystemRoot, ComSpec, TEMP, TMP,
    // USERPROFILE, HOME, APPDATA, LOCALAPPDATA, ProgramFiles,
    // ProgramFiles(x86), NUMBER_OF_PROCESSORS, LANG, LC_ALL, TESSDATA_PREFIX,
    // GOPATH, GOROOT, GOCACHE, NODE_PATH) is copied from the parent, so
    // EXA_API_KEY, AWS_*, GITHUB_*, OPENAI_*, ANTHROPIC_*, *_TOKEN, *_SECRET
    // and *_KEY never reach child tools. Set inherit_secrets=true to opt into
    // the full parent environment; extra_env entries are merged on top of
    // whichever base is selected.
    bool inherit_secrets = false;
    std::vector<std::pair<std::wstring, std::wstring>> extra_env;
};

struct ProcessResult {
    std::uint32_t exit_code = 0;
    std::string stdout_text;  // raw bytes (callers decode)
    std::string stderr_text;
    bool timed_out = false;
};

// Quotes one argument exactly as CommandLineToArgvW expects (MSVCRT rules):
// 2*N+1 backslashes before a literal quote, 2*N before the closing quote.
// Throws std::invalid_argument on embedded NUL/CR/LF (fail-closed).
std::wstring quote_argument(std::wstring_view arg);

// Creates (once) the process-wide Job Object with
// JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE. Called at serve-stdio startup; it is
// the root of the per-run child jobs, so every descendant dies with the
// process while a single run() timeout only terminates its own job.
void register_process_job();

class ProcessRunner {
public:
    // Runs spec to completion; throws std::runtime_error only on OS-level
    // spawn failure. Bare command names are rejected fail-closed. Timeout
    // kills the run's own job tree and sets timed_out.
    static ProcessResult run(const ProcessSpec& spec);
};

}  // namespace vibezoo::platform
