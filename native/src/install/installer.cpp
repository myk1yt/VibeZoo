// VibeZoo native -- built-in self-installer implementation (blueprint §7.2-§7.4).
#include "install/installer.hpp"

#include "../settings.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <cwctype>
#include <set>
#include <system_error>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <restartmanager.h>
#elif defined(__APPLE__)
#include <climits>
#include <mach-o/dyld.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "install/templates_embedded.hpp"
#include "mcp/tool_schemas.hpp"
#include "platform/crypto_hash.hpp"
#include "platform/platform.hpp"
#include "platform/process.hpp"
#include "version.hpp"

namespace vibezoo::install {

namespace {

constexpr std::size_t kMaxBinaryHashBytes = 512u * 1024u * 1024u;
constexpr std::size_t kMaxSettingsBytes = 16u * 1024u * 1024u;
constexpr std::size_t kMaxModesBytes = 8u * 1024u * 1024u;

#ifndef _WIN32
constexpr const wchar_t* kExeName = L"vibezoo";
#else
constexpr const wchar_t* kExeName = L"vibezoo.exe";
#endif

// Canonical user-PATH entry for the default install location. Stored once;
// the expanded directory and the registry entry are derived from it.
constexpr const char* kUserPathEntry = "%USERPROFILE%\\.vibezoo\\bin";

// Expands %NAME% references from the process environment; unknown names stay
// literal. Windows environment lookups are case-insensitive.
std::string expand_env_refs(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    std::size_t i = 0;
    while (i < input.size()) {
        if (input[i] == '%') {
            const std::size_t close = input.find('%', i + 1);
            if (close != std::string_view::npos && close > i + 1) {
                const std::string name(input.substr(i + 1, close - i - 1));
                bool valid_name = true;
                for (const char c : name) {
                    if (!(std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_')) {
                        valid_name = false;
                        break;
                    }
                }
                if (valid_name) {
                    const auto value = platform::getenv_utf8(name.c_str());
                    if (value && !value->empty()) {
                        out.append(*value);
                        i = close + 1;
                        continue;
                    }
                }
            }
        }
        out.push_back(input[i]);
        ++i;
    }
    return out;
}

// PATH-entry comparison key: trims whitespace and surrounding quotes, folds
// ASCII case, maps '/' to '\', drops trailing separators (keeps "c:\").
std::string normalize_path_entry(std::string_view raw) {
    std::size_t b = 0;
    std::size_t e = raw.size();
    while (b < e && (raw[b] == ' ' || raw[b] == '\t')) ++b;
    while (e > b && (raw[e - 1] == ' ' || raw[e - 1] == '\t')) --e;
    std::string_view s = raw.substr(b, e - b);
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
        s = s.substr(1, s.size() - 2);
    }
    std::string out;
    out.reserve(s.size());
    for (const char c : s) {
        if (c == '/') {
            out.push_back('\\');
        } else if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            out.push_back(c);
        }
    }
    while (out.size() > 1 && out.back() == '\\' &&
           !(out.size() == 3 && out[1] == ':')) {
        out.pop_back();
    }
    return out;
}

bool path_token_matches(std::string_view candidate, std::string_view entry) {
    const std::string raw_entry = normalize_path_entry(entry);
    if (raw_entry.empty()) return false;
    const std::string cand = normalize_path_entry(candidate);
    if (cand.empty()) return false;
    if (cand == raw_entry) return true;
    const std::string expanded_entry = normalize_path_entry(expand_env_refs(entry));
    if (cand == expanded_entry) return true;
    const std::string expanded_cand = normalize_path_entry(expand_env_refs(candidate));
    if (expanded_cand == raw_entry) return true;
    return expanded_cand == expanded_entry;
}

// Splits on ';', dropping empty segments (separator hygiene).
std::vector<std::string> split_path_entries(std::string_view value) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start < value.size()) {
        const std::size_t sep = value.find(';', start);
        const std::size_t end = sep == std::string_view::npos ? value.size() : sep;
        if (end > start) parts.emplace_back(value.substr(start, end - start));
        if (sep == std::string_view::npos) break;
        start = sep + 1;
    }
    return parts;
}

std::string join_path_entries(const std::vector<std::string>& parts) {
    std::string out;
    for (const std::string& part : parts) {
        if (!out.empty()) out.push_back(';');
        out += part;
    }
    return out;
}

std::filesystem::path path_with_suffix(const std::filesystem::path& p, const std::string& suffix) {
#ifdef _WIN32
    return std::filesystem::path(p.wstring() + platform::utf8_to_utf16(suffix));
#else
    return std::filesystem::path(p.string() + suffix);
#endif
}

std::wstring fold_case(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(::towlower(c));
    return s;
}

bool path_is_directory_or_empty_name(const std::filesystem::path& p) {
    std::error_code ec;
    return std::filesystem::is_directory(p, ec) || p.filename().empty();
}

// ---------------------------------------------------------------------------
// JSON writing / backup helpers
// ---------------------------------------------------------------------------

void touch_mtime(const std::filesystem::path& p) {
    std::error_code ec;
    std::filesystem::last_write_time(p, std::filesystem::file_time_type::clock::now(), ec);
}

// Copies <name> to <name>.bak.<YYYYMMDD_HHMMSS>; empty string on failure.
std::string make_backup(const std::filesystem::path& p) {
    const std::string ts = format_compact_timestamp(platform::now_epoch_ms());
    std::filesystem::path candidate = path_with_suffix(p, ".bak." + ts);
    std::error_code ec;
    for (int n = 1; n < 100 && std::filesystem::exists(candidate, ec); ++n) {
        candidate = path_with_suffix(p, ".bak." + ts + "." + std::to_string(n));
    }
    if (!std::filesystem::copy_file(p, candidate, std::filesystem::copy_options::overwrite_existing,
                                    ec)) {
        return {};
    }
    return path_to_utf8(candidate);
}

// ---------------------------------------------------------------------------
// Windows binary install helpers
// ---------------------------------------------------------------------------

bool is_lock_error_code(unsigned long err) {
    return err == ERROR_ACCESS_DENIED || err == ERROR_SHARING_VIOLATION ||
           err == ERROR_LOCK_VIOLATION;
}

std::string win32_error_text(unsigned long code) {
#ifdef _WIN32
    wchar_t* buffer = nullptr;
    const DWORD n = ::FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, static_cast<DWORD>(code), 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::string text;
    if (buffer != nullptr) {
        if (n != 0) text = platform::utf16_to_utf8(std::wstring_view(buffer, n));
        ::LocalFree(buffer);
        while (!text.empty() && (text.back() == '\r' || text.back() == '\n' || text.back() == ' ')) {
            text.pop_back();
        }
    }
    if (text.empty()) text = "win32 error";
    return text + " (" + std::to_string(code) + ")";
#else
    return "errno " + std::to_string(code);
#endif
}

