// VibeZoo native -- `vibezoo doctor` implementation (blueprint §7.5).
// Every check is read-only: stat/read + one 100 ms loopback TCP probe.
#include "cli/doctor.hpp"

#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <set>
#include <system_error>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "install/installer.hpp"
#include "mcp/tool_schemas.hpp"
#include "platform/i18n.hpp"
#include "platform/platform.hpp"
#include "settings.hpp"
#include "storage/error_registry.hpp"
#include "storage/ipc_state.hpp"
#include "version.hpp"

namespace vibezoo::platform {
// Implemented in platform_doctor.cpp (isolated Winsock probe; no header there).
bool probe_loopback_port(const char* host, std::uint16_t port, int timeout_ms);
}  // namespace vibezoo::platform

namespace vibezoo::cli {

namespace {

using install::ordered_json;

ordered_json path_or_null(const std::filesystem::path& p) {
    return p.empty() ? ordered_json(nullptr) : ordered_json(install::path_to_utf8(p));
}

ordered_json make_check(const char* id, const std::string& status, const std::string& message,
                        ordered_json detail, const std::string& remediation = {}) {
    ordered_json check = ordered_json::object();
    check["id"] = id;
    check["status"] = status;
    check["message"] = message;
    check["detail"] = std::move(detail);
    check["remediation"] = remediation.empty() ? ordered_json(nullptr) : ordered_json(remediation);
    return check;
}

int status_rank(const std::string& status) {
    if (status == "fail") return 3;
    if (status == "warn") return 2;
    if (status == "info") return 1;
    return 0;  // pass
}

bool dir_writable(const std::filesystem::path& p) {
    std::error_code ec;
    if (p.empty() || !std::filesystem::is_directory(p, ec)) return false;
#ifdef _WIN32
    // _waccess(W_OK) reports 0 for read-only directories on NTFS, so probe
    // with a real CREATE_NEW + DELETE_ON_CLOSE temp file instead.
    const auto probe = platform::path_for_io(
        p / (std::string(".vibezoo-write-probe-") + std::to_string(::GetCurrentProcessId())));
    const HANDLE h = ::CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                   FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    ::CloseHandle(h);
    return true;
#else
    return ::access(p.c_str(), W_OK) == 0;
#endif
}

bool is_valid_mode_slug(const std::string& slug) {
    if (slug.empty()) return false;
    for (char c : slug) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-';
        if (!ok) return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// workspace .zoo/config.json validation against schema v2
// ---------------------------------------------------------------------------
void validate_workspace_config(const ordered_json& root, std::vector<std::string>& errors,
                               bool& legacy_mcp_port) {
    const auto version_it = root.find("version");
    if (version_it == root.end()) {
        errors.push_back("missing required key: version");
    } else if (!version_it->is_number_integer() || version_it->get<long long>() != 2) {
        errors.push_back("version must be 2 (schema v2)");
    }

    const auto project_it = root.find("project");
    if (project_it != root.end()) {
        if (!project_it->is_object()) {
            errors.push_back("project must be an object");
        } else {
            for (auto it = project_it->begin(); it != project_it->end(); ++it) {
                const std::string key = it.key();
                if (key != "name" && key != "root") {
                    errors.push_back("project has unknown key: " + key);
                } else if (!it->is_string()) {
                    errors.push_back("project." + key + " must be a string");
                }
            }
        }
    }

    const auto vibezoo_it = root.find("vibezoo");
    if (vibezoo_it == root.end()) {
        errors.push_back("missing required key: vibezoo");
    } else if (!vibezoo_it->is_object()) {
        errors.push_back("vibezoo must be an object");
    } else {
        const ordered_json& vz = *vibezoo_it;
        for (auto it = vz.begin(); it != vz.end(); ++it) {
            const std::string key = it.key();
            if (key == "transport" || key == "tools" || key == "lang") continue;
            if (key == "mcp_port") {
                legacy_mcp_port = true;
                continue;
            }
            errors.push_back("vibezoo has unknown key: " + key);
        }
        const auto transport_it = vz.find("transport");
        if (transport_it == vz.end()) {
            errors.push_back("missing required key: vibezoo.transport");
        } else if (!transport_it->is_string() ||
                   transport_it->get<std::string>() != "stdio") {
            errors.push_back("vibezoo.transport must be \"stdio\"");
        }
        const auto tools_it = vz.find("tools");
        if (tools_it == vz.end()) {
            errors.push_back("missing required key: vibezoo.tools");
        } else if (!tools_it->is_array()) {
            errors.push_back("vibezoo.tools must be an array");
        } else {
            const std::vector<std::string> canonical = install::canonical_tool_names();
            std::set<std::string> seen;
            for (const auto& item : *tools_it) {
                if (!item.is_string()) {
                    errors.push_back("vibezoo.tools entries must be strings");
                    continue;
                }
                const std::string name = item.get<std::string>();
                if (std::find(canonical.begin(), canonical.end(), name) == canonical.end()) {
                    errors.push_back("vibezoo.tools contains unknown tool: " + name);
                } else if (!seen.insert(name).second) {
                    errors.push_back("vibezoo.tools contains duplicate tool: " + name);
                }
            }
            for (const std::string& name : canonical) {
                if (seen.count(name) == 0) {
                    errors.push_back("vibezoo.tools is missing tool: " + name);
                }
            }
        }
        const auto lang_it = vz.find("lang");
        if (lang_it != vz.end() && !lang_it->is_string()) {
            errors.push_back("vibezoo.lang must be a string");
        }
    }

    for (auto it = root.begin(); it != root.end(); ++it) {
        const std::string key = it.key();
        if (key == "version" || key == "project" || key == "vibezoo") continue;
        if (key == "$schema") continue;  // tolerated pointer to the schema file
        if (key == "mcp_port") {
            legacy_mcp_port = true;
            continue;
        }
        errors.push_back("unknown root key: " + key);
    }
}

ordered_json check_binary_integrity(const std::filesystem::path& installed, bool installed_exists,
                                    const std::string& installed_sha) {
    ordered_json detail = ordered_json::object();
    const std::filesystem::path running = install::running_executable_path();
    const std::string running_sha = install::sha256_file_hex(running);
    const bool sha_match = installed_exists && !running_sha.empty() && running_sha == installed_sha;
    const bool cmd_safe = !installed.empty() && platform::is_cmd_safe_path(installed);

    std::size_t displaced = 0;
    std::error_code ec;
    const std::filesystem::path bin_dir = installed.parent_path();
    if (!bin_dir.empty() && std::filesystem::is_directory(bin_dir, ec)) {
        for (std::filesystem::directory_iterator it(bin_dir, ec), end; !ec && it != end;
             it.increment(ec)) {
            const std::wstring name = it->path().filename().wstring();
            if (name.rfind(L"vibezoo.exe.old.", 0) == 0) ++displaced;
        }
    }

    detail["running_exe"] = path_or_null(running);
    detail["installed_exe"] = path_or_null(installed);
    detail["sha256_match"] = sha_match;
    detail["cmd_safe_path"] = cmd_safe;
    detail["displaced_old_count"] = static_cast<std::uint64_t>(displaced);

    std::string status = "pass";
    std::string message = "Installed binary matches running executable and path is cmd.exe-safe";
    std::string remediation;
    if (!installed_exists) {
        status = "fail";
        message = "Installed binary not found";
        remediation = "Run `vibezoo install --tools zoo-code`";
    } else if (!sha_match) {
        status = "warn";
        message = "Installed binary differs from the running executable";
        remediation = "Run `vibezoo install --force --tools zoo-code`";
    } else if (!cmd_safe) {
        status = "warn";
        message = "Installed binary path contains cmd.exe-unsafe characters";
        remediation = "Move VIBEZOO_HOME to a path without spaces, or install with 8.3 short names";
    } else if (displaced > 0) {
        message = "Installed binary matches running executable (" + std::to_string(displaced) +
                  " displaced old binary pending next install sweep)";
    }
    return make_check("binary_integrity", status, message, std::move(detail), remediation);
}

ordered_json check_zoo_code_mcp_config(const install::JsonFileDoc& doc,
                                       const std::filesystem::path& settings_file,
                                       const std::filesystem::path& installed) {
    ordered_json detail = ordered_json::object();
    detail["path"] = path_or_null(settings_file);
    detail["exists"] = doc.exists;
    detail["has_utf8_bom"] = doc.has_bom;

    bool entry_present = false;
    std::string transport = "unknown";
    bool command_matches = false;
    bool args_ok = false;
    ordered_json args = nullptr;
    ordered_json legacy_present = ordered_json::array();
    std::uint64_t always_allow_count = 0;
    ordered_json missing_tools = ordered_json::array();
    bool graph_auto_approved = false;
    ordered_json extra_auto_approved = ordered_json::array();
    bool disabled = false;

    if (doc.exists && doc.parse_ok && doc.is_object) {
        const auto servers_it = doc.doc.find("mcpServers");
        if (servers_it != doc.doc.end() && servers_it->is_object()) {
            const auto entry_it = servers_it->find("vibezoo");
            if (entry_it != servers_it->end() && entry_it->is_object()) {
                entry_present = true;
                const ordered_json& entry = *entry_it;

                if (entry.contains("command") && entry["command"].is_string()) {
                    transport = "stdio";
                    const std::filesystem::path command_path =
                        install::path_from_utf8(entry["command"].get<std::string>());
                    command_matches = install::same_path(command_path, installed);
                }
                if (entry.contains("url") && entry["url"].is_string()) transport = "sse";
                if (entry.contains("transport") && entry["transport"].is_string()) {
                    transport = entry["transport"].get<std::string>();
                }
                if (entry.contains("type") && entry["type"].is_string() &&
                    entry["type"].get<std::string>() != "stdio") {
                    transport = entry["type"].get<std::string>();
                }
                if (entry.contains("args") && entry["args"].is_array()) {
                    args = entry["args"];
                    if (entry["args"].size() == 1 && entry["args"][0].is_string() &&
                        entry["args"][0].get<std::string>() == "serve-stdio") {
                        args_ok = true;
                    }
                }
                for (const std::string& key : install::legacy_mcp_keys()) {
                    if (entry.contains(key)) legacy_present.push_back(key);
                }
                std::set<std::string> allowed;
                if (entry.contains("alwaysAllow") && entry["alwaysAllow"].is_array()) {
                    always_allow_count = entry["alwaysAllow"].size();
                    for (const auto& item : entry["alwaysAllow"]) {
                        if (item.is_string()) allowed.insert(item.get<std::string>());
                    }
                }
                const std::vector<std::string> canonical = install::canonical_tool_names();
                for (const std::string& name : canonical) {
                    if (allowed.count(name) == 0) missing_tools.push_back(name);
                }
                // FIX-001: least-privilege default is vz_code_graph only.
                graph_auto_approved = allowed.count("vz_code_graph") != 0;
                for (const std::string& name : allowed) {
                    if (name == "vz_code_graph") continue;
                    extra_auto_approved.push_back(name);
                }
                if (entry.contains("disabled") && entry["disabled"].is_boolean()) {
                    disabled = entry["disabled"].get<bool>();
                }
            }
        }
    }
    detail["transport"] = transport;
    detail["command_matches_installed"] = command_matches;
    detail["args"] = std::move(args);
    detail["legacy_keys_present"] = std::move(legacy_present);
    detail["always_allow_count"] = always_allow_count;
    detail["missing_tools"] = std::move(missing_tools);
    detail["vz_code_graph_auto_approved"] = graph_auto_approved;
    detail["extra_auto_approved_tools"] = extra_auto_approved;
    detail["disabled"] = disabled;

    std::string status = "pass";
    std::string message =
        "Global Zoo Code mcp_settings.json is valid stdio config (least-privilege alwaysAllow)";
    std::string remediation;
    if (!doc.exists) {
        status = "warn";
        message = "Global Zoo Code mcp_settings.json not found";
        remediation = "Run `vibezoo install --tools zoo-code`";
    } else if (!doc.parse_ok || !doc.is_object) {
        status = "fail";
        message = "mcp_settings.json is not a valid JSON object";
        remediation = "Fix or remove the file, then run `vibezoo install --tools zoo-code`";
    } else if (!entry_present) {
        status = "warn";
        message = "vibezoo MCP server is not registered in mcp_settings.json";
        remediation = "Run `vibezoo install --tools zoo-code`";
    } else if (!detail["legacy_keys_present"].empty()) {
        status = "fail";
        std::string keys;
        for (const auto& k : detail["legacy_keys_present"]) {
            if (!keys.empty()) keys += ", ";
            keys += k.get<std::string>();
        }
        message = "Legacy vibezoo keys present: " + keys;
        remediation = "Run `vibezoo install --tools zoo-code` to purge legacy keys";
    } else if (transport != "stdio") {
        status = "fail";
        message = "vibezoo entry is not a stdio transport (found '" + transport + "')";
        remediation = "Run `vibezoo install --tools zoo-code`";
    } else if (!command_matches) {
        status = "fail";
        message = "vibezoo command does not match the installed binary";
        remediation = "Run `vibezoo install --force --tools zoo-code`";
    } else if (!args_ok) {
        status = "fail";
        message = "vibezoo args must be [\"serve-stdio\"]";
        remediation = "Run `vibezoo install --tools zoo-code`";
    } else if (!graph_auto_approved) {
        status = "warn";
        message = "alwaysAllow does not include vz_code_graph (the read-only code graph tool)";
        remediation = "Add vz_code_graph to alwaysAllow, or run `vibezoo install --tools zoo-code`";
    } else if (!detail["extra_auto_approved_tools"].empty()) {
        status = "warn";
        std::string names;
        for (const auto& n : detail["extra_auto_approved_tools"]) {
            if (!names.empty()) names += ", ";
            names += n.get<std::string>();
        }
        message = std::to_string(detail["extra_auto_approved_tools"].size()) +
                  " tool(s) are auto-approved in alwaysAllow beyond vz_code_graph: " + names;
        remediation = "Remove tools you do not want auto-approved from alwaysAllow";
    } else if (disabled) {
        status = "warn";
        message = "vibezoo MCP server is disabled in Zoo Code";
        remediation = "Enable vibezoo in Zoo Code MCP settings";
    }
    return make_check("zoo_code_mcp_config", status, message, std::move(detail), remediation);
}

ordered_json check_project_mcp_hygiene(const std::filesystem::path& workspace_root) {
    ordered_json detail = ordered_json::object();
    const std::filesystem::path project_mcp = workspace_root / L".roo" / L"mcp.json";
    const install::JsonFileDoc doc = install::read_json_document(project_mcp, 4u * 1024u * 1024u);
    bool has_servers_key = false;
    bool has_shadowing = false;
    if (doc.exists && doc.parse_ok && doc.is_object) {
        const auto servers_it = doc.doc.find("mcpServers");
        has_servers_key = servers_it != doc.doc.end();
        if (servers_it != doc.doc.end() && servers_it->is_object()) {
            has_shadowing = servers_it->find("vibezoo") != servers_it->end();
        }
    }
    detail["workspace_root"] = path_or_null(workspace_root);
    detail["project_mcp_path"] = path_or_null(project_mcp);
    detail["exists"] = doc.exists;
    detail["has_shadowing_vibezoo"] = has_shadowing;
    detail["has_mcp_servers_key"] = has_servers_key;

    std::string status = "pass";
    std::string message = "No shadowing vibezoo entry in workspace .roo/mcp.json";
    std::string remediation;
    if (!doc.exists) {
        message = "No workspace .roo/mcp.json (nothing to shadow the global config)";
    } else if (!doc.parse_ok || !doc.is_object) {
        status = "warn";
        message = "Workspace .roo/mcp.json is not a valid JSON object";
    } else if (has_shadowing) {
        status = "fail";
        message = "Workspace .roo/mcp.json shadows the global config with a vibezoo entry";
        remediation = "Run `vibezoo install --tools zoo-code --clean-project <workspace>`";
    }
    return make_check("project_mcp_hygiene", status, message, std::move(detail), remediation);
}

ordered_json check_custom_modes(const std::filesystem::path& modes_file) {
    ordered_json detail = ordered_json::object();
    detail["path"] = path_or_null(modes_file);
    ordered_json installed_slugs = ordered_json::array();
    ordered_json missing_slugs = ordered_json::array();
    ordered_json invalid_slugs = ordered_json::array();
    std::uint64_t dead_refs = 0;

    std::error_code ec;
    const bool exists = !modes_file.empty() && std::filesystem::exists(modes_file, ec);
    bool readable = false;
    if (exists) {
        if (const auto text = platform::read_file_text(modes_file, 8u * 1024u * 1024u); text) {
            readable = true;
            const install::CustomModesInfo info = install::inspect_custom_modes(*text);
            std::set<std::string> seen;
            for (const std::string& slug : info.slugs) {
                if (!is_valid_mode_slug(slug)) {
                    invalid_slugs.push_back(slug);
                } else if (!seen.insert(slug).second) {
                    invalid_slugs.push_back(slug);  // duplicate slug
                }
            }
            for (const std::string& slug : install::vibezoo_mode_slugs()) {
                if (seen.count(slug) != 0) {
                    installed_slugs.push_back(slug);
                } else {
                    missing_slugs.push_back(slug);
                }
            }
            dead_refs = static_cast<std::uint64_t>(install::count_retired_tool_refs(*text));
        }
    }
    detail["installed_slugs"] = std::move(installed_slugs);
    detail["missing_slugs"] = std::move(missing_slugs);
    detail["invalid_slugs"] = std::move(invalid_slugs);
    detail["dead_legacy_tool_refs"] = dead_refs;

    std::string status = "pass";
    std::string message = "All 6 VibeZoo custom modes installed with 0 dead tool references";
    std::string remediation;
    if (!exists) {
        status = "warn";
        message = "Global custom_modes.yaml not found";
        remediation = "Run `vibezoo install --tools zoo-code`";
    } else if (!readable) {
        status = "warn";
        message = "custom_modes.yaml is unreadable or too large";
    } else if (!detail["invalid_slugs"].empty()) {
        status = "fail";
        message = "Invalid or duplicate slug(s) in custom_modes.yaml: Zoo Code drops ALL custom "
                  "modes when any slug is invalid";
        remediation = "Fix the slug(s) (use only a-z, A-Z, 0-9, -) or restore from a backup";
    } else if (!detail["missing_slugs"].empty()) {
        status = "warn";
        message = std::to_string(detail["missing_slugs"].size()) +
                  " of 6 VibeZoo custom modes are missing";
        remediation = "Run `vibezoo install --tools zoo-code`";
    } else if (dead_refs > 0) {
        status = "warn";
        message = "All 6 VibeZoo custom modes installed; " + std::to_string(dead_refs) +
                  " dead legacy tool reference(s) remain";
        remediation = "Run `vibezoo install --tools zoo-code` to refresh the VibeZoo modes";
    }
    return make_check("custom_modes", status, message, std::move(detail), remediation);
}

ordered_json check_legacy_remnants() {
    ordered_json detail = ordered_json::object();
    const bool port_listening = platform::probe_loopback_port("127.0.0.1", 9027, 100);

    const std::filesystem::path home = platform::home_dir();
    const std::filesystem::path vz_home = platform::vibezoo_home();
    std::error_code ec;
    const std::filesystem::path legacy_dirs[3] = {
        vz_home / L"bridge",
        vz_home / L"mcp-servers",
        home / L"mcp-servers" / L"vibezoo",
    };
    bool legacy_dir = false;
    for (const auto& dir : legacy_dirs) {
        if (std::filesystem::is_directory(dir, ec)) legacy_dir = true;
    }

    const char* legacy_names[] = {"vibezoo_bridge.py", "vibezoo_mcp_bridge.py",
                                  "crow_memory_server.py", "start_vibezoo_bridge.sh",
                                  "start_vibezoo_bridge.bat"};
    ordered_json legacy_files = ordered_json::array();
    for (const char* name : legacy_names) {
        const std::filesystem::path in_home = vz_home / install::path_from_utf8(name);
        if (std::filesystem::exists(in_home, ec)) legacy_files.push_back(install::path_to_utf8(in_home));
        const std::filesystem::path in_legacy = home / L"mcp-servers" / L"vibezoo" /
                                               install::path_from_utf8(name);
        if (std::filesystem::exists(in_legacy, ec)) {
            legacy_files.push_back(install::path_to_utf8(in_legacy));
        }
    }

    ordered_json startup_scripts = ordered_json::array();
#ifdef _WIN32
    if (const auto appdata = platform::getenv_utf8("APPDATA"); appdata && !appdata->empty()) {
        const std::filesystem::path startup_dir = install::path_from_utf8(*appdata) /
                                                  L"Microsoft" / L"Windows" / L"Start Menu" /
                                                  L"Programs" / L"Startup";
        for (std::filesystem::directory_iterator it(startup_dir, ec), end; !ec && it != end;
             it.increment(ec)) {
            const std::wstring name = it->path().filename().wstring();
            const std::wstring lower = [&name] {
                std::wstring folded = name;
                for (wchar_t& c : folded) c = static_cast<wchar_t>(::towlower(c));
                return folded;
            }();
            if (lower.find(L"vibezoo") != std::wstring::npos) {
                startup_scripts.push_back(install::path_to_utf8(it->path()));
            }
        }
    }
#else
    {
        const std::filesystem::path autostart = home / L".config" / L"autostart";
        for (std::filesystem::directory_iterator it(autostart, ec), end; !ec && it != end;
             it.increment(ec)) {
            const std::string name = platform::path_to_utf8(it->path().filename());
            if (name.find("vibezoo") != std::string::npos) {
                startup_scripts.push_back(install::path_to_utf8(it->path()));
            }
        }
    }
#endif

    detail["port_9027_listening"] = port_listening;
    detail["legacy_bridge_dir_exists"] = legacy_dir;
    detail["legacy_files_found"] = std::move(legacy_files);
    detail["startup_scripts_found"] = std::move(startup_scripts);

    const bool clean = !port_listening && !legacy_dir && detail["legacy_files_found"].empty() &&
                       detail["startup_scripts_found"].empty();
    std::string status = "pass";
    std::string message = "No legacy port-9027 listeners, Python bridge scripts, or watchdogs detected";
    std::string remediation;
    if (!clean) {
        status = "warn";
        std::string what;
        if (port_listening) what += "port 9027 listener; ";
        if (legacy_dir) what += "legacy bridge directory; ";
        if (!detail["legacy_files_found"].empty()) what += "legacy bridge scripts; ";
        if (!detail["startup_scripts_found"].empty()) what += "startup scripts; ";
        message = "Legacy remnants detected: " + what.substr(0, what.size() - 2);
        remediation = "Retire the legacy Python bridge and its startup scripts";
    }
    return make_check("legacy_remnants", status, message, std::move(detail), remediation);
}

ordered_json check_crow_companion(const install::JsonFileDoc& mcp_doc) {
    ordered_json detail = ordered_json::object();
    const std::filesystem::path crow_home = platform::home_dir() / L".crow-memory";
#ifdef _WIN32
    const std::filesystem::path crow_bin = crow_home / L"bin" / L"crow.exe";
#else
    const std::filesystem::path crow_bin = crow_home / L"bin" / L"crow";
#endif
    std::error_code ec;
    const bool detected = std::filesystem::exists(crow_bin, ec);
    const bool db_exists = std::filesystem::exists(crow_home / L"crow.db", ec);
    bool registered = false;
    if (mcp_doc.exists && mcp_doc.parse_ok && mcp_doc.is_object) {
        const auto servers_it = mcp_doc.doc.find("mcpServers");
        if (servers_it != mcp_doc.doc.end() && servers_it->is_object()) {
            registered = servers_it->find("crow-memory") != servers_it->end();
        }
    }
    detail["detected"] = detected;
    detail["crow_bin"] = detected ? ordered_json(install::path_to_utf8(crow_bin))
                                  : ordered_json(nullptr);
    detail["crow_db_exists"] = db_exists;
    detail["registered_in_zoo_code"] = registered;

    // Informational only: Crow Memory is an optional, independently managed companion.
    const std::string status = detected ? "pass" : "info";
    const std::string message =
        detected ? "Optional standalone Crow Memory binary detected (managed independently by Zoo "
                   "Code)"
                 : "Optional standalone Crow Memory binary not detected (optional companion)";
    return make_check("crow_memory_companion", status, message, std::move(detail));
}

ordered_json check_workspace_config(const std::filesystem::path& workspace_root) {
    ordered_json detail = ordered_json::object();
    const std::filesystem::path cfg_path = workspace_root / L".zoo" / L"config.json";
    const install::JsonFileDoc doc = install::read_json_document(cfg_path, 4u * 1024u * 1024u);
    std::vector<std::string> errors;
    bool legacy_mcp_port = false;
    bool schema_valid = false;
    if (doc.exists) {
        if (!doc.parse_ok || !doc.is_object) {
            errors.push_back("config.json is not a valid JSON object");
        } else {
            validate_workspace_config(doc.doc, errors, legacy_mcp_port);
            schema_valid = errors.empty();
        }
    }

    const std::filesystem::path user_cfg_path = platform::vibezoo_home() / L"config.json";
    std::error_code user_ec;
    const bool user_exists = std::filesystem::exists(user_cfg_path, user_ec);
    const auto user_validation = settings::validate_file(user_cfg_path);
    ordered_json user_errors = ordered_json::array();
    for (const auto& error : user_validation.errors) user_errors.push_back(error);
    const bool user_parse_ok = std::none_of(
        user_validation.errors.begin(), user_validation.errors.end(), [](const std::string& error) {
            return error.find("not valid JSON") != std::string::npos ||
                   error.find("unreadable") != std::string::npos;
        });
    ordered_json user_detail = ordered_json::object();
    user_detail["path"] = path_or_null(user_cfg_path);
    user_detail["exists"] = user_exists;
    user_detail["parse_ok"] = user_parse_ok;
    user_detail["valid"] = user_validation.valid;
    user_detail["validation_errors"] = user_errors;
    detail["user_config"] = std::move(user_detail);

    ordered_json reported = ordered_json::array();
    for (const std::string& e : errors) reported.push_back(e);
    for (const std::string& e : user_validation.errors) {
        reported.push_back("config.json: " + e);
    }
    if (legacy_mcp_port) {
        reported.push_back(
            "legacy key 'mcp_port' is deprecated; v0.17.0 is stdio-only (no TCP daemon)");
    }
    detail["path"] = path_or_null(cfg_path);
    detail["exists"] = doc.exists;
    detail["schema_valid"] = schema_valid;
    detail["validation_errors"] = std::move(reported);

    std::string status = "pass";
    std::string message = ".zoo/config.json valid (schema v2)";
    std::string remediation;
    if (!doc.exists) {
        status = "info";
        message = "No .zoo/config.json in workspace (optional)";
    } else if (!errors.empty()) {
        status = "warn";
        message = ".zoo/config.json does not match schema v2 (" + std::to_string(errors.size()) +
                  " issue(s))";
        remediation = "Migrate .zoo/config.json to schema v2 (version 2, vibezoo.transport stdio)";
    } else if (legacy_mcp_port) {
        status = "warn";
        message = ".zoo/config.json uses legacy mcp_port (deprecated; stdio-only transport)";
        remediation = "Remove mcp_port from .zoo/config.json";
    }
    if (!user_validation.valid) {
        status = "warn";
        message = "User config.json has " + std::to_string(user_validation.errors.size()) +
                  " issue(s)";
        remediation = "Run `vibezoo config validate` and fix the reported settings";
    }
    return make_check("workspace_config", status, message, std::move(detail), remediation);
}

ordered_json check_ipc_and_storage(const std::filesystem::path& workspace_root) {
    ordered_json detail = ordered_json::object();
    const std::filesystem::path home = platform::home_dir();
    const std::string workspace = install::path_to_utf8(workspace_root);
    // FIX-067: inspect the ACTIVE workspace's IPC files (per-workspace key) and
    // the canonical VIBEZOO_HOME-aware error registry path.
    const std::filesystem::path registry_path = storage::ErrorRegistry::instance().registry_path();
    const std::filesystem::path ipc_files[7] = {
        storage::ipc::whiteboard_path(workspace),      storage::ipc::whiteboard_action_path(workspace),
        storage::ipc::ui_action_path(workspace),       storage::ipc::dropzone_action_path(workspace),
        storage::ipc::dz_session_path(workspace),      storage::ipc::latest_upload_path(workspace),
        registry_path,
    };
    ordered_json invalid_files = ordered_json::array();
    for (const auto& file : ipc_files) {
        const install::JsonFileDoc doc = install::read_json_document(file, 4u * 1024u * 1024u);
        if (doc.exists && !doc.parse_ok) {
            invalid_files.push_back(install::path_to_utf8(file));
        }
    }
    std::uint64_t registry_count = 0;
    {
        const install::JsonFileDoc reg = install::read_json_document(registry_path, 8u * 1024u * 1024u);
        if (reg.exists && reg.parse_ok && reg.doc.is_array()) registry_count = reg.doc.size();
    }
    const bool writable = dir_writable(platform::vibezoo_home());

    detail["home_dir"] = install::path_to_utf8(home);
    detail["vibezoo_home"] = install::path_to_utf8(platform::vibezoo_home());
    detail["workspace"] = workspace;
    detail["workspace_key"] = storage::ipc::workspace_key(workspace);
    detail["registry_path"] = install::path_to_utf8(registry_path);
    detail["invalid_json_files"] = std::move(invalid_files);
    // Field name kept for §7.5 schema compatibility: writability of VIBEZOO_HOME.
    detail["yocto_dir_writable"] = writable;
    detail["error_registry_count"] = registry_count;

    std::string status = "pass";
    std::string message = "All 7 IPC JSON files and storage directories valid";
    std::string remediation;
    if (!detail["invalid_json_files"].empty()) {
        status = "warn";
        message = std::to_string(detail["invalid_json_files"].size()) +
                  " IPC JSON file(s) are not valid JSON";
        remediation = "Delete the corrupt IPC file(s); they are recreated on next use";
    } else if (!writable) {
        status = "warn";
        message = "VIBEZOO_HOME directory is missing or not writable";
        remediation = "Run `vibezoo install --tools zoo-code`";
    }
    return make_check("ipc_and_storage", status, message, std::move(detail), remediation);
}

bool find_program_on_path(const char* program_name) {
    const auto path_env = platform::getenv_utf8("PATH");
    if (!path_env) return false;
#ifdef _WIN32
    constexpr char kPathSep = ';';
    const std::string exe_name = std::string(program_name) + ".exe";
#else
    constexpr char kPathSep = ':';
    const std::string exe_name = program_name;
#endif
    std::size_t start = 0;
    while (start <= path_env->size()) {
        const std::size_t sep = path_env->find(kPathSep, start);
        std::string dir = path_env->substr(start, sep == std::string::npos ? std::string::npos
                                                                           : sep - start);
        while (!dir.empty() && (dir.front() == ' ' || dir.front() == '"')) dir.erase(dir.begin());
        while (!dir.empty() && (dir.back() == ' ' || dir.back() == '"')) dir.pop_back();
        if (!dir.empty()) {
            std::error_code ec;
            const std::filesystem::path candidate =
                install::path_from_utf8(dir) / install::path_from_utf8(exe_name);
            if (std::filesystem::is_regular_file(candidate, ec)) return true;
        }
        if (sep == std::string::npos) break;
        start = sep + 1;
    }
    return false;
}

// FIX-067: optional tools are informational only (never degraded).
ordered_json check_optional_tools() {
    ordered_json detail = ordered_json::object();
    const bool git = find_program_on_path("git");
    const bool tesseract = find_program_on_path("tesseract");
    const bool pdftotext = find_program_on_path("pdftotext");
    bool exa_set = false;
    if (const auto env = platform::getenv_utf8("EXA_API_KEY"); env && !env->empty()) exa_set = true;
    if (!exa_set) {
        if (const auto cred = platform::read_credential_exa_key(); cred && !cred->empty()) {
            exa_set = true;
        }
    }
    // Booleans only: the API key value is NEVER read into the report.
    detail["git"] = git;
    detail["tesseract"] = tesseract;
    detail["pdftotext"] = pdftotext;
    detail["exa_api_key_set"] = exa_set;
    const bool all = git && tesseract && pdftotext && exa_set;
    std::string message = "Optional tools: git=" +
                          std::string(git ? "available" : "not found") + ", tesseract=" +
                          std::string(tesseract ? "available" : "not found") + ", pdftotext=" +
                          std::string(pdftotext ? "available" : "not found") + ", EXA_API_KEY=" +
                          std::string(exa_set ? "set" : "not set");
    return make_check("optional_tools", all ? "pass" : "info", message, std::move(detail));
}

void print_doctor_human(const ordered_json& report) {
    const bool ko = i18n::is_korean();
    const std::string overall = report.at("overall").get<std::string>();
    const char* localized_overall = overall.c_str();
    if (ko) {
        if (overall == "healthy") localized_overall = "정상";
        else if (overall == "degraded") localized_overall = "저하";
        else if (overall == "critical") localized_overall = "치명적";
        std::printf("vibezoo doctor %s  전체 상태: %s (검사 %llu개)\n",
                    report.at("version").get<std::string>().c_str(), localized_overall,
                    static_cast<unsigned long long>(report.at("checks").size()));
    } else {
        std::printf("vibezoo doctor %s  overall: %s\n",
                    report.at("version").get<std::string>().c_str(), localized_overall);
    }
    for (const auto& check : report.at("checks")) {
        std::printf("  [%s] %s: %s\n", check.at("status").get<std::string>().c_str(),
                    check.at("id").get<std::string>().c_str(),
                    check.at("message").get<std::string>().c_str());
        const auto rem_it = check.find("remediation");
        if (rem_it != check.end() && rem_it->is_string()) {
            std::printf(ko ? "         해결 방법: %s\n" : "         remediation: %s\n",
                        rem_it->get<std::string>().c_str());
        }
    }
}

}  // namespace

ordered_json build_doctor_report(const DoctorOptions& opts) {
    std::error_code ec;
    const std::filesystem::path workspace_root =
        opts.workspace.empty()
            ? platform::canonical_or_lexical(std::filesystem::current_path(ec))
            : platform::canonical_or_lexical(opts.workspace);

    const std::filesystem::path installed = install::resolve_install_target({}, false);
    const bool installed_exists = !installed.empty() && std::filesystem::exists(installed, ec);
    const std::string running_sha = install::sha256_file_hex(install::running_executable_path());
    const std::string installed_sha =
        installed_exists ? install::sha256_file_hex(installed) : std::string();

    const std::filesystem::path settings_dir = install::resolve_settings_dir(opts.zoo_settings);
    const std::filesystem::path settings_file = install::resolve_settings_file(opts.zoo_settings);
    const install::JsonFileDoc mcp_doc =
        settings_file.empty() ? install::JsonFileDoc{}
                              : install::read_json_document(settings_file, 16u * 1024u * 1024u);
    const std::filesystem::path modes_file =
        settings_dir.empty() ? std::filesystem::path{} : settings_dir / L"custom_modes.yaml";

    ordered_json checks = ordered_json::array();
    checks.push_back(check_binary_integrity(installed, installed_exists, installed_sha));
    checks.push_back(check_zoo_code_mcp_config(mcp_doc, settings_file, installed));
    checks.push_back(check_project_mcp_hygiene(workspace_root));
    checks.push_back(check_custom_modes(modes_file));
    checks.push_back(check_legacy_remnants());
    checks.push_back(check_crow_companion(mcp_doc));
    checks.push_back(check_workspace_config(workspace_root));
    checks.push_back(check_ipc_and_storage(workspace_root));
    checks.push_back(check_optional_tools());

    int worst = 0;
    for (const auto& check : checks) {
        worst = std::max(worst, status_rank(check.at("status").get<std::string>()));
    }
    const char* overall = "healthy";
    if (worst >= 3) {
        overall = "critical";
    } else if (worst == 2) {
        overall = "degraded";
    }

    ordered_json report = ordered_json::object();
    report["version"] = VIBEZOO_VERSION;
    report["overall"] = overall;
    report["timestamp_ms"] = platform::now_epoch_ms();
    report["binary_path"] = installed_exists ? path_or_null(installed)
                                             : path_or_null(install::running_executable_path());
    report["binary_sha256"] = installed_exists
                                  ? ordered_json(installed_sha)
                                  : (running_sha.empty() ? ordered_json(nullptr)
                                                         : ordered_json(running_sha));
    report["tool_count"] = static_cast<std::uint64_t>(mcp::kToolCount);
    report["checks"] = std::move(checks);
    return report;
}

int run_doctor(const DoctorOptions& opts) {
    const ordered_json report = build_doctor_report(opts);
    if (opts.json) {
        const std::string text =
            report.dump(2, ' ', false, ordered_json::error_handler_t::replace) + "\n";
        std::fwrite(text.data(), 1, text.size(), stdout);
    } else {
        print_doctor_human(report);
    }
    return report.at("overall").get<std::string>() == "critical" ? 1 : 0;
}

int run_doctor_cli(const std::vector<std::string>& args) {
    DoctorOptions opts;
    for (std::size_t i = 2; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "--json") {
            opts.json = true;
        } else if (arg == "--workspace") {
            if (i + 1 >= args.size()) {
                std::fprintf(stderr, "vibezoo doctor: missing value for --workspace\n");
                return 2;
            }
            opts.workspace = install::path_from_utf8(args[++i]);
        } else if (arg == "--zoo-settings") {
            if (i + 1 >= args.size()) {
                std::fprintf(stderr, "vibezoo doctor: missing value for --zoo-settings\n");
                return 2;
            }
            opts.zoo_settings = install::path_from_utf8(args[++i]);
        } else {
            std::fprintf(stderr, "vibezoo doctor: unknown argument '%s'\n", arg.c_str());
            return 2;
        }
    }
    try {
        return run_doctor(opts);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "vibezoo doctor: %s\n", e.what());
        return 1;
    }
}

}  // namespace vibezoo::cli
