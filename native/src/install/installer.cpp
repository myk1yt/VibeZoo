// VibeZoo native -- built-in self-installer implementation (blueprint §7.2-§7.4).
#include "install/installer.hpp"

#include "../settings.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <set>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <climits>
#include <mach-o/dyld.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "install/modes_yaml.hpp"
#include "install/path_env.hpp"
#include "install/path_ops.hpp"
#include "install/templates_embedded.hpp"
#include "mcp/tool_schemas.hpp"
#include "platform/crypto_hash.hpp"
#include "platform/i18n.hpp"
#include "platform/platform.hpp"
#include "version.hpp"

namespace vibezoo::install {

namespace {

constexpr std::size_t kMaxBinaryHashBytes = 512u * 1024u * 1024u;
constexpr std::size_t kMaxSettingsBytes = 16u * 1024u * 1024u;

// ---------------------------------------------------------------------------
// mcp_settings.json merger (§7.3)
// ---------------------------------------------------------------------------

// Create %VIBEZOO_HOME%\config.json with built-in defaults on first install.
// NEVER overwrites an existing file (user settings survive reinstalls).
FileOpResult ensure_user_config(bool dry_run) {
    FileOpResult r;
    const std::filesystem::path path = platform::vibezoo_home() / L"config.json";
    r.path = path_to_utf8(path);
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
        r.status = "exists";
        return r;
    }
    if (dry_run) {
        r.status = "dry-run";
        r.changed = false;
        return r;
    }
    const std::string text = settings::default_config_json().dump(2) + "\n";
    if (!platform::atomic_write_text(path, text)) {
        r.status = "error";
        r.message = "failed to write config.json";
        return r;
    }
    r.status = "written";
    r.changed = true;
    r.item_count = 1;
    return r;
}


// Canonical stdio entry; omits cwd/type, JSON-escapes command only (nlohmann
// handles escaping, no shell quotes), preserves custom env keys + user keys,
// purges legacy keys and retired tool names.
ordered_json build_vibezoo_entry(const std::filesystem::path& command_path,
                                 const ordered_json* existing, bool zoo_code_extras) {
    ordered_json entry = ordered_json::object();
    entry["command"] = path_to_utf8(command_path);
    ordered_json args = ordered_json::array();
    args.push_back("serve-stdio");
    entry["args"] = std::move(args);

    const ordered_json* old_env = nullptr;
    if (existing != nullptr) {
        const auto env_it = existing->find("env");
        if (env_it != existing->end() && env_it->is_object()) old_env = &(*env_it);
    }
    std::string lang;
    if (old_env != nullptr) {
        const auto lang_it = old_env->find("VIBEZOO_LANG");
        if (lang_it != old_env->end() && lang_it->is_string()) lang = lang_it->get<std::string>();
    }
    if (lang.empty()) {
        if (const auto env_lang = platform::getenv_utf8("VIBEZOO_LANG");
            env_lang && !env_lang->empty()) {
            lang = *env_lang;
        }
    }
    if (lang.empty()) lang = i18n::detect_system_locale();
    if (lang.empty()) lang = "en";
    ordered_json env = ordered_json::object();
    env["VIBEZOO_HOME"] = path_to_utf8(platform::vibezoo_home());
    env["VIBEZOO_LANG"] = lang;
    if (old_env != nullptr) {
        for (auto it = old_env->begin(); it != old_env->end(); ++it) {
            if (it.key() == "VIBEZOO_HOME" || it.key() == "VIBEZOO_LANG") continue;
            env[it.key()] = it.value();
        }
    }
    entry["env"] = std::move(env);

    if (zoo_code_extras) {
        entry["timeout"] = 120;
        // FIX-001 / FUP-008: least-privilege default for NEW entries: only the
        // read-only code graph tool is auto-approved. If an existing entry
        // holds the exact pre-Wave1 default set of all 6 tools (order-
        // independent), downgrade it to ["vz_code_graph"]. Any custom user
        // subset is preserved on merge; retired names are purged.
        ordered_json always = ordered_json::array();
        std::set<std::string> seen;
        always.push_back("vz_code_graph");
        seen.insert("vz_code_graph");
        if (existing != nullptr) {
            const auto allow_it = existing->find("alwaysAllow");
            if (allow_it != existing->end() && allow_it->is_array()) {
                std::set<std::string> existing_set;
                bool has_non_string = false;
                for (const auto& item : *allow_it) {
                    if (!item.is_string()) {
                        has_non_string = true;
                        continue;
                    }
                    const std::string name = item.get<std::string>();
                    if (!is_retired_tool_name(name)) existing_set.insert(name);
                }
                static const std::set<std::string> kPreWave1AllSix = {
                    "vz_code_graph", "vz_refactor",     "vz_audit",
                    "vz_whiteboard", "vz_inspect_file", "vz_web"};
                const bool is_pre_wave1_default =
                    !has_non_string && existing_set == kPreWave1AllSix;
                if (!is_pre_wave1_default) {
                    for (const auto& item : *allow_it) {
                        if (!item.is_string()) continue;
                        const std::string name = item.get<std::string>();
                        if (seen.count(name) != 0) continue;
                        if (is_retired_tool_name(name)) continue;
                        seen.insert(name);
                        always.push_back(name);
                    }
                }
            }
        }
        entry["alwaysAllow"] = std::move(always);
    }

    if (existing != nullptr) {
        const std::vector<std::string>& legacy = legacy_mcp_keys();
        for (auto it = existing->begin(); it != existing->end(); ++it) {
            const std::string key = it.key();
            if (key == "command" || key == "args" || key == "env" || key == "timeout" ||
                key == "alwaysAllow") {
                continue;
            }
            if (std::find(legacy.begin(), legacy.end(), key) != legacy.end()) continue;
            entry[key] = it.value();
        }
    }
    return entry;
}

FileOpResult merge_mcp_settings(const std::filesystem::path& settings_file,
                                const std::filesystem::path& command_path, bool zoo_code_extras,
                                bool dry_run) {
    FileOpResult r;
    r.path = path_to_utf8(settings_file);

    const JsonFileDoc doc = read_json_document(settings_file, kMaxSettingsBytes);
    if (doc.exists && (!doc.parse_ok || !doc.is_object)) {
        r.status = "error";
        r.message = "existing file is not a valid JSON object; left untouched";
        return r;
    }

    ordered_json root = doc.exists ? doc.doc : ordered_json::object();
    auto servers_it = root.find("mcpServers");
    if (servers_it != root.end() && !servers_it->is_object()) {
        r.status = "error";
        r.message = "mcpServers is not an object; left untouched";
        return r;
    }
    if (servers_it == root.end()) {
        root["mcpServers"] = ordered_json::object();
        servers_it = root.find("mcpServers");
    }
    ordered_json& servers = *servers_it;

    const auto old_it = servers.find("vibezoo");
    const ordered_json* old_entry =
        (old_it != servers.end() && old_it->is_object()) ? &(*old_it) : nullptr;
    ordered_json new_entry = build_vibezoo_entry(command_path, old_entry, zoo_code_extras);
    if (zoo_code_extras) {
        const auto allow_it = new_entry.find("alwaysAllow");
        if (allow_it != new_entry.end() && allow_it->is_array()) {
            r.item_count = allow_it->size();
        }
    }
    servers["vibezoo"] = std::move(new_entry);

    const bool content_equal = doc.exists && doc.parse_ok && doc.is_object && doc.doc == root;
    if (content_equal && !doc.has_bom) {
        r.status = "unchanged";
        r.message = "already canonical";
        return r;
    }
    if (dry_run) {
        r.status = "dry-run";
        r.changed = true;
        return r;
    }
    if (doc.exists) {
        r.backup = make_backup(settings_file);
        if (r.backup.empty()) {
            r.status = "error";
            r.message = "failed to create backup";
            return r;
        }
    }
    std::string err;
    if (!write_json_document(settings_file, root, err)) {
        r.status = "error";
        r.message = err;
        return r;
    }
    r.status = "written";
    r.changed = true;
    return r;
}

FileOpResult remove_mcp_vibezoo(const std::filesystem::path& mcp_path, bool dry_run) {
    FileOpResult r;
    r.path = path_to_utf8(mcp_path);

    const JsonFileDoc doc = read_json_document(mcp_path, kMaxSettingsBytes);
    if (!doc.exists) {
        r.status = "missing";
        r.message = "settings file not found";
        return r;
    }
    if (!doc.parse_ok || !doc.is_object) {
        r.status = "invalid";
        r.message = "settings file is not a valid JSON object; left untouched";
        return r;
    }
    ordered_json root = doc.doc;
    const auto servers_it = root.find("mcpServers");
    if (servers_it == root.end()) {
        r.status = "unchanged";
        r.message = "no mcpServers key";
        return r;
    }
    if (!servers_it->is_object()) {
        r.status = "invalid";
        r.message = "mcpServers is not an object; left untouched";
        return r;
    }
    const auto vit = servers_it->find("vibezoo");
    if (vit == servers_it->end()) {
        r.status = "unchanged";
        r.message = "no vibezoo entry";
        return r;
    }
    servers_it->erase(vit);
    if (dry_run) {
        r.status = "dry-run";
        r.changed = true;
        return r;
    }
    r.backup = make_backup(mcp_path);
    if (r.backup.empty()) {
        r.status = "error";
        r.message = "failed to create backup";
        return r;
    }
    std::string err;
    if (!write_json_document(mcp_path, root, err)) {
        r.status = "error";
        r.message = err;
        return r;
    }
    r.status = "cleaned";
    r.changed = true;
    return r;
}

// §7.3 rule 8: remove ONLY mcpServers.vibezoo, keep "mcpServers": {}.
FileOpResult clean_project_mcp(const std::filesystem::path& project_dir, bool dry_run) {
    return remove_mcp_vibezoo(project_dir / L".roo" / L"mcp.json", dry_run);
}

// ---------------------------------------------------------------------------
// CLI helpers
// ---------------------------------------------------------------------------

struct ToolTargets {
    bool zoo_code = false;
    bool antigravity = false;
    bool claude_code = false;
    bool cursor = false;
    bool cline = false;
    std::vector<std::string> names;
};

bool parse_tool_targets(const std::string& value, ToolTargets& out) {
    out = ToolTargets{};
    if (value == "all") {
        out.zoo_code = true;
        out.antigravity = true;
        out.claude_code = true;
        out.cursor = true;
        out.cline = true;
        out.names = {"zoo-code", "antigravity", "claude-code", "cursor", "cline"};
        return true;
    }
    if (value == "zoo-code") {
        out.zoo_code = true;
    } else if (value == "antigravity") {
        out.antigravity = true;
    } else if (value == "claude-code") {
        out.claude_code = true;
    } else if (value == "cursor") {
        out.cursor = true;
    } else if (value == "cline") {
        out.cline = true;
    } else {
        return false;
    }
    out.names = {value};
    return true;
}

std::size_t count_identifier_occurrences(std::string_view haystack, std::string_view needle) {
    auto is_ident = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '_';
    };
    std::size_t count = 0;
    std::size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string_view::npos) {
        const std::size_t end = pos + needle.size();
        const bool left_ok = pos == 0 || !is_ident(haystack[pos - 1]);
        const bool right_ok = end >= haystack.size() || !is_ident(haystack[end]);
        if (left_ok && right_ok) ++count;
        pos = end;
    }
    return count;
}