struct LockingProcess {
    std::uint32_t pid = 0;
    std::string name;
};

#ifdef _WIN32
template <typename Fn>
Fn resolve_proc(HMODULE mod, const char* name) {
    return reinterpret_cast<Fn>(reinterpret_cast<void*>(::GetProcAddress(mod, name)));
}

std::string process_image_name(DWORD pid) {
    HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (h == nullptr) return {};
    wchar_t buf[1024];
    DWORD size = static_cast<DWORD>(std::size(buf));
    std::string name;
    if (::QueryFullProcessImageNameW(h, 0, buf, &size) != 0) {
        name = platform::utf16_to_utf8(std::wstring_view(buf, size));
    }
    ::CloseHandle(h);
    return name;
}
#endif

// Reports processes holding `file` open through the Restart Manager API.
// LOAD_LIBRARY_SEARCH_SYSTEM32 only (CWE-427); NEVER kills anything.
std::vector<LockingProcess> query_locking_processes(const std::filesystem::path& file) {
    std::vector<LockingProcess> out;
#ifdef _WIN32
    HMODULE mod = static_cast<HMODULE>(platform::load_system_library("rstrtmgr.dll"));
    if (mod == nullptr) return out;
    using RmStartSessionFn = DWORD(WINAPI*)(DWORD*, DWORD, WCHAR*);
    using RmRegisterResourcesFn =
        DWORD(WINAPI*)(DWORD, UINT, LPCWSTR*, UINT, RM_UNIQUE_PROCESS*, UINT, LPCWSTR*);
    using RmGetListFn = DWORD(WINAPI*)(DWORD, UINT*, UINT*, RM_PROCESS_INFO*, LPDWORD);
    using RmEndSessionFn = DWORD(WINAPI*)(DWORD);

    const auto rm_start = resolve_proc<RmStartSessionFn>(mod, "RmStartSession");
    const auto rm_register = resolve_proc<RmRegisterResourcesFn>(mod, "RmRegisterResources");
    const auto rm_get_list = resolve_proc<RmGetListFn>(mod, "RmGetList");
    const auto rm_end = resolve_proc<RmEndSessionFn>(mod, "RmEndSession");

    if (rm_start != nullptr && rm_register != nullptr && rm_get_list != nullptr &&
        rm_end != nullptr) {
        DWORD session = 0;
        WCHAR session_key[CCH_RM_SESSION_KEY + 1] = {};
        if (rm_start(&session, 0, session_key) == ERROR_SUCCESS) {
            const std::filesystem::path io_file = platform::path_for_io(file);
            LPCWSTR files[1] = {io_file.c_str()};
            if (rm_register(session, 1, files, 0, nullptr, 0, nullptr) == ERROR_SUCCESS) {
                UINT needed = 0;
                UINT count = 0;
                DWORD reasons = 0;
                DWORD rc = rm_get_list(session, &needed, &count, nullptr, &reasons);
                if (rc == ERROR_MORE_DATA && needed > 0) {
                    std::vector<RM_PROCESS_INFO> infos(needed);
                    count = needed;
                    rc = rm_get_list(session, &needed, &count, infos.data(), &reasons);
                    if (rc == ERROR_SUCCESS) {
                        for (UINT i = 0; i < count; ++i) {
                            LockingProcess lp;
                            lp.pid = static_cast<std::uint32_t>(infos[i].Process.dwProcessId);
                            lp.name = process_image_name(infos[i].Process.dwProcessId);
                            if (lp.name.empty()) {
                                lp.name = platform::utf16_to_utf8(
                                    std::wstring_view(infos[i].strAppName));
                            }
                            out.push_back(std::move(lp));
                        }
                    }
                }
            }
            rm_end(session);
        }
    }
    ::FreeLibrary(mod);
#else
    (void)file;
#endif
    return out;
}

struct BinaryInstallResult {
    bool ok = false;
    bool renamed_aside = false;
    std::filesystem::path old_path;
    std::string error;
    std::vector<LockingProcess> locking;
};

