// VibeZoo native -- shared tool helpers (blueprint §3.5).
// Workspace confinement, Markdown helpers, UTF-8-safe token truncation.
#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "mcp/mcp_stdio.hpp"
#include "platform/process.hpp"

namespace vibezoo::tools {

// Workspace boundary: VIBEZOO_WORKSPACE_ROOT when set, else current_path()
// (Zoo Code sets cwd to workspaceFolders[0]). An explicit target_path
// (absolute, or relative to that boundary) is normalized and validated with
// path_within(base_root); when it names a regular file its parent becomes the
// returned root. Throws mcp::ToolError on escape or a forbidden root.
std::filesystem::path resolve_workspace_root(const std::optional<std::string>& target_path);

// Returns true when root is the canonical forbidden root or lies inside one.
bool is_forbidden_workspace_root(const std::filesystem::path& root);

// Confines candidate inside root (both canonicalized first). A relative
// candidate resolves against root (root / candidate), never the process cwd:
// - non-existent candidate: canonicalize parent_path() + filename, rejecting
//   ".." / "." filenames;
// - Windows: case-insensitive prefix match with trailing separator boundary
//   (D:\...\VibeZoo2 must not escape D:\...\VibeZoo); POSIX: exact prefix.
// Returns the canonicalized candidate. Throws mcp::ToolError on escape.
std::filesystem::path confine_to_directory(const std::filesystem::path& root,
                                           const std::filesystem::path& candidate);

// Builds a hardened git ProcessSpec running `git <subargs>` in `cwd`: injects
// global config overrides that disable repo-controlled code execution
// (-c core.fsmonitor=false -c core.hooksPath=(NUL|/dev/null)
// -c protocol.ext.allow=never -c credential.helper= -c core.sshCommand=false
// -c diff.external= -c core.pager=cat) and adds --no-textconv --no-ext-diff
// to `git diff` subcommands.
platform::ProcessSpec make_hardened_git_spec(const std::wstring& git,
                                             const std::filesystem::path& cwd,
                                             std::vector<std::wstring> subargs);

// Runs `git rev-parse --show-toplevel` through the absolute git resolved by
// platform::resolve_executable (with make_hardened_git_spec). Returns the
// repo root path (empty when git is unavailable or root is not inside a work
// tree). `error` carries a clean "git unavailable" message when resolution
// fails.
std::filesystem::path git_repo_root(const std::filesystem::path& root, std::string& error);

// Case-insensitive (Windows) / exact (POSIX) containment test with a trailing
// separator boundary: true when candidate is root itself or inside root.
bool path_is_within(const std::filesystem::path& root, const std::filesystem::path& candidate);

// ---------------------------------------------------------------------------
// Markdown helpers
// ---------------------------------------------------------------------------
std::string md_code_block(std::string_view language, std::string_view code);
std::string md_heading(int level, std::string_view text);
std::string md_bullets(const std::vector<std::string>& items);

// Wraps untrusted external content (web pages, search snippets, OCR, PDF/DOCX/
// file text) in a nonce-delimited <untrusted_content> boundary tag and
// neutralizes literal closing-tag sequences inside `body`.
std::string wrap_untrusted_content(std::string_view source, std::string_view body);

// ---------------------------------------------------------------------------
// Truncation
// ---------------------------------------------------------------------------
// Rough budget: ~4 characters per token.
constexpr std::size_t kCharsPerToken = 4;

std::size_t estimate_tokens(std::string_view text);

// Truncates to max_chars at a UTF-8 codepoint boundary (never splits a
// multi-byte sequence); appends "\n...[truncated]" when anything was cut.
std::string truncate_utf8(std::string_view text, std::size_t max_chars);

// Truncates to a rough token budget (4 chars/token) with the same guarantees.
std::string truncate_to_tokens(std::string_view text, std::size_t max_tokens);

}  // namespace vibezoo::tools