std::string string_field(const ordered_json& j, const char* key) {
    const auto it = j.find(key);
    if (it == j.end() || !it->is_string()) return "-";
    return it->get<std::string>();
}

bool bool_field(const ordered_json& j, const char* key) {
    const auto it = j.find(key);
    return it != j.end() && it->is_boolean() && it->get<bool>();
}

long long integer_field(const ordered_json& j, const char* key) {
    const auto it = j.find(key);
    return (it != j.end() && it->is_number_integer()) ? it->get<long long>() : 0;
}

void print_install_human(const ordered_json& report) {
    std::printf("vibezoo %s install%s\n", VIBEZOO_VERSION,
                bool_field(report, "dry_run") ? " (dry-run)" : "");
    const ordered_json& bin = report.at("binary");
    std::printf("  binary: %s -> %s%s\n", string_field(bin, "status").c_str(),
                string_field(bin, "target").c_str(),
                bool_field(bin, "renamed_aside") ? " (renamed aside old binary)" : "");
    const ordered_json& probe = report.at("probe");
    if (bool_field(probe, "ok")) {
        std::printf("  probe: ok (version %s, tool_count %lld)\n",
                    string_field(probe, "version").c_str(), integer_field(probe, "tool_count"));
    } else {
        std::string suffix;
        if (string_field(probe, "error") != "-") {
            suffix = " (" + string_field(probe, "error") + ")";
        }
        std::printf("  probe: %s%s\n", string_field(probe, "status").c_str(), suffix.c_str());
    }
    const ordered_json& mcp = report.at("mcp_settings");
    std::printf("  mcp_settings: %s -> %s\n", string_field(mcp, "status").c_str(),
                string_field(mcp, "path").c_str());
    const ordered_json& modes = report.at("custom_modes");
    std::printf("  custom_modes: %s -> %s\n", string_field(modes, "status").c_str(),
                string_field(modes, "path").c_str());
    const ordered_json& user_cfg = report.at("user_config");
    std::printf("  user_config: %s -> %s\n", string_field(user_cfg, "status").c_str(),
                string_field(user_cfg, "path").c_str());
    const ordered_json& clean = report.at("clean_project");
    std::printf("  clean_project: %s -> %s\n", string_field(clean, "status").c_str(),
                string_field(clean, "path").c_str());
    const ordered_json& others = report.at("other_targets");
    if (!others.is_array() || others.empty()) {
        std::printf("  other_targets: none\n");
    } else {
        for (const auto& t : others) {
            std::printf("  other_targets: %s %s -> %s\n", string_field(t, "id").c_str(),
                        string_field(t, "status").c_str(), string_field(t, "path").c_str());
        }
    }
    const std::string path_status = string_field(report, "path_entry");
    std::string path_suffix;
    if (path_status == "added") {
        path_suffix = " (restart your terminal)";
    } else if (path_status == "error") {
        const std::string detail = string_field(report, "path_entry_error");
        if (detail != "-") path_suffix = " (" + detail + ")";
    }
    std::printf("  path: %s -> %s%s\n", path_status.c_str(), kUserPathEntry, path_suffix.c_str());
    std::printf("  status: %s\n", string_field(report, "status").c_str());
}
}  // namespace

