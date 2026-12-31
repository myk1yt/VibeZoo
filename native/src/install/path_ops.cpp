// VibeZoo native -- pure path/filesystem helpers for the installer
// (binary self-copy, self-probe, PATH entry algorithms; no registry IO).
#include "install/path_ops.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cwctype>
#include <filesystem>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <restartmanager.h>
#else
#include <sys/stat.h>
#endif

#include "install/installer.hpp"
#include "mcp/tool_schemas.hpp"
#include "platform/platform.hpp"
#include "platform/process.hpp"
#include "version.hpp"

namespace vibezoo::install {

namespace {

#ifndef _WIN32
constexpr const wchar_t* kExeName = L"vibezoo";
#else
constexpr const wchar_t* kExeName = L"vibezoo.exe";
#endif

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

#ifdef _WIN32
std::wstring fold_case(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(::towlower(c));
    return s;
}
#endif

// ---------------------------------------------------------------------------
// Windows binary install helpers
// ---------------------------------------------------------------------------

#ifdef _WIN32
bool is_lock_error_code(unsigned long err) {
    return err == ERROR_ACCESS_DENIED || err == ERROR_SHARING_VIOLATION ||
           err == ERROR_LOCK_VIOLATION;
}
#endif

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
// Windows-only: no Restart Manager equivalent; POSIX callers see empty info.
#ifdef _WIN32
std::vector<LockingProcess> query_locking_processes(const std::filesystem::path& file) {
    std::vector<LockingProcess> out;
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
    return out;
}
#endif

}  // namespace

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
    // Backup retention cap (FIX-085): keep the newest 5 `<name>.bak.*` copies;
    // older ones are sent to the Recycle Bin.
    constexpr std::size_t kMaxBackups = 5;
    const std::string prefix = path_to_utf8(p.filename()) + ".bak.";
    std::vector<std::filesystem::path> backups;
    std::error_code dir_ec;
    const std::filesystem::path dir = p.parent_path().empty() ? std::filesystem::path(L".")
                                                              : p.parent_path();
    for (std::filesystem::directory_iterator it(dir, dir_ec), end;
         !dir_ec && it != end; it.increment(dir_ec)) {
        std::error_code fec;
        if (!it->is_regular_file(fec)) continue;
        if (path_to_utf8(it->path().filename()).rfind(prefix, 0) == 0) {
            backups.push_back(it->path());
        }
    }
    if (backups.size() > kMaxBackups) {
        std::sort(backups.begin(), backups.end(),
                  [](const std::filesystem::path& a, const std::filesystem::path& b) {
                      return path_to_utf8(a.filename()) > path_to_utf8(b.filename());
                  });
        for (std::size_t i = kMaxBackups; i < backups.size(); ++i) {
            platform::move_to_recycle_bin(backups[i]);
        }
    }
    return path_to_utf8(candidate);
}

bool path_is_directory_or_empty_name(const std::filesystem::path& p) {
    std::error_code ec;
    return std::filesystem::is_directory(p, ec) || p.filename().empty();
}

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

// Step 7: hidden `<target> --version --json` self-probe (5 s timeout).
ProbeOutcome probe_binary(const std::filesystem::path& exe) {
    ProbeOutcome out;
    platform::ProcessSpec spec;
    // ProcessRunner requires an absolute executable path (Bare names and
    // relative paths are rejected fail-closed).
    std::error_code abs_ec;
    const std::filesystem::path absolute_exe = std::filesystem::absolute(exe, abs_ec);
    spec.command = platform::path_to_utf8(abs_ec ? exe : absolute_exe);
    spec.args = {"--version", "--json"};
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

#ifdef _WIN32
namespace {

// Real writability probe: CREATE_NEW a throwaway file inside `dir`, close and
// remove it. _waccess(..., 2) returns 0 for read-only directories on Windows.
bool dir_is_writable_probe(const std::filesystem::path& dir) {
    const std::filesystem::path probe =
        dir / (L"vibezoo.writecheck." + std::to_wstring(::GetCurrentProcessId()) + L".tmp");
    HANDLE h = ::CreateFileW(platform::path_for_io(probe).c_str(), GENERIC_WRITE, 0, nullptr,
                             CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    ::CloseHandle(h);
    std::error_code ec;
    std::filesystem::remove(probe, ec);
    return true;
}

}  // namespace
#endif

std::filesystem::path resolve_install_target(const std::filesystem::path& requested_bin_dir,
                                             bool create_dirs, std::string* error_out) {
    const std::string kGuidance = "Set VIBEZOO_HOME to a user-owned space-free directory";
    auto fail = [&](std::string message) -> std::filesystem::path {
        if (error_out != nullptr) *error_out = std::move(message);
        return {};
    };
    const std::filesystem::path bin_dir =
        requested_bin_dir.empty() ? default_bin_dir() : requested_bin_dir;
    std::error_code ec;
    if (create_dirs) {
        std::filesystem::create_directories(bin_dir, ec);
        if (ec) {
            return fail("cannot create install directory '" + path_to_utf8(bin_dir) +
                        "': " + ec.message() + "; " + kGuidance);
        }
    }
    const std::filesystem::path target = bin_dir / kExeName;
#ifdef _WIN32
    if (platform::is_cmd_safe_path(target)) {
        if (!create_dirs || dir_is_writable_probe(bin_dir)) return target;
        return fail("install directory '" + path_to_utf8(bin_dir) +
                    "' is not writable; " + kGuidance);
    }
    // cmd.exe-unsafe path: only the CURRENT USER's own 8.3 short-path alias is
    // accepted. Shared machine directories (ProgramData, C:\vibezoo) are never
    // used: another local user could plant a binary there (FIX-064).
    if (const auto short_dir = platform::short_path_name(bin_dir);
        short_dir && !short_dir->empty()) {
        const std::filesystem::path short_path(*short_dir);
        const std::filesystem::path short_target = short_path / kExeName;
        if (platform::is_cmd_safe_path(short_target)) {
            if (!create_dirs || dir_is_writable_probe(short_path)) return short_target;
            return fail("install directory '" + path_to_utf8(short_path) +
                        "' is not writable; " + kGuidance);
        }
    }
    return fail("install target '" + path_to_utf8(target) +
                "' contains characters cmd.exe cannot safely execute and no user-owned 8.3 "
                "short path is available; " + kGuidance);
#else
    (void)target;
    return bin_dir / kExeName;
#endif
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

}  // namespace vibezoo::install