// Steps 5 + 6: stage to a temp file, flush, atomic replace with 6x OneDrive
// backoff, rename-aside fallback with rollback, post-copy SHA-256 assertion.
BinaryInstallResult install_binary_file(const std::filesystem::path& self,
                                        const std::filesystem::path& target,
                                        const std::string& self_hash) {
    BinaryInstallResult r;
    std::error_code ec;
    std::filesystem::create_directories(target.parent_path(), ec);

#ifdef _WIN32
    const DWORD pid = ::GetCurrentProcessId();
    const std::filesystem::path tmp =
        path_with_suffix(target, ".tmp." + std::to_string(pid) + ".1");

    if (::CopyFileW(platform::path_for_io(self).c_str(), platform::path_for_io(tmp).c_str(), FALSE) == 0) {
        r.error = "staging copy failed: " + win32_error_text(::GetLastError());
        return r;
    }
    if (HANDLE h = ::CreateFileW(platform::path_for_io(tmp).c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
        h != INVALID_HANDLE_VALUE) {
        ::FlushFileBuffers(h);
        ::CloseHandle(h);
    }

    DWORD last_error = 0;
    bool moved = false;
    constexpr unsigned long kBackoffMs[6] = {10, 20, 40, 80, 160, 320};
    for (int attempt = 0; attempt < 6; ++attempt) {
        if (::MoveFileExW(platform::path_for_io(tmp).c_str(), platform::path_for_io(target).c_str(), MOVEFILE_REPLACE_EXISTING) != 0) {
            moved = true;
            break;
        }
        last_error = ::GetLastError();
        if (!is_lock_error_code(last_error)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(kBackoffMs[attempt]));
    }

    if (!moved && (last_error == ERROR_ACCESS_DENIED || last_error == ERROR_SHARING_VIOLATION) &&
        std::filesystem::exists(target, ec)) {
        const std::string old_suffix =
            ".old." + format_compact_timestamp(platform::now_epoch_ms()) + "." +
            std::to_string(pid);
        std::filesystem::path old_path = path_with_suffix(target, old_suffix);
        for (int n = 1; n < 100 && std::filesystem::exists(old_path, ec); ++n) {
            old_path = path_with_suffix(target, old_suffix + "." + std::to_string(n));
        }
        if (::MoveFileExW(platform::path_for_io(target).c_str(), platform::path_for_io(old_path).c_str(), MOVEFILE_REPLACE_EXISTING) != 0) {
            if (::MoveFileExW(platform::path_for_io(tmp).c_str(), platform::path_for_io(target).c_str(), MOVEFILE_REPLACE_EXISTING) != 0) {
                moved = true;
                r.renamed_aside = true;
                r.old_path = old_path;
            } else {
                last_error = ::GetLastError();
                // Roll back: restore the displaced binary over the failed target.
                ::MoveFileExW(platform::path_for_io(old_path).c_str(), platform::path_for_io(target).c_str(), MOVEFILE_REPLACE_EXISTING);
            }
        } else {
            last_error = ::GetLastError();
        }
    }

    if (!moved) {
        std::error_code del_ec;
        std::filesystem::remove(tmp, del_ec);
        r.error = "replace failed: " + win32_error_text(last_error);
        r.locking = query_locking_processes(target);
        return r;
    }
#else
    const std::filesystem::path tmp = path_with_suffix(target, ".tmp.1");
    std::filesystem::copy_file(self, tmp, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        r.error = "staging copy failed: " + ec.message();
        return r;
    }
    ::chmod(tmp.c_str(), 0755);
    std::filesystem::rename(tmp, target, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        r.error = "replace failed";
        return r;
    }
#endif

    // Step 6: post-copy SHA-256 assertion against the running executable.
    if (sha256_file_hex(target) != self_hash) {
        r.error = "post-copy SHA-256 mismatch";
        if (r.renamed_aside) {
#ifdef _WIN32
            ::MoveFileExW(platform::path_for_io(r.old_path).c_str(), platform::path_for_io(target).c_str(), MOVEFILE_REPLACE_EXISTING);
#endif
            r.renamed_aside = false;
        }
        return r;
    }
    r.ok = true;
    return r;
}

struct ProbeOutcome {
    bool ok = false;
    std::string version;
    int tool_count = 0;
    std::string error;
};

// Step 7: hidden `<target> --version --json` self-probe (5 s timeout).
ProbeOutcome probe_binary(const std::filesystem::path& exe) {
    ProbeOutcome out;
    platform::ProcessSpec spec;
    // ProcessRunner requires an absolute executable path (Bare names and
    // relative paths are rejected fail-closed).
    std::error_code abs_ec;
    const std::filesystem::path absolute_exe = std::filesystem::absolute(exe, abs_ec);
    spec.command = (abs_ec ? exe : absolute_exe).wstring();
    spec.args = {L"--version", L"--json"};
    spec.timeout_ms = 5000;
    try {
        const platform::ProcessResult res = platform::ProcessRunner::run(spec);
        if (res.timed_out) {
            out.error = "self-probe timed out";
            return out;
        }
        if (res.exit_code != 0) {
            out.error = "self-probe exited with code " + std::to_string(res.exit_code);
            return out;
        }
        if (!res.stderr_text.empty()) {
            out.error = "self-probe wrote to stderr";
            return out;
        }
        const ordered_json j = ordered_json::parse(res.stdout_text, nullptr, false);
        if (j.is_discarded() || !j.is_object()) {
            out.error = "self-probe stdout is not a JSON object";
            return out;
        }
        out.version = j.value("version", std::string{});
        out.tool_count = j.value("toolCount", 0);
        if (out.version != VIBEZOO_VERSION) {
            out.error = "self-probe version mismatch: " + out.version;
            return out;
        }
        if (out.tool_count != static_cast<int>(mcp::kToolCount)) {
            out.error = "self-probe toolCount mismatch: " + std::to_string(out.tool_count);
            return out;
        }
        out.ok = true;
    } catch (const std::exception& e) {
        out.error = e.what();
    }
    return out;
}
// Step 3: displaced `vibezoo.exe.old.*` binaries go to the Recycle Bin.
std::size_t sweep_displaced(const std::filesystem::path& bin_dir, bool dry_run) {
    std::size_t count = 0;
    std::error_code ec;
    if (bin_dir.empty() || !std::filesystem::is_directory(bin_dir, ec)) return 0;
    std::vector<std::filesystem::path> victims;
    for (std::filesystem::directory_iterator it(bin_dir, ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code file_ec;
        if (!it->is_regular_file(file_ec)) continue;
        const std::wstring name = it->path().filename().wstring();
        if (name.rfind(L"vibezoo.exe.old.", 0) == 0) victims.push_back(it->path());
    }
    for (const auto& victim : victims) {
        if (dry_run) {
            ++count;
            continue;
        }
        if (platform::move_to_recycle_bin(victim)) ++count;
    }
    return count;
}

// ---------------------------------------------------------------------------
// mcp_settings.json merger (§7.3)
// ---------------------------------------------------------------------------

struct FileOpResult {
    std::string status;  // written|unchanged|cleaned|dry-run|skipped|missing|invalid|error|disabled
    std::string path;
    std::string message;
    std::string backup;
    bool changed = false;
    std::size_t item_count = 0;
};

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
    std::string lang = "en";
    if (old_env != nullptr) {
        const auto lang_it = old_env->find("VIBEZOO_LANG");
        if (lang_it != old_env->end() && lang_it->is_string()) lang = lang_it->get<std::string>();
    }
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
        ordered_json always = ordered_json::array();
        std::set<std::string> seen;
        for (const std::string& name : canonical_tool_names()) {
            always.push_back(name);
            seen.insert(name);
        }
        if (existing != nullptr) {
            const auto allow_it = existing->find("alwaysAllow");
            if (allow_it != existing->end() && allow_it->is_array()) {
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
// custom_modes.yaml block-scalar-safe merger (§7.4)
// ---------------------------------------------------------------------------

struct ModeBlock {
    std::string slug;
    std::vector<std::string> core;      // item lines without trailing trivia
    std::vector<std::string> trailing;  // blank / comment separator lines
};

struct ModesDoc {
    bool has_key = false;
    int item_indent = 0;                 // indentation of the sequence items
    std::vector<std::string> header;     // lines before customModes:
    std::vector<std::string> pre_items;  // trivia between key and first item
    std::vector<ModeBlock> items;
    std::vector<std::string> footer;     // top-level content after customModes
};

std::vector<std::string> split_yaml_lines(std::string_view text) {
    std::string norm(text);
    if (norm.size() >= 3 && static_cast<unsigned char>(norm[0]) == 0xEF &&
        static_cast<unsigned char>(norm[1]) == 0xBB &&
        static_cast<unsigned char>(norm[2]) == 0xBF) {
        norm.erase(0, 3);
    }
    std::string lf;
    lf.reserve(norm.size());
    for (std::size_t i = 0; i < norm.size(); ++i) {
        const char c = norm[i];
        if (c == '\r') {
            if (i + 1 < norm.size() && norm[i + 1] == '\n') continue;
            lf.push_back('\n');
        } else {
            lf.push_back(c);
        }
    }
    std::vector<std::string> lines;
    if (lf.empty()) return lines;
    std::size_t start = 0;
    while (true) {
        const std::size_t nl = lf.find('\n', start);
        if (nl == std::string::npos) {
            lines.push_back(lf.substr(start));
            break;
        }
        lines.push_back(lf.substr(start, nl - start));
        start = nl + 1;
        if (start >= lf.size()) break;
    }
    return lines;
}

int indent_of(const std::string& line) {
    int i = 0;
    const int n = static_cast<int>(line.size());
    while (i < n && (line[static_cast<std::size_t>(i)] == ' ' ||
                     line[static_cast<std::size_t>(i)] == '\t')) {
        ++i;
    }
    return i;
}

std::string trim_copy(std::string_view sv) {
    std::size_t b = 0;
    std::size_t e = sv.size();
    while (b < e && (sv[b] == ' ' || sv[b] == '\t')) ++b;
    while (e > b && (sv[e - 1] == ' ' || sv[e - 1] == '\t')) --e;
    return std::string(sv.substr(b, e - b));
}

bool is_dash_line(std::string_view t) {
    return !t.empty() && t[0] == '-' && (t.size() == 1 || t[1] == ' ' || t[1] == '\t');
}

// Shifts non-blank lines at or deeper than from_indent so a template block
// matches the user's existing sequence indentation (0 vs 2 spaces).
std::vector<std::string> reindent_lines(const std::vector<std::string>& lines, int from_indent,
                                        int to_indent) {
    if (from_indent == to_indent) return lines;
    std::vector<std::string> out;
    out.reserve(lines.size());
    for (const std::string& line : lines) {
        if (trim_copy(line).empty()) {
            out.push_back(line);
            continue;
        }
        const int ind = indent_of(line);
        if (ind < from_indent) {
            out.push_back(line);
            continue;
        }
        const int shifted = ind + (to_indent - from_indent);
        if (shifted < 0) {
            out.push_back(line);
            continue;
        }
        out.push_back(std::string(static_cast<std::size_t>(shifted), ' ') +
                      line.substr(static_cast<std::size_t>(ind)));
    }
    return out;
}

// True when the line's value is a block scalar opener. YAML header syntax is
// | or > followed by an optional indentation indicator (digit) and a
// chomping indicator (- or +), in either order (|2-, |2+, >2-, |- , ...).
bool opens_block_scalar(const std::string& line) {
    std::string t = trim_copy(line);
    if (is_dash_line(t)) t = trim_copy(std::string_view(t).substr(1));
    std::size_t colon = std::string::npos;
    bool in_sq = false;
    bool in_dq = false;
    for (std::size_t i = 0; i < t.size(); ++i) {
        const char c = t[i];
        if (in_sq) {
            if (c == '\'') in_sq = false;
            continue;
        }
        if (in_dq) {
            if (c == '"' && (i == 0 || t[i - 1] != '\\')) in_dq = false;
            continue;
        }
        if (c == '\'') {
            in_sq = true;
        } else if (c == '"') {
            in_dq = true;
        } else if (c == ':' && i + 1 < t.size() && (t[i + 1] == ' ' || t[i + 1] == '\t')) {
            colon = i;
            break;
        }
    }
    if (colon == std::string::npos) return false;
    std::string value = trim_copy(std::string_view(t).substr(colon + 1));
    const std::size_t hash = value.find(" #");
    if (hash != std::string::npos) value = trim_copy(std::string_view(value).substr(0, hash));
    if (value.empty() || (value.front() != '|' && value.front() != '>')) return false;
    // Tail: optional indentation digit (1-9) and/or one chomping indicator
    // (- or +), in any order, nothing else.
    bool chomp = false;
    bool indent_indicator = false;
    for (std::size_t i = 1; i < value.size(); ++i) {
        const char c = value[i];
        if ((c == '-' || c == '+') && !chomp) {
            chomp = true;
        } else if (c >= '1' && c <= '9' && !indent_indicator) {
            indent_indicator = true;
        } else {
            return false;
        }
    }
    return true;
}

// Parent indentation a block scalar opened on `line` keeps its body under:
// the mapping-key column, which for `- key: |` is the key column after the
// dash + spaces (dash indent + 2), NOT the dash column itself. Using the dash
// column would treat a sibling `slug:` at key indent as scalar body text, so
// the slug was missed and the installer appended a duplicate slug (Zoo Code
// then drops ALL custom modes).
int block_scalar_parent_indent(const std::string& line) {
    const int ind = indent_of(line);
    const std::string t = trim_copy(line);
    if (!is_dash_line(t)) return ind;
    const std::size_t dash = line.find('-');
    std::size_t off = dash == std::string::npos ? 0 : dash + 1;
    while (off < line.size() && (line[off] == ' ' || line[off] == '\t')) ++off;
    return static_cast<int>(off) > ind ? static_cast<int>(off) : ind + 2;
}

// Parses `slug: <value>` (with optional quotes / trailing comment).
std::string parse_slug_value(std::string_view content) {
    if (content.size() < 4 || content.compare(0, 4, "slug") != 0) return {};
    std::string_view v = content.substr(4);
    while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.remove_prefix(1);
    if (v.empty() || v.front() != ':') return {};
    v.remove_prefix(1);
    std::string value = trim_copy(v);
    if (value.empty()) return {};
    if (value.front() == '"' || value.front() == '\'') {
        const std::size_t end = value.find(value.front(), 1);
        if (end == std::string::npos) return {};
        return value.substr(1, end - 1);
    }
    const std::size_t hash = value.find(" #");
    if (hash != std::string::npos) value = trim_copy(std::string_view(value).substr(0, hash));
    return value;
}

std::string extract_slug_from_block(const std::vector<std::string>& lines) {
    bool in_block = false;
    int parent_indent = -1;
    for (const std::string& line : lines) {
        const int ind = indent_of(line);
        const std::string t = trim_copy(line);
        if (in_block) {
            if (t.empty() || ind > parent_indent) continue;
            in_block = false;
        }
        if (t.empty() || t.front() == '#') continue;
        std::string_view content = t;
        if (is_dash_line(content)) {
            content = std::string_view(content).substr(1);
            while (!content.empty() && (content.front() == ' ' || content.front() == '\t')) {
                content.remove_prefix(1);
            }
        }
        if (const std::string slug = parse_slug_value(content); !slug.empty()) return slug;
        if (opens_block_scalar(line)) {
            in_block = true;
            parent_indent = block_scalar_parent_indent(line);
        }
    }
    return {};
}

void split_block_trailing(ModeBlock& block) {
    bool in_block = false;
    int parent_indent = -1;
    std::vector<bool> trivia(block.core.size(), false);
    for (std::size_t j = 0; j < block.core.size(); ++j) {
        const int ind = indent_of(block.core[j]);
        const std::string t = trim_copy(block.core[j]);
        if (in_block) {
            if (t.empty() || ind > parent_indent) continue;  // literal scalar body
            in_block = false;
        }
        if (t.empty() || t.front() == '#') {
            trivia[j] = true;
            continue;
        }
        if (opens_block_scalar(block.core[j])) {
            in_block = true;
            parent_indent = block_scalar_parent_indent(block.core[j]);
        }
    }
    std::size_t cut = block.core.size();
    while (cut > 0 && trivia[cut - 1]) --cut;
    block.trailing.assign(block.core.begin() + static_cast<std::ptrdiff_t>(cut), block.core.end());
    block.core.resize(cut);
}

ModesDoc parse_modes_document(std::string_view text) {
    ModesDoc out;
    const std::vector<std::string> lines = split_yaml_lines(text);

    std::size_t key_index = lines.size();
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (indent_of(lines[i]) != 0) continue;
        const std::string t = trim_copy(lines[i]);
        if (t.size() >= 11 && t.compare(0, 11, "customModes") == 0) {
            const std::string rest = trim_copy(std::string_view(t).substr(11));
            if (!rest.empty() && rest[0] == ':') {
                key_index = i;
                break;
            }
        }
    }
    if (key_index == lines.size()) {
        out.header = lines;
        return out;
    }
    out.has_key = true;
    out.header.assign(lines.begin(), lines.begin() + static_cast<std::ptrdiff_t>(key_index));

    int item_indent = -1;
    bool in_block = false;
    int block_parent_indent = 0;
    std::ptrdiff_t current = -1;

    for (std::size_t i = key_index + 1; i < lines.size(); ++i) {
        const std::string& line = lines[i];
        const int ind = indent_of(line);
        const std::string t = trim_copy(line);
        if (in_block) {
            if (t.empty() || ind > block_parent_indent) {
                if (current >= 0) {
                    out.items[static_cast<std::size_t>(current)].core.push_back(line);
                } else {
                    out.pre_items.push_back(line);
                }
                continue;
            }
            in_block = false;
        }
        if (t.empty() || t.front() == '#') {
            if (current >= 0) {
                out.items[static_cast<std::size_t>(current)].core.push_back(line);
            } else {
                out.pre_items.push_back(line);
            }
            continue;
        }
        if (item_indent < 0) item_indent = ind;
        if (ind == item_indent && is_dash_line(t)) {
            ModeBlock block;
            block.core.push_back(line);
            out.items.push_back(std::move(block));
            current = static_cast<std::ptrdiff_t>(out.items.size()) - 1;
            if (opens_block_scalar(line)) {
                in_block = true;
                block_parent_indent = block_scalar_parent_indent(line);
            }
            continue;
        }
        if (current < 0 && ind == 0) {
            out.footer.assign(lines.begin() + static_cast<std::ptrdiff_t>(i), lines.end());
            break;
        }
        // Top-level (indent 0) keys after the customModes sequence belong to
        // the document footer, never to the last item's core: a foreign
        // `someKey: value` was previously absorbed into the last item and
        // DELETED when that item was a replaced VibeZoo slug.
        if (ind == 0 && current >= 0) {
            out.footer.assign(lines.begin() + static_cast<std::ptrdiff_t>(i), lines.end());
            break;
        }
        if (current >= 0 && ind <= item_indent) {
            out.items[static_cast<std::size_t>(current)].core.push_back(line);
            continue;
        }
        if (current < 0) {
            out.pre_items.push_back(line);
            if (opens_block_scalar(line)) {
                in_block = true;
                block_parent_indent = block_scalar_parent_indent(line);
            }
            continue;
        }
        out.items[static_cast<std::size_t>(current)].core.push_back(line);
        if (opens_block_scalar(line)) {
            in_block = true;
            block_parent_indent = block_scalar_parent_indent(line);
        }
    }

    for (ModeBlock& block : out.items) {
        block.slug = extract_slug_from_block(block.core);
        split_block_trailing(block);
    }
    if (item_indent > 0) out.item_indent = item_indent;
    return out;
}

std::string render_modes_document(const ModesDoc& doc, const std::vector<ModeBlock>& tpl_items) {
    const int tpl_indent =
        (!tpl_items.empty() && !tpl_items[0].core.empty()) ? indent_of(tpl_items[0].core[0]) : 2;
    const int target_indent = doc.items.empty() ? tpl_indent : doc.item_indent;

    std::vector<std::string> out_lines = doc.header;
    out_lines.push_back("customModes:");
    for (const std::string& line : doc.pre_items) out_lines.push_back(line);

    std::set<std::string> emitted;
    bool any_item = false;
    for (const ModeBlock& item : doc.items) {
        const ModeBlock* tpl = nullptr;
        if (is_vibezoo_mode_slug(item.slug)) {
            for (const ModeBlock& candidate : tpl_items) {
                if (candidate.slug == item.slug) {
                    tpl = &candidate;
                    break;
                }
            }
        }
        if (tpl != nullptr) {
            if (emitted.count(item.slug) != 0) continue;  // drop duplicate VibeZoo slugs
            for (const std::string& line : reindent_lines(tpl->core, tpl_indent, target_indent)) {
                out_lines.push_back(line);
            }
            // Keep the template's separator blanks; comment lines that belonged
            // to the replaced item's separator are preserved verbatim.
            const std::vector<std::string>& blank_source =
                !tpl->trailing.empty() ? tpl->trailing : item.trailing;
            for (const std::string& line : blank_source) {
                if (trim_copy(line).empty()) out_lines.push_back(line);
            }
            for (const std::string& line : item.trailing) {
                if (!trim_copy(line).empty()) out_lines.push_back(line);
            }
            emitted.insert(item.slug);
        } else {
            for (const std::string& line : item.core) out_lines.push_back(line);
            for (const std::string& line : item.trailing) out_lines.push_back(line);
        }
        any_item = true;
    }
    for (const ModeBlock& tpl : tpl_items) {
        if (emitted.count(tpl.slug) != 0) continue;
        if (any_item && !out_lines.empty() && !out_lines.back().empty()) {
            out_lines.push_back(std::string());
        }
        for (const std::string& line : reindent_lines(tpl.core, tpl_indent, target_indent)) {
            out_lines.push_back(line);
        }
        for (const std::string& line : tpl.trailing) out_lines.push_back(line);
        any_item = true;
    }
    for (const std::string& line : doc.footer) out_lines.push_back(line);

    while (!out_lines.empty() && trim_copy(out_lines.back()).empty()) out_lines.pop_back();
    std::string text;
    for (const std::string& line : out_lines) {
        text += line;
        text.push_back('\n');
    }
    return text;
}

FileOpResult merge_custom_modes(const std::filesystem::path& modes_file, bool dry_run) {
    FileOpResult r;
    r.path = path_to_utf8(modes_file);
    const ModesDoc template_doc = parse_modes_document(kVibezooModeYaml);
    const std::vector<ModeBlock>& tpl_items = template_doc.items;

    std::error_code ec;
    const bool exists = std::filesystem::exists(modes_file, ec);
    std::string existing;
    if (exists) {
        const auto text = platform::read_file_text(modes_file, kMaxModesBytes);
        if (!text) {
            r.status = "error";
            r.message = "existing custom_modes.yaml is unreadable or too large; left untouched";
            return r;
        }
        existing = *text;
    }

    const ModesDoc doc = parse_modes_document(existing);
    const std::string rendered = render_modes_document(doc, tpl_items);
    if (exists && rendered == existing) {
        r.status = "unchanged";
        r.message = "already canonical";
        return r;
    }
    if (dry_run) {
        r.status = "dry-run";
        r.changed = true;
        return r;
    }
    if (exists) {
        r.backup = make_backup(modes_file);
        if (r.backup.empty()) {
            r.status = "error";
            r.message = "failed to create backup";
            return r;
        }
    }
    if (!platform::atomic_write_text(modes_file, rendered)) {
        r.status = "error";
        r.message = "atomic write failed";
        return r;
    }
    touch_mtime(modes_file);
    r.status = "written";
    r.changed = true;
    return r;
}

std::string render_custom_modes_without_vibezoo(std::string_view yaml) {
    const std::string original(yaml);
    const ModesDoc doc = parse_modes_document(yaml);
    if (!doc.has_key) return original;
    bool removed = false;
    std::vector<std::string> out = doc.header;
    out.push_back("customModes:");
    for (const auto& line : doc.pre_items) out.push_back(line);
    for (const auto& item : doc.items) {
        if (is_vibezoo_mode_slug(item.slug)) {
            removed = true;
            continue;
        }
        for (const auto& line : item.core) out.push_back(line);
        for (const auto& line : item.trailing) out.push_back(line);
    }
    for (const auto& line : doc.footer) out.push_back(line);
    if (!removed) return original;
    while (!out.empty() && trim_copy(out.back()).empty()) out.pop_back();
    std::string text;
    for (const auto& line : out) {
        text += line;
        text.push_back('\n');
    }
    return text;
}

FileOpResult remove_vibezoo_modes(const std::filesystem::path& modes_file) {
    FileOpResult r;
    r.path = path_to_utf8(modes_file);
    std::error_code ec;
    if (!std::filesystem::exists(modes_file, ec)) {
        r.status = "missing";
        return r;
    }
    const auto text = platform::read_file_text(modes_file, kMaxModesBytes);
    if (!text) {
        r.status = "error";
        r.message = "custom_modes.yaml is unreadable or too large; left untouched";
        return r;
    }
    const ModesDoc before = parse_modes_document(*text);
    std::size_t removed = 0;
    for (const auto& item : before.items) {
        if (is_vibezoo_mode_slug(item.slug)) ++removed;
    }
    r.item_count = removed;
    if (removed == 0) {
        r.status = "unchanged";
        return r;
    }
    r.backup = make_backup(modes_file);
    if (r.backup.empty()) {
        r.status = "error";
        r.message = "failed to create backup";
        return r;
    }
    if (!platform::atomic_write_text(modes_file, render_custom_modes_without_vibezoo(*text))) {
        r.status = "error";
        r.message = "atomic write failed";
        return r;
    }
    r.status = "cleaned";
    r.changed = true;
    return r;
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

bool path_contains_entry(std::string_view path_value, std::string_view entry) {
    for (const std::string& token : split_path_entries(path_value)) {
        if (path_token_matches(token, entry)) return true;
    }
    return false;
}

std::optional<std::string> path_add_entry(std::string_view current, std::string_view entry) {
    if (normalize_path_entry(entry).empty()) return std::nullopt;
    if (path_contains_entry(current, entry)) return std::nullopt;
    std::vector<std::string> parts = split_path_entries(current);
    parts.emplace_back(entry);
    return join_path_entries(parts);
}

std::optional<std::string> path_remove_entry(std::string_view current, std::string_view entry) {
    const std::vector<std::string> parts = split_path_entries(current);
    std::vector<std::string> kept;
    kept.reserve(parts.size());
    bool removed = false;
    for (const std::string& part : parts) {
        if (path_token_matches(part, entry)) {
            removed = true;
            continue;
        }
        kept.push_back(part);
    }
    if (!removed) return std::nullopt;
    return join_path_entries(kept);
}

std::filesystem::path resolve_install_target(const std::filesystem::path& requested_bin_dir,
                                             bool create_dirs) {
    std::filesystem::path bin_dir = requested_bin_dir.empty() ? default_bin_dir() : requested_bin_dir;
    std::error_code ec;
    if (create_dirs) std::filesystem::create_directories(bin_dir, ec);
    std::filesystem::path target = bin_dir / kExeName;
#ifdef _WIN32
    if (platform::is_cmd_safe_path(target)) return target;
    if (const auto short_dir = platform::short_path_name(bin_dir);
        short_dir && !short_dir->empty()) {
        const std::filesystem::path short_target = std::filesystem::path(*short_dir) / kExeName;
        if (platform::is_cmd_safe_path(short_target)) return short_target;
    }
    if (const auto program_data = platform::getenv_utf8("ProgramData");
        program_data && !program_data->empty()) {
        const std::filesystem::path fallback_dir =
            path_from_utf8(*program_data) / L"VibeZoo" / L"bin";
        if (create_dirs) std::filesystem::create_directories(fallback_dir, ec);
        const std::filesystem::path fallback = fallback_dir / kExeName;
        if (platform::is_cmd_safe_path(fallback)) return fallback;
    }
    if (const auto system_drive = platform::getenv_utf8("SystemDrive");
        system_drive && !system_drive->empty()) {
        const std::filesystem::path fallback_dir =
            path_from_utf8(*system_drive) / L"vibezoo" / L"bin";
        if (create_dirs) std::filesystem::create_directories(fallback_dir, ec);
        const std::filesystem::path fallback = fallback_dir / kExeName;
        if (platform::is_cmd_safe_path(fallback)) return fallback;
    }
#endif
    return target;
}

bool same_path(const std::filesystem::path& a, const std::filesystem::path& b) {
    if (a.empty() || b.empty()) return false;
    std::error_code ec;
    if (std::filesystem::equivalent(a, b, ec)) return true;
    const std::filesystem::path ca = platform::canonical_or_lexical(a);
    const std::filesystem::path cb = platform::canonical_or_lexical(b);
#ifdef _WIN32
    return fold_case(ca.lexically_normal().wstring()) ==
           fold_case(cb.lexically_normal().wstring());
#else
    return ca.lexically_normal() == cb.lexically_normal();
#endif
}

// ---------------------------------------------------------------------------
// User PATH registration (HKCU\Environment\Path; never the machine PATH,
// never admin, never setx). Non-fatal: failures are reported with the Win32
// error code and the install/uninstall flow continues.
// ---------------------------------------------------------------------------

struct PathEntryOutcome {
    std::string status;  // added|exists|removed|absent|error|skipped|dry-run
    std::string error;
};

// Default install directory derived from kUserPathEntry (the path is spelled
// once, in the entry constant).
std::filesystem::path canonical_user_bin_dir() {
    return path_from_utf8(expand_env_refs(kUserPathEntry));
}

bool is_canonical_user_bin_dir(const std::filesystem::path& dir) {
    return !dir.empty() && same_path(dir, canonical_user_bin_dir());
}

// Registration applies only when the default bin dir IS
// %USERPROFILE%\.vibezoo\bin (VIBEZOO_HOME not overridden). Sandboxes with a
// redirected VIBEZOO_HOME therefore never reach the real user registry.
bool user_path_entry_applies() { return is_canonical_user_bin_dir(default_bin_dir()); }

#ifdef _WIN32

struct RegPathValue {
    DWORD error = ERROR_SUCCESS;
    bool missing = false;
    DWORD type = REG_EXPAND_SZ;
    std::string value;
};

RegPathValue read_environment_path(HKEY key) {
    RegPathValue out;
    DWORD type = 0;
    DWORD size = 0;
    LONG rc = ::RegQueryValueExW(key, L"Path", nullptr, &type, nullptr, &size);
    if (rc == ERROR_FILE_NOT_FOUND) {
        out.missing = true;
        out.type = REG_EXPAND_SZ;
        return out;
    }
    if (rc != ERROR_SUCCESS) {
        out.error = static_cast<DWORD>(rc);
        return out;
    }
    if (type != REG_SZ && type != REG_EXPAND_SZ) {
        out.error = ERROR_INVALID_DATA;
        return out;
    }
    out.type = type;
    if (size == 0) return out;
    if (size % sizeof(wchar_t) != 0) {
        out.error = ERROR_INVALID_DATA;
        return out;
    }
    std::wstring buffer(static_cast<std::size_t>(size) / sizeof(wchar_t), L'\0');
    DWORD read_size = size;
    rc = ::RegQueryValueExW(key, L"Path", nullptr, &type,
                            reinterpret_cast<LPBYTE>(buffer.data()), &read_size);
    if (rc != ERROR_SUCCESS) {
        out.error = static_cast<DWORD>(rc);
        return out;
    }
    if (type != REG_SZ && type != REG_EXPAND_SZ) {
        out.error = ERROR_INVALID_DATA;
        return out;
    }
    std::size_t chars = static_cast<std::size_t>(read_size) / sizeof(wchar_t);
    if (chars > buffer.size()) chars = buffer.size();
    while (chars > 0 && buffer[chars - 1] == L'\0') --chars;
    const std::size_t nul = buffer.find(L'\0');
    if (nul != std::wstring::npos && nul < chars) chars = nul;
    out.value = platform::utf16_to_utf8(std::wstring_view(buffer.data(), chars));
    return out;
}

DWORD write_environment_path(HKEY key, DWORD type, const std::string& value) {
    const std::wstring wide = platform::utf8_to_utf16(value);
    const DWORD bytes = static_cast<DWORD>((wide.size() + 1) * sizeof(wchar_t));
    const LONG rc = ::RegSetValueExW(key, L"Path", 0, type,
                                     reinterpret_cast<const BYTE*>(wide.c_str()), bytes);
    return rc == ERROR_SUCCESS ? ERROR_SUCCESS : static_cast<DWORD>(rc);
}

// Best-effort: tell already-running shells/Explorer the environment changed.
// Failure is non-fatal (new logon sessions still read the registry).
void broadcast_environment_change() {
    DWORD_PTR ignored = 0;
    ::SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                          reinterpret_cast<LPARAM>(L"Environment"), SMTO_ABORTIFHUNG, 5000,
                          &ignored);
}

#endif  // _WIN32

PathEntryOutcome update_user_path(bool add) {
    PathEntryOutcome out;
#ifdef _WIN32
    HKEY key = nullptr;
    const LONG open_rc = ::RegOpenKeyExW(HKEY_CURRENT_USER, L"Environment", 0,
                                         KEY_QUERY_VALUE | KEY_SET_VALUE, &key);
    if (open_rc != ERROR_SUCCESS) {
        out.status = "error";
        out.error = "RegOpenKeyExW(HKCU\\Environment): " +
                    win32_error_text(static_cast<unsigned long>(open_rc));
        return out;
    }
    const RegPathValue current = read_environment_path(key);
    if (current.error != ERROR_SUCCESS) {
        ::RegCloseKey(key);
        out.status = "error";
        out.error = "RegQueryValueExW(Path): " +
                    win32_error_text(static_cast<unsigned long>(current.error));
        return out;
    }
    // Windows expands REG_EXPAND_SZ but not REG_SZ: preserve the value's type
    // and write the form that actually resolves for that type. A missing
    // value is created as REG_EXPAND_SZ with the %USERPROFILE% form.
    const std::string entry = (current.type == REG_SZ && !current.missing)
                                  ? path_to_utf8(canonical_user_bin_dir())
                                  : std::string(kUserPathEntry);
    std::optional<std::string> updated;
    const char* action_status = nullptr;
    if (add) {
        updated = path_add_entry(current.value, entry);
        action_status = "added";
    } else {
        if (current.missing) {
            ::RegCloseKey(key);
            out.status = "absent";
            return out;
        }
        updated = path_remove_entry(current.value, entry);
        action_status = "removed";
    }
    if (!updated) {
        ::RegCloseKey(key);
        out.status = add ? "exists" : "absent";
        return out;
    }
    const DWORD write_error = write_environment_path(key, current.type, *updated);
    ::RegCloseKey(key);
    if (write_error != ERROR_SUCCESS) {
        out.status = "error";
        out.error = "RegSetValueExW(Path): " +
                    win32_error_text(static_cast<unsigned long>(write_error));
        return out;
    }
    broadcast_environment_change();
    out.status = action_status;
    return out;
#else
    (void)add;
    out.status = "skipped";
    return out;
#endif
}

std::filesystem::path resolve_settings_file(const std::filesystem::path& explicit_path) {
    if (!explicit_path.empty()) {
        if (path_is_directory_or_empty_name(explicit_path)) {
            return explicit_path / L"mcp_settings.json";
        }
        return explicit_path;
    }
    const std::vector<std::filesystem::path> dirs = platform::vscode_user_dirs();
    if (dirs.empty()) return {};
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

std::string render_merged_custom_modes(std::string_view yaml) {
    const ModesDoc doc = parse_modes_document(yaml);
    const ModesDoc template_doc = parse_modes_document(kVibezooModeYaml);
    return render_modes_document(doc, template_doc.items);
}

CustomModesInfo inspect_custom_modes(std::string_view yaml) {
    CustomModesInfo info;
    const ModesDoc doc = parse_modes_document(yaml);
    info.has_custom_modes_key = doc.has_key;
    for (const ModeBlock& block : doc.items) {
        if (!block.slug.empty()) info.slugs.push_back(block.slug);
    }
    return info;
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

int run_install(const InstallOptions& opts) {
    ToolTargets targets;
    if (!parse_tool_targets(opts.tools, targets)) {
        std::fprintf(stderr, "vibezoo install: unknown --tools value '%s'\n", opts.tools.c_str());
        return 2;
    }

    std::vector<std::string> errors;

    // ---- steps 1-7: atomic self-copy + probe ----
    const std::filesystem::path self = running_executable_path();
    const std::filesystem::path target = resolve_install_target(opts.bin_dir, !opts.dry_run);
    const std::string self_hash = sha256_file_hex(self);

    ordered_json bin = ordered_json::object();
    bin["source"] = self.empty() ? ordered_json(nullptr) : ordered_json(path_to_utf8(self));
    bin["target"] = ordered_json(path_to_utf8(target));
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

    if (self.empty() || self_hash.empty()) {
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

    // ---- user PATH registration (convenience; never fatal) ----
    std::string path_entry_status = "skipped";
    std::string path_entry_error;
    if (user_path_entry_applies() && is_canonical_user_bin_dir(target.parent_path())) {
        if (opts.dry_run) {
            path_entry_status = "dry-run";
        } else if (bin_status != "error") {
            const PathEntryOutcome outcome = update_user_path(true);
            path_entry_status = outcome.status;
            path_entry_error = outcome.error;
        }
    }

    // Step 7: hidden `<target> --version --json` self-probe.
    ordered_json probe = ordered_json::object();
    probe["ok"] = false;
    probe["status"] = "skipped";
    probe["version"] = nullptr;
    probe["tool_count"] = nullptr;
    probe["error"] = nullptr;
    if (!opts.dry_run && bin_status != "error") {
        const ProbeOutcome outcome = probe_binary(target);
        probe["ok"] = outcome.ok;
        probe["status"] = outcome.ok ? "pass" : "fail";
        if (!outcome.version.empty()) probe["version"] = outcome.version;
        if (outcome.tool_count > 0) probe["tool_count"] = outcome.tool_count;
        if (!outcome.ok) {
            probe["error"] = outcome.error;
            errors.push_back("probe: " + outcome.error);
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
    if (targets.zoo_code) {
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
    if (opts.no_modes) {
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
    {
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
    if (!opts.clean_project.empty()) {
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
        if (enabled) {
            std::error_code iec;
            if (require_existing_dir && !std::filesystem::is_directory(file_path.parent_path(), iec)) {
                entry["error"] = "IDE directory not present";
            } else {
                try {
                    const FileOpResult fr = merge_mcp_settings(file_path, target, false,
                                                               opts.dry_run);
                    entry["status"] = fr.status;
                    if (fr.status == "written") other_written = true;
                    if (fr.status == "error") entry["error"] = fr.message;
                } catch (const std::exception& e) {
                    entry["status"] = "error";
                    entry["error"] = e.what();
                }
            }
        }
        others.push_back(std::move(entry));
    };
    add_ide_target("antigravity", targets.antigravity,
                   home / ".gemini" / "config" / "plugins" / "vibezoo" / "mcp_config.json", false);
    add_ide_target("claude-code", targets.claude_code,
                   home / ".claude" / "plugins" / "vibezoo" / ".mcp.json", false);
    add_ide_target("cursor", targets.cursor, home / ".cursor" / "mcp.json", false);
    add_ide_target("cline", targets.cline, home / ".cline" / "mcp_settings.json", true);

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
            if (i + 1 >= args.size() || args[++i] != "zoo-code") {
                std::fprintf(stderr, "vibezoo uninstall: --tools must be zoo-code\n");
                return 2;
            }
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
        std::fprintf(stderr, "vibezoo uninstall: --tools zoo-code is required\n");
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
    const std::filesystem::path settings_file = resolve_settings_file(opts.zoo_settings);
    ordered_json mcp = ordered_json::object();
    mcp["path"] = settings_file.empty() ? ordered_json(nullptr) : ordered_json(path_to_utf8(settings_file));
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
    if (!settings_file.empty()) {
        const FileOpResult mcp_result = remove_mcp_vibezoo(settings_file, false);
        apply(mcp_result, mcp, nullptr);
        const FileOpResult modes_result = remove_vibezoo_modes(settings_file.parent_path() / "custom_modes.yaml");
        apply(modes_result, modes, "removed");
        failed = mcp_result.status == "error" || mcp_result.status == "invalid" ||
                 modes_result.status == "error";
    }
    const bool changed = mcp.value("removed", false) || modes.value("removed", 0) != 0;
    // User PATH cleanup: only when the default bin dir is the canonical
    // %USERPROFILE%\.vibezoo\bin; non-fatal like install.
    std::string path_entry_status = "skipped";
    std::string path_entry_error;
    if (user_path_entry_applies()) {
        const PathEntryOutcome outcome = update_user_path(false);
        path_entry_status = outcome.status;
        path_entry_error = outcome.error;
    }
    const bool path_changed = path_entry_status == "removed";
    const std::string status =
        failed ? "failed" : (changed || path_changed ? "uninstalled" : "unchanged");
    ordered_json report = ordered_json::object();
    report["version"] = VIBEZOO_VERSION;
    report["status"] = status;
    report["tools"] = ordered_json::array({"zoo-code"});
    report["mcp_settings"] = std::move(mcp);
    report["custom_modes"] = std::move(modes);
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