// ---------------------------------------------------------------------------
// Shared helper implementations
// ---------------------------------------------------------------------------

std::vector<std::string> canonical_tool_names() {
    std::vector<std::string> names;
    names.reserve(mcp::kToolCount);
    for (const mcp::ToolDefinition& def : mcp::kToolDefinitions) names.emplace_back(def.name);
    return names;
}

const std::vector<std::string>& legacy_mcp_keys() {
    static const std::vector<std::string> keys = {"url",      "type",    "headers",
                                                  "oauth",    "transport", "global",
                                                  "autoStart", "autoStartCommand",
                                                  "autoApprove"};
    return keys;
}

const std::vector<std::string>& retired_tool_names() {
    static const std::vector<std::string> names = {
        // Crow wrapper + preference tools
        "recall_project", "learn_preference", "get_preferences", "learn_project",
        // Zoo Code redundant tools + index cache
        "search_codebase", "embedding_health_check", "rebuild_code_index", "explain_code",
        "analyze_changes", "review_pr", "extract_patterns", "reverse_engineer",
        "generate_tests", "review_project", "analyze_coverage",
        // meta-router / setup / telemetry
        "ux_coordinator", "suggest_scenario", "vibezoo_setup", "vibezoo_feedback",
        // fix-loop engine
        "auto_fix_status", "retry_build", "check_intervention",
        // consolidated into the 6 vz_* tools
        "find_references", "summarize_architecture", "analyze_call_graph", "map_dependencies",
        "apply_patch", "refactor_across_files", "review_code", "draw_on_whiteboard",
        "get_whiteboard_state", "capture_screen", "analyze_uploaded_file",
        "aggregate_spatial_pixels", "check_uploaded_files", "web_search", "fetch_page",
        // legacy subagent / bug tools
        "find_bugs", "list_subagents", "use_subagent",
    };
    return names;
}

bool is_retired_tool_name(std::string_view name) {
    for (const std::string& retired : retired_tool_names()) {
        if (retired == name) return true;
    }
    return false;
}

const std::vector<std::string>& vibezoo_mode_slugs() {
    static const std::vector<std::string> slugs = [] {
        std::vector<std::string> out;
        for (const ModeBlock& block : parse_modes_document(kVibezooModeYaml).items) {
            if (!block.slug.empty()) out.push_back(block.slug);
        }
        return out;
    }();
    return slugs;
}

bool is_vibezoo_mode_slug(std::string_view slug) {
    for (const std::string& s : vibezoo_mode_slugs()) {
        if (s == slug) return true;
    }
    return false;
}

std::string path_to_utf8(const std::filesystem::path& p) {
#ifdef _WIN32
    return platform::utf16_to_utf8(p.wstring());
#else
    return p.string();
#endif
}

