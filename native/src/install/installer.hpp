// VibeZoo native -- built-in self-installer (blueprint §7.1-§7.4).
// Atomic self-copy with Windows rename-aside, non-destructive mcp_settings.json
// merger, block-scalar-safe custom_modes.yaml merger, project .roo/mcp.json
// hygiene. Shared path/JSON helpers are reused by `vibezoo doctor`.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "nlohmann/json.hpp"

namespace vibezoo::install {

using ordered_json = nlohmann::ordered_json;

struct InstallOptions {
    std::string tools = "all";            // all|zoo-code|antigravity|claude-code|cursor|cline
    std::filesystem::path workspace;      // reported workspace root (no writes)
    std::filesystem::path clean_project;  // remove mcpServers.vibezoo from <dir>\.roo\mcp.json
    std::filesystem::path bin_dir;        // override <VIBEZOO_HOME>\bin
    std::filesystem::path zoo_settings;   // explicit mcp_settings.json path (or its directory)
    bool no_modes = false;
    bool dry_run = false;
    bool force = false;
    bool json = false;
};

// ---------------------------------------------------------------------------
// Shared helpers
// ---------------------------------------------------------------------------

// The frozen 6 vz_* tool names in kToolDefinitions order.
std::vector<std::string> canonical_tool_names();

// Legacy vibezoo-entry keys purged by the mcp_settings merger (§7.3 rule 4).
const std::vector<std::string>& legacy_mcp_keys();

// Retired legacy VibeZoo MCP tool names (purged from alwaysAllow + modes).
const std::vector<std::string>& retired_tool_names();
bool is_retired_tool_name(std::string_view name);

// The 6 VibeZoo custom mode slugs, derived from the embedded template.
const std::vector<std::string>& vibezoo_mode_slugs();
bool is_vibezoo_mode_slug(std::string_view slug);

// UTF-8 <-> filesystem::path (Win32 paths are UTF-16 internally).
std::string path_to_utf8(const std::filesystem::path& p);
std::filesystem::path path_from_utf8(std::string_view s);

// Lowercase hex SHA-256 of a file; empty string when unreadable.
std::string sha256_file_hex(const std::filesystem::path& p);

// Local-time "YYYYMMDD_HHMMSS" used for .bak/.old suffixes.
std::string format_compact_timestamp(std::int64_t epoch_ms);

// Absolute path of the running executable (GetModuleFileNameW).
std::filesystem::path running_executable_path();

// <VIBEZOO_HOME>\bin (Windows) / <VIBEZOO_HOME>/bin (POSIX).
std::filesystem::path default_bin_dir();

// ---------------------------------------------------------------------------
// User PATH entry helpers (pure string logic; registry IO lives in path_env.cpp)
// Precondition: `entry` is a single directory WITHOUT a ';' character — both
// call sites pass the constant kUserPathEntry, and a ';' in `entry` would be
// treated as a separator, not directory content.
// ---------------------------------------------------------------------------

// True when `path_value` (a ';'-separated PATH) already contains `entry`.
// Comparison is case-insensitive, tolerates trailing backslashes / forward
// slashes, and matches both the literal directory and the %VAR% unexpanded
// form (e.g. C:\Users\X\.vibezoo\bin matches %USERPROFILE%\.vibezoo\bin).
bool path_contains_entry(std::string_view path_value, std::string_view entry);

// Appends `entry` to `current` with a single ';' separator; nullopt when the
// entry is already present. Output has no leading/trailing/double ';'.
std::optional<std::string> path_add_entry(std::string_view current, std::string_view entry);

// Removes every occurrence of `entry` from `current` and cleans separators;
// nullopt when the entry is absent.
std::optional<std::string> path_remove_entry(std::string_view current, std::string_view entry);

// Resolves the cmd.exe-safe install target (§7.2 step 2): default bin dir or
// requested_bin_dir, and the user-owned 8.3 short-path alias when the path is
// unsafe. Shared machine directories are never used: on failure this returns
// an empty path and fills *error_out with fail-closed guidance. create_dirs
// also creates parent directories and verifies writability.
std::filesystem::path resolve_install_target(const std::filesystem::path& requested_bin_dir,
                                             bool create_dirs,
                                             std::string* error_out = nullptr);

// Canonical path equality (case-insensitive on Windows).
bool same_path(const std::filesystem::path& a, const std::filesystem::path& b);

// Explicit --zoo-settings path (file or dir) else the first actually-existing
// VS Code (or VS Code Insiders) globalStorage settings dir, else the first
// discovered dir. Empty when nothing can be resolved.
std::filesystem::path resolve_settings_file(const std::filesystem::path& explicit_path);
std::filesystem::path resolve_settings_dir(const std::filesystem::path& explicit_path);

// Tolerant JSON file reader with UTF-8 BOM detection. `raw` excludes the BOM.
struct JsonFileDoc {
    bool exists = false;
    bool has_bom = false;
    bool parse_ok = false;
    bool is_object = false;
    std::string raw;
    ordered_json doc;
};
JsonFileDoc read_json_document(const std::filesystem::path& p,
                               std::size_t max_bytes = 16u * 1024u * 1024u);

// 2-space pretty JSON + LF, atomic write, mtime touch (Zoo Code file watcher).
bool write_json_document(const std::filesystem::path& p, const ordered_json& doc,
                         std::string& error);

// Outcome of one file-level installer operation (mcp_settings merge/remove,
// custom_modes merge/remove, config.json creation).
struct FileOpResult {
    std::string status;  // written|unchanged|cleaned|dry-run|skipped|missing|invalid|error|disabled
    std::string path;
    std::string message;
    std::string backup;
    bool changed = false;
    std::size_t item_count = 0;
};

// Slug-level view of a custom_modes.yaml document (doctor + merger tests).
struct CustomModesInfo {
    bool has_custom_modes_key = false;
    std::vector<std::string> slugs;
};
CustomModesInfo inspect_custom_modes(std::string_view yaml);
// Pure render of the merged custom_modes.yaml text for an existing document:
// replaces VibeZoo mode blocks in place and appends any missing ones. No disk
// I/O (merge_custom_modes wraps this with backup + atomic write).
std::string render_merged_custom_modes(std::string_view yaml);
std::string render_custom_modes_without_vibezoo(std::string_view yaml);
// Counts retired legacy tool-name references with identifier boundaries.
std::size_t count_retired_tool_refs(std::string_view text);

struct UninstallOptions {
    std::string tools = "all";            // all|zoo-code|antigravity|claude-code|cursor|cline
    std::filesystem::path zoo_settings;
    bool json = false;
};

int run_uninstall(const UninstallOptions& opts);
int run_uninstall_cli(const std::vector<std::string>& args);

// ---------------------------------------------------------------------------
// CLI entry points
// ---------------------------------------------------------------------------

// Parses `vibezoo install ...` (args includes argv[0] and "install").
int parse_install_args(const std::vector<std::string>& args, InstallOptions& opts,
                       std::string& error);
int run_install(const InstallOptions& opts);
int run_install_cli(const std::vector<std::string>& args);

}  // namespace vibezoo::install