std::filesystem::path path_from_utf8(std::string_view s) {
#ifdef _WIN32
    return std::filesystem::path(platform::utf8_to_utf16(s));
#else
    return std::filesystem::path(std::string(s));
#endif
}

std::string sha256_file_hex(const std::filesystem::path& p) {
    const auto bytes = platform::read_file_bytes(p, kMaxBinaryHashBytes);
    if (!bytes) return {};
    const std::vector<std::uint8_t> digest = crypto::sha256(bytes->data(), bytes->size());
    return crypto::hex_encode(digest.data(), digest.size());
}

std::string format_compact_timestamp(std::int64_t epoch_ms) {
    const std::time_t secs = static_cast<std::time_t>(epoch_ms / 1000);
    std::tm tm{};
#ifdef _WIN32
    if (localtime_s(&tm, &secs) != 0) return "00000000_000000";
#else
    if (localtime_r(&secs, &tm) == nullptr) return "00000000_000000";
#endif
    char buf[32] = {};
    if (std::strftime(buf, sizeof(buf), "%Y%m%d_%H%M%S", &tm) == 0) return "00000000_000000";
    return std::string(buf);
}

std::filesystem::path running_executable_path() {
#ifdef _WIN32
    std::wstring buffer(32768, L'\0');
    const DWORD len =
        ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (len == 0 || len >= buffer.size()) return {};
    buffer.resize(len);
    return std::filesystem::path(buffer);
#elif defined(__APPLE__)
    char raw[4096];
    uint32_t size = static_cast<uint32_t>(sizeof(raw));
    if (::_NSGetExecutablePath(raw, &size) != 0) return {};
    char resolved[PATH_MAX];
    if (::realpath(raw, resolved) != nullptr) return std::filesystem::path(resolved);
    return std::filesystem::path(raw);
#else
    std::error_code ec;
    const std::filesystem::path p = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec) return p;
    return {};
#endif
}

std::filesystem::path default_bin_dir() { return platform::vibezoo_home() / L"bin"; }

std::filesystem::path resolve_settings_file(const std::filesystem::path& explicit_path) {
    if (!explicit_path.empty()) {
        if (path_is_directory_or_empty_name(explicit_path)) {
            return explicit_path / L"mcp_settings.json";
        }
        return explicit_path;
    }
    const std::vector<std::filesystem::path> dirs = platform::vscode_user_dirs();
    if (dirs.empty()) return {};
    for (const std::filesystem::path& dir : dirs) {
        std::error_code ec;
        if (std::filesystem::is_directory(dir, ec)) return dir / L"mcp_settings.json";
    }
    for (const std::filesystem::path& dir : dirs) {
        std::error_code ec;
        if (std::filesystem::is_directory(dir.parent_path(), ec)) {
            return dir / L"mcp_settings.json";
        }
    }
    return dirs.front() / L"mcp_settings.json";
}

std::filesystem::path resolve_settings_dir(const std::filesystem::path& explicit_path) {
    const std::filesystem::path file = resolve_settings_file(explicit_path);
    return file.empty() ? std::filesystem::path{} : file.parent_path();
}

JsonFileDoc read_json_document(const std::filesystem::path& p, std::size_t max_bytes) {
    JsonFileDoc out;
    std::error_code ec;
    out.exists = std::filesystem::exists(p, ec);
    if (!out.exists) return out;

    const auto bytes = platform::read_file_bytes(p, max_bytes + 3);
    if (!bytes) return out;  // exists but unreadable / larger than max_bytes
    std::size_t offset = 0;
    if (bytes->size() >= 3 && (*bytes)[0] == 0xEF && (*bytes)[1] == 0xBB && (*bytes)[2] == 0xBF) {
        out.has_bom = true;
        offset = 3;
    }
    out.raw.assign(reinterpret_cast<const char*>(bytes->data()) + offset, bytes->size() - offset);
    if (out.raw.size() > max_bytes) return out;
    if (out.raw.find_first_not_of(" \t\r\n") == std::string::npos) {
        out.parse_ok = true;
        out.is_object = true;
        out.doc = ordered_json::object();
        return out;
    }
    const ordered_json parsed = ordered_json::parse(out.raw, nullptr, false);
    if (parsed.is_discarded()) return out;
    out.parse_ok = true;
    out.is_object = parsed.is_object();
    out.doc = parsed;
    return out;
}

bool write_json_document(const std::filesystem::path& p, const ordered_json& doc,
                         std::string& error) {
    const std::string text =
        doc.dump(2, ' ', false, ordered_json::error_handler_t::replace) + "\n";
    if (!platform::atomic_write_text(p, text)) {
        error = "atomic write failed";
        return false;
    }
    touch_mtime(p);
    return true;
}

std::size_t count_retired_tool_refs(std::string_view text) {
    std::size_t total = 0;
    for (const std::string& name : retired_tool_names()) {
        // Zoo Code ships its own built-in apply_patch, so the bare name is not
        // by itself evidence of a dead VibeZoo reference.
        if (name == "apply_patch") continue;
        total += count_identifier_occurrences(text, name);
    }
    return total;
}

// ---------------------------------------------------------------------------
// Installer driver
// ---------------------------------------------------------------------------

namespace {

// FIX-066 rollback: restore the previous binary after a failed self-probe.
// A displaced old binary (rename-aside) is moved back; otherwise the freshly
// copied target goes to the Recycle Bin.
bool rollback_installed_binary(const std::filesystem::path& target, bool renamed_aside,
                               const std::filesystem::path& old_path) {
    std::error_code ec;
#ifdef _WIN32
    if (renamed_aside && !old_path.empty() && std::filesystem::exists(old_path, ec)) {
        return ::MoveFileExW(platform::path_for_io(old_path).c_str(),
                             platform::path_for_io(target).c_str(),
                             MOVEFILE_REPLACE_EXISTING) != 0;
    }
#else
    if (renamed_aside && !old_path.empty() && std::filesystem::exists(old_path, ec)) {
        std::filesystem::rename(old_path, target, ec);
        return !ec;
    }
#endif
    return platform::move_to_recycle_bin(target);
}

}  // namespace

int run_install(const InstallOptions& opts) {
    ToolTargets targets;
    if (!parse_tool_targets(opts.tools, targets)) {
        std::fprintf(stderr, "vibezoo install: unknown --tools value '%s'\n", opts.tools.c_str());
        return 2;
    }
    const bool explicit_ide_targets = opts.tools != "all";

    std::vector<std::string> errors;

    // ---- steps 1-7: atomic self-copy + probe ----
    const std::filesystem::path self = running_executable_path();
    std::string target_error;
    const std::filesystem::path target =
        resolve_install_target(opts.bin_dir, !opts.dry_run, &target_error);
    const std::string self_hash = sha256_file_hex(self);

    ordered_json bin = ordered_json::object();
    bin["source"] = self.empty() ? ordered_json(nullptr) : ordered_json(path_to_utf8(self));
    bin["target"] = target.empty() ? ordered_json(nullptr) : ordered_json(path_to_utf8(target));
    bin["sha256"] = self_hash.empty() ? ordered_json(nullptr) : ordered_json(self_hash);
    bin["renamed_aside"] = false;
    bin["old_path"] = nullptr;
    bin["displaced_swept"] = 0;
    bin["locking_processes"] = ordered_json::array();
    bin["error"] = nullptr;

    std::string bin_status;
    std::string bin_error;
    bool renamed_aside = false;
    std::filesystem::path old_path;
    std::vector<LockingProcess> locking;

    if (target.empty()) {
        bin_status = "error";
        bin_error = target_error.empty() ? "cannot resolve the install target" : target_error;
    } else if (self.empty() || self_hash.empty()) {
        bin_status = "error";
        bin_error = "cannot resolve the running executable path";
    } else {
        const std::size_t swept = sweep_displaced(target.parent_path(), opts.dry_run);
        bin["displaced_swept"] = swept;
        std::error_code ec;
        const bool target_exists = std::filesystem::exists(target, ec);
        if (target_exists && same_path(self, target)) {
            bin_status = "unchanged";  // running from the installed binary
        } else if (target_exists && !opts.force && sha256_file_hex(target) == self_hash) {
            bin_status = "unchanged";
        } else if (opts.dry_run) {
            bin_status = "dry-run";
        } else {
            const BinaryInstallResult res = install_binary_file(self, target, self_hash);
            if (res.ok) {
                bin_status = "installed";
                renamed_aside = res.renamed_aside;
                old_path = res.old_path;
            } else {
                bin_status = "error";
                bin_error = res.error;
                locking = res.locking;
            }
        }
    }

    // Step 7: hidden `<target> --version --json` self-probe. Runs BEFORE the
    // PATH registration and every IDE settings write (FIX-066 probe-before-
    // mutate): on failure the copied binary is rolled back and no settings
    // are touched.
    ordered_json probe = ordered_json::object();
    probe["ok"] = false;
    probe["status"] = "skipped";
    probe["version"] = nullptr;
    probe["tool_count"] = nullptr;
    probe["error"] = nullptr;
    bool probe_failed = false;
    if (!opts.dry_run && bin_status != "error") {
        const ProbeOutcome outcome = probe_binary(target);
        probe["ok"] = outcome.ok;
        probe["status"] = outcome.ok ? "pass" : "fail";
        if (!outcome.version.empty()) probe["version"] = outcome.version;
        if (outcome.tool_count > 0) probe["tool_count"] = outcome.tool_count;
        if (!outcome.ok) {
            probe["error"] = outcome.error;
            errors.push_back("probe: " + outcome.error);
            probe_failed = true;
            if (bin_status == "installed") {
                if (rollback_installed_binary(target, renamed_aside, old_path)) {
                    bin_status = "rolled_back";
                    bin["renamed_aside"] = false;
                    renamed_aside = false;
                } else {
                    bin_status = "error";
                    bin_error = "self-probe failed and the copied binary could not be rolled back";
                }
            }
        }
    }

    bin["status"] = bin_status;
    bin["renamed_aside"] = renamed_aside;
    if (!old_path.empty()) bin["old_path"] = path_to_utf8(old_path);
    if (!bin_error.empty()) {
        bin["error"] = bin_error;
        errors.push_back("binary: " + bin_error);
    }
    ordered_json lock_arr = ordered_json::array();
    for (const LockingProcess& lp : locking) {
        ordered_json item = ordered_json::object();
        item["pid"] = lp.pid;
        item["name"] = lp.name;
        lock_arr.push_back(std::move(item));
    }
    bin["locking_processes"] = std::move(lock_arr);

    // A failed binary step or a failed self-probe skips EVERY settings and
    // PATH mutation (FIX-066).
    const bool can_mutate = opts.dry_run || (bin_status != "error" && !probe_failed);

    // ---- user PATH registration (convenience; never fatal) ----
    std::string path_entry_status = "skipped";
    std::string path_entry_error;
    if (can_mutate && !target.empty() && user_path_entry_applies() &&
        is_canonical_user_bin_dir(target.parent_path())) {
        if (opts.dry_run) {
            path_entry_status = "dry-run";
        } else {
            const PathEntryOutcome outcome = update_user_path(true);
            path_entry_status = outcome.status;
            path_entry_error = outcome.error;
        }
    }

    // ---- Zoo Code mcp_settings.json (§7.3) ----
    ordered_json mcp = ordered_json::object();
    mcp["path"] = nullptr;
    mcp["status"] = "skipped";
    mcp["backup"] = nullptr;
    mcp["always_allow"] = 0;
    mcp["error"] = nullptr;
    std::string mcp_status = "skipped";
    if (can_mutate && targets.zoo_code) {
        const std::filesystem::path settings_file = resolve_settings_file(opts.zoo_settings);
        if (settings_file.empty()) {
            mcp["error"] = "no Zoo Code settings directory could be resolved";
        } else {
            mcp["path"] = path_to_utf8(settings_file);
            const FileOpResult fr = merge_mcp_settings(settings_file, target, true, opts.dry_run);
            mcp_status = fr.status;
            mcp["status"] = fr.status;
            mcp["always_allow"] = static_cast<std::uint64_t>(fr.item_count);
            if (!fr.backup.empty()) mcp["backup"] = fr.backup;
            if (fr.status == "error") {
                mcp["error"] = fr.message;
                errors.push_back("mcp_settings: " + fr.message);
            }
        }
    }

    // ---- custom_modes.yaml (§7.4) ----
    ordered_json modes = ordered_json::object();
    modes["path"] = nullptr;
    modes["status"] = "skipped";
    modes["modes"] = 0;
    modes["backup"] = nullptr;
    modes["error"] = nullptr;
    std::string modes_status = "skipped";
    if (!can_mutate) {
        modes_status = "skipped";
    } else if (opts.no_modes) {
        modes_status = "disabled";
        modes["status"] = "disabled";
    } else if (targets.zoo_code || !opts.zoo_settings.empty()) {
        const std::filesystem::path modes_dir = resolve_settings_dir(opts.zoo_settings);
        if (!modes_dir.empty()) {
            const std::filesystem::path modes_file = modes_dir / L"custom_modes.yaml";
            modes["path"] = path_to_utf8(modes_file);
            const FileOpResult fr = merge_custom_modes(modes_file, opts.dry_run);
            modes_status = fr.status;
            modes["status"] = fr.status;
            if (!fr.backup.empty()) modes["backup"] = fr.backup;
            if (fr.status == "error") {
                modes["error"] = fr.message;
                errors.push_back("custom_modes: " + fr.message);
            } else {
                modes["modes"] = static_cast<std::uint64_t>(vibezoo_mode_slugs().size());
            }
        }
    }

    // ---- project .roo/mcp.json hygiene (§7.3 rule 8) ----
    ordered_json user_cfg = ordered_json::object();
    user_cfg["path"] = nullptr;
    user_cfg["status"] = "skipped";
    user_cfg["error"] = nullptr;
    std::string user_cfg_status = "skipped";
    if (can_mutate) {
        const FileOpResult fr = ensure_user_config(opts.dry_run);
        user_cfg_status = fr.status;
        user_cfg["path"] = fr.path;
        user_cfg["status"] = fr.status;
        if (fr.status == "error") {
            user_cfg["error"] = fr.message;
            errors.push_back("config.json: " + fr.message);
        }
    }

    ordered_json clean = ordered_json::object();
    clean["path"] = nullptr;
    clean["status"] = "skipped";
    clean["removed"] = false;
    clean["backup"] = nullptr;
    clean["error"] = nullptr;
    std::string clean_status = "skipped";
    if (can_mutate && !opts.clean_project.empty()) {
        const FileOpResult fr = clean_project_mcp(opts.clean_project, opts.dry_run);
        clean_status = fr.status;
        clean["path"] = fr.path;
        clean["status"] = fr.status;
        clean["removed"] = fr.changed;
        if (!fr.backup.empty()) clean["backup"] = fr.backup;
        if (fr.status == "error" || fr.status == "invalid") clean["error"] = fr.message;
    }

    // ---- other IDE targets (§7.3 rule 9), per-target non-fatal isolation ----
    ordered_json others = ordered_json::array();
    bool other_written = false;
    const std::filesystem::path home = platform::home_dir();
    auto add_ide_target = [&](const char* id, bool enabled, const std::filesystem::path& file_path,
                              bool require_existing_dir) {
        ordered_json entry = ordered_json::object();
        entry["id"] = id;
        entry["path"] = path_to_utf8(file_path);
        entry["status"] = "skipped";
        entry["error"] = nullptr;
        const bool was_enabled = enabled && can_mutate;
        if (was_enabled) {
            std::error_code iec;
            if (require_existing_dir && !std::filesystem::is_directory(file_path.parent_path(), iec)) {
                entry["error"] = "IDE directory not present";
            } else {
                try {
                    const FileOpResult fr = merge_mcp_settings(file_path, target, false,
                                                               opts.dry_run);
                    entry["status"] = fr.status;
                    if (fr.status == "written") other_written = true;
                    if (fr.status == "error") {
                        entry["error"] = fr.message;
                        // Explicit --tools X failures are hard errors; --tools all
                        // only configures IDEs whose directory already exists.
                        errors.push_back(std::string("other_targets(") + id + "): " + fr.message);
                    }
                } catch (const std::exception& e) {
                    entry["status"] = "error";
                    entry["error"] = e.what();
                    errors.push_back(std::string("other_targets(") + id + "): " + e.what());
                }
            }
        }
        others.push_back(std::move(entry));
    };
    add_ide_target("antigravity", targets.antigravity,
                   home / ".gemini" / "config" / "plugins" / "vibezoo" / "mcp_config.json",
                   !explicit_ide_targets);
    add_ide_target("claude-code", targets.claude_code,
                   home / ".claude" / "plugins" / "vibezoo" / ".mcp.json",
                   !explicit_ide_targets);
    add_ide_target("cursor", targets.cursor, home / ".cursor" / "mcp.json",
                   !explicit_ide_targets);
    add_ide_target("cline", targets.cline, home / ".cline" / "mcp_settings.json",
                   !explicit_ide_targets);

    // ---- overall status ----
    std::string status;
    if (!errors.empty()) {
        status = "failed";
    } else if (opts.dry_run) {
        status = "dry-run";
    } else {
        const bool changed = bin_status == "installed" || mcp_status == "written" ||
                             modes_status == "written" || clean_status == "cleaned" ||
                             user_cfg_status == "written" || other_written ||
                             path_entry_status == "added";
        status = changed ? "installed" : "unchanged";
    }

    ordered_json report = ordered_json::object();
    report["version"] = VIBEZOO_VERSION;
    report["status"] = status;
    report["dry_run"] = opts.dry_run;
    report["force"] = opts.force;
    report["tools"] = targets.names;
    if (!opts.workspace.empty()) report["workspace"] = path_to_utf8(opts.workspace);
    report["binary"] = std::move(bin);
    report["probe"] = std::move(probe);
    report["mcp_settings"] = std::move(mcp);
    report["custom_modes"] = std::move(modes);
    report["user_config"] = std::move(user_cfg);
    report["clean_project"] = std::move(clean);
    report["other_targets"] = std::move(others);
    report["path_entry"] = path_entry_status;
    report["path_entry_error"] =
        path_entry_error.empty() ? ordered_json(nullptr) : ordered_json(path_entry_error);
    report["errors"] = errors;

    if (opts.json) {
        const std::string text =
            report.dump(2, ' ', false, ordered_json::error_handler_t::replace) + "\n";
        std::fwrite(text.data(), 1, text.size(), stdout);
    } else {
        print_install_human(report);
    }
    return status == "failed" ? 1 : 0;
}

int parse_install_args(const std::vector<std::string>& args, InstallOptions& opts,
                       std::string& error) {
    auto need_value = [&](std::size_t& i) -> const std::string* {
        if (i + 1 >= args.size()) {
            error = "missing value for " + args[i];
            return nullptr;
        }
        return &args[++i];
    };
    for (std::size_t i = 2; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "--tools") {
            const std::string* value = need_value(i);
            if (value == nullptr) return 2;
            ToolTargets probe;
            if (!parse_tool_targets(*value, probe)) {
                error = "invalid --tools value '" + *value +
                        "' (expected all|zoo-code|antigravity|claude-code|cursor|cline)";
                return 2;
            }
            opts.tools = *value;
        } else if (arg == "--workspace") {
            const std::string* value = need_value(i);
            if (value == nullptr) return 2;
            opts.workspace = path_from_utf8(*value);
        } else if (arg == "--clean-project") {
            const std::string* value = need_value(i);
            if (value == nullptr) return 2;
            opts.clean_project = path_from_utf8(*value);
        } else if (arg == "--bin-dir") {
            const std::string* value = need_value(i);
            if (value == nullptr) return 2;
            opts.bin_dir = path_from_utf8(*value);
        } else if (arg == "--zoo-settings") {
            const std::string* value = need_value(i);
            if (value == nullptr) return 2;
            opts.zoo_settings = path_from_utf8(*value);
        } else if (arg == "--no-modes") {
            opts.no_modes = true;
        } else if (arg == "--dry-run") {
            opts.dry_run = true;
        } else if (arg == "--force") {
            opts.force = true;
        } else if (arg == "--json") {
            opts.json = true;
        } else {
            error = "unknown argument '" + arg + "'";
            return 2;
        }
    }
    return 0;
}

int run_install_cli(const std::vector<std::string>& args) {
    InstallOptions opts;
    std::string error;
    const int parse_rc = parse_install_args(args, opts, error);
    if (parse_rc != 0) {
        if (!error.empty()) std::fprintf(stderr, "vibezoo install: %s\n", error.c_str());
        return 2;
    }
    try {
        return run_install(opts);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "vibezoo install: %s\n", e.what());
        return 1;
    }
}

int run_uninstall_cli(const std::vector<std::string>& args) {
    UninstallOptions opts;
    bool tools_seen = false;
    for (std::size_t i = 2; i < args.size(); ++i) {
        if (args[i] == "--tools") {
            if (i + 1 >= args.size()) {
                std::fprintf(stderr, "vibezoo uninstall: missing value for --tools\n");
                return 2;
            }
            const std::string& value = args[++i];
            ToolTargets probe;
            if (!parse_tool_targets(value, probe)) {
                std::fprintf(stderr,
                             "vibezoo uninstall: invalid --tools value '%s' "
                             "(expected all|zoo-code|antigravity|claude-code|cursor|cline)\n",
                             value.c_str());
                return 2;
            }
            opts.tools = value;
            tools_seen = true;
        } else if (args[i] == "--zoo-settings") {
            if (i + 1 >= args.size()) {
                std::fprintf(stderr, "vibezoo uninstall: missing value for --zoo-settings\n");
                return 2;
            }
            opts.zoo_settings = path_from_utf8(args[++i]);
        } else if (args[i] == "--json") {
            opts.json = true;
        } else {
            std::fprintf(stderr, "vibezoo uninstall: unknown argument '%s'\n", args[i].c_str());
            return 2;
        }
    }
    if (!tools_seen) {
        std::fprintf(stderr,
                     "vibezoo uninstall: --tools is required "
                     "(all|zoo-code|antigravity|claude-code|cursor|cline)\n");
        return 2;
    }
    try {
        return run_uninstall(opts);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "vibezoo uninstall: %s\n", e.what());
        return 1;
    }
}

int run_uninstall(const UninstallOptions& opts) {
    ToolTargets targets;
    if (!parse_tool_targets(opts.tools, targets)) {
        std::fprintf(stderr, "vibezoo uninstall: unknown --tools value '%s'\n",
                     opts.tools.c_str());
        return 2;
    }
    ordered_json mcp = ordered_json::object();
    mcp["path"] = nullptr;
    mcp["status"] = "skipped";
    mcp["removed"] = false;
    mcp["backup"] = nullptr;
    mcp["error"] = nullptr;
    ordered_json modes = ordered_json::object();
    modes["path"] = nullptr;
    modes["status"] = "skipped";
    modes["removed"] = 0;
    modes["backup"] = nullptr;
    modes["error"] = nullptr;
    bool failed = false;
    auto apply = [](const FileOpResult& r, ordered_json& out, const char* count_key) {
        out["path"] = r.path;
        out["status"] = r.status;
        if (count_key == nullptr) out["removed"] = r.changed;
        else out[count_key] = static_cast<std::uint64_t>(r.item_count);
        if (!r.backup.empty()) out["backup"] = r.backup;
        if (!r.message.empty() && (r.status == "error" || r.status == "invalid")) {
            out["error"] = r.message;
        }
    };
    if (targets.zoo_code) {
        const std::filesystem::path settings_file = resolve_settings_file(opts.zoo_settings);
        mcp["path"] = settings_file.empty() ? ordered_json(nullptr)
                                            : ordered_json(path_to_utf8(settings_file));
        if (!settings_file.empty()) {
            const FileOpResult mcp_result = remove_mcp_vibezoo(settings_file, false);
            apply(mcp_result, mcp, nullptr);
            const FileOpResult modes_result =
                remove_vibezoo_modes(settings_file.parent_path() / "custom_modes.yaml");
            apply(modes_result, modes, "removed");
            if (mcp_result.status == "error" || mcp_result.status == "invalid" ||
                modes_result.status == "error") {
                failed = true;
            }
        }
    }

    // Uninstall is symmetric with install: every IDE target install can
    // register is removable here too (FIX-066).
    ordered_json others = ordered_json::array();
    const std::filesystem::path home = platform::home_dir();
    auto remove_ide_target = [&](const char* id, bool enabled,
                                 const std::filesystem::path& file_path) {
        if (!enabled) return;
        ordered_json entry = ordered_json::object();
        entry["id"] = id;
        entry["path"] = path_to_utf8(file_path);
        entry["status"] = "skipped";
        entry["removed"] = false;
        entry["backup"] = nullptr;
        entry["error"] = nullptr;
        const FileOpResult fr = remove_mcp_vibezoo(file_path, false);
        entry["status"] = fr.status;
        entry["removed"] = fr.changed;
        if (!fr.backup.empty()) entry["backup"] = fr.backup;
        if (fr.status == "error" || fr.status == "invalid") {
            entry["error"] = fr.message;
            failed = true;
        }
        others.push_back(std::move(entry));
    };
    remove_ide_target("antigravity", targets.antigravity,
                      home / ".gemini" / "config" / "plugins" / "vibezoo" / "mcp_config.json");
    remove_ide_target("claude-code", targets.claude_code,
                      home / ".claude" / "plugins" / "vibezoo" / ".mcp.json");
    remove_ide_target("cursor", targets.cursor, home / ".cursor" / "mcp.json");
    remove_ide_target("cline", targets.cline, home / ".cline" / "mcp_settings.json");

    const bool changed = mcp.value("removed", false) || modes.value("removed", 0) != 0;
    bool other_changed = false;
    for (const auto& entry : others) {
        if (entry.value("removed", false)) other_changed = true;
    }
    // User PATH cleanup: only when the default bin dir is the canonical
    // %USERPROFILE%\.vibezoo\bin; non-fatal like install.
    std::string path_entry_status = "skipped";
    std::string path_entry_error;
    if (targets.zoo_code && user_path_entry_applies()) {
        const PathEntryOutcome outcome = update_user_path(false);
        path_entry_status = outcome.status;
        path_entry_error = outcome.error;
    }
    const bool path_changed = path_entry_status == "removed";
    const std::string status =
        failed ? "failed"
               : (changed || other_changed || path_changed ? "uninstalled" : "unchanged");
    ordered_json report = ordered_json::object();
    report["version"] = VIBEZOO_VERSION;
    report["status"] = status;
    ordered_json tools_json = ordered_json::array();
    for (const std::string& name : targets.names) tools_json.push_back(name);
    report["tools"] = std::move(tools_json);
    report["mcp_settings"] = std::move(mcp);
    report["custom_modes"] = std::move(modes);
    report["other_targets"] = std::move(others);
    report["path_entry"] = path_entry_status;
    report["path_entry_error"] =
        path_entry_error.empty() ? ordered_json(nullptr) : ordered_json(path_entry_error);
    if (opts.json) {
        const std::string text = report.dump(2) + "\n";
        std::fwrite(text.data(), 1, text.size(), stdout);
    } else {
        std::printf("vibezoo %s uninstall\n", VIBEZOO_VERSION);
        std::printf("  mcp_settings: %s -> %s\n", string_field(report["mcp_settings"], "status").c_str(),
                    string_field(report["mcp_settings"], "path").c_str());
        std::printf("  custom_modes: %s -> %s (%lld removed)\n",
                    string_field(report["custom_modes"], "status").c_str(),
                    string_field(report["custom_modes"], "path").c_str(),
                    integer_field(report["custom_modes"], "removed"));
        for (const auto& t : report["other_targets"]) {
            std::printf("  other_targets: %s %s -> %s\n", string_field(t, "id").c_str(),
                        string_field(t, "status").c_str(), string_field(t, "path").c_str());
        }
        std::string path_suffix;
        if (path_entry_status == "error") {
            const std::string detail = string_field(report, "path_entry_error");
            if (detail != "-") path_suffix = " (" + detail + ")";
        }
        std::printf("  path: %s -> %s%s\n", path_entry_status.c_str(), kUserPathEntry,
                    path_suffix.c_str());
        std::printf("  status: %s\n", status.c_str());
    }
    return failed ? 1 : 0;
}

}  // namespace vibezoo::install
