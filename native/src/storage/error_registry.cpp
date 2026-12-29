// VibeZoo native -- ErrorRegistry implementation.
#include "storage/error_registry.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <vector>

#include "platform/crypto_hash.hpp"
#include "platform/platform.hpp"

namespace vibezoo::storage {

namespace {

constexpr std::size_t kMaxEntries = 100;

// Canonical registry directory: <VIBEZOO_HOME>\.vibezoo-errors when
// VIBEZOO_HOME is non-empty, else <USERPROFILE>\.vibezoo-errors (legacy
// home-level location kept for users without an override).
std::filesystem::path registry_dir() {
    if (const auto v = platform::getenv_utf8("VIBEZOO_HOME"); v && !v->empty()) {
        return platform::path_from_utf8(*v) / L".vibezoo-errors";
    }
    return platform::home_dir() / L".vibezoo-errors";
}

// Keys whose values carry patches, commands, credentials or request payloads;
// recorded values are replaced with a byte-count summary.
bool is_sensitive_key(std::string_view lower_key) {
    static constexpr std::string_view kSensitive[] = {
        "diff", "edits", "commands", "headers", "body",
        "api_key", "token", "password", "secret"};
    for (const std::string_view k : kSensitive) {
        if (lower_key == k) return true;
    }
    return false;
}

std::size_t json_payload_bytes(const ordered_json& v) {
    if (v.is_string()) return v.get_ref<const std::string&>().size();
    if (v.is_null()) return 0;
    return v.dump(-1, ' ', false, ordered_json::error_handler_t::replace).size();
}

// Drops the query string, fragment and userinfo from a URL, keeping only
// scheme + host[:port] + path.
std::string redact_url(std::string_view url) {
    std::string out(url);
    if (const auto cut = out.find_first_of("?#"); cut != std::string::npos) {
        out.erase(cut);
    }
    const auto scheme = out.find("://");
    if (scheme != std::string::npos) {
        const auto auth_start = scheme + 3;
        const auto slash = out.find('/', auth_start);
        const auto auth_end = slash == std::string::npos ? out.size() : slash;
        if (auth_end > auth_start) {
            const auto at = out.rfind('@', auth_end - 1);
            if (at != std::string::npos && at >= auth_start) {
                out.erase(auth_start, at - auth_start + 1);
            }
        }
    }
    return out;
}

std::string json_string_or(const ordered_json& j, const char* key,
                           std::string_view fallback = {}) {
    if (!j.is_object()) return std::string(fallback);
    const auto it = j.find(key);
    if (it != j.end() && it->is_string()) return it->get<std::string>();
    return std::string(fallback);
}

// Replaces the user's home / VIBEZOO_HOME prefix with "~" (text-level
// anonymization). Windows matching is case-insensitive and covers both slash
// forms plus the UTF-8 spelling of the path.
std::string anonymize_text(std::string_view text) {
    std::string out(text);
    std::vector<std::string> prefixes;
    auto add_prefix = [&](const std::string& raw) {
        if (raw.empty()) return;
        std::string utf8 = raw;
#ifdef _WIN32
        const std::wstring wide = platform::utf8_to_utf16(raw);
        utf8 = platform::utf16_to_utf8(wide);
#endif
        auto push_variant = [&](const std::string& p) {
            std::string slash = p;
            std::replace(slash.begin(), slash.end(), '\\', '/');
            std::string back = p;
            std::replace(back.begin(), back.end(), '/', '\\');
            for (const std::string& v : {p, slash, back}) {
                if (!v.empty()) prefixes.push_back(v);
            }
        };
        const std::size_t before = prefixes.size();
        push_variant(utf8);
        push_variant(raw);
        for (std::size_t i = before; i < prefixes.size(); ++i) {
            std::string& v = prefixes[i];
            // Drop a trailing separator, but never turn a drive root "C:\"
            // into the drive-relative "C:".
            while (v.size() > 3 && (v.back() == '\\' || v.back() == '/')) v.pop_back();
        }
    };
#ifdef _WIN32
    add_prefix(platform::utf16_to_utf8(platform::home_dir().wstring()));
    add_prefix(platform::utf16_to_utf8(platform::vibezoo_home().wstring()));
#else
    add_prefix(platform::path_to_utf8(platform::home_dir()));
    add_prefix(platform::path_to_utf8(platform::vibezoo_home()));
#endif
    // Longest prefixes first so ~/.vibezoo is not shadowed by ~.
    std::sort(prefixes.begin(), prefixes.end(),
              [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
    prefixes.erase(std::unique(prefixes.begin(), prefixes.end()), prefixes.end());
    for (const std::string& prefix : prefixes) {
        if (prefix.empty()) continue;
        std::size_t pos = 0;
        while (pos < out.size()) {
#ifdef _WIN32
            const auto it = std::search(out.begin() + static_cast<std::ptrdiff_t>(pos), out.end(),
                                        prefix.begin(), prefix.end(), [](char a, char b) {
                                            return std::tolower(static_cast<unsigned char>(a)) ==
                                                   std::tolower(static_cast<unsigned char>(b));
                                        });
            if (it == out.end()) break;
            pos = static_cast<std::size_t>(it - out.begin());
#else
            pos = out.find(prefix, pos);
            if (pos == std::string::npos) break;
#endif
            out.replace(pos, prefix.size(), "~");
            pos += 1;
        }
    }
    return out;
}

// Recursively anonymizes every string value (keys stay as-is). Sensitive keys
// are reduced to a byte-count summary; url values keep scheme+host+path only.
ordered_json anonymize_json(const ordered_json& j) {
    if (j.is_string()) return ordered_json(anonymize_text(j.get_ref<const std::string&>()));
    if (j.is_array()) {
        ordered_json out = ordered_json::array();
        for (const auto& item : j) out.push_back(anonymize_json(item));
        return out;
    }
    if (j.is_object()) {
        ordered_json out = ordered_json::object();
        for (auto it = j.begin(); it != j.end(); ++it) {
            const std::string key = it.key();
            std::string lower = key;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            if (is_sensitive_key(lower)) {
                out[key] = "[redacted: " + std::to_string(json_payload_bytes(it.value())) +
                           " bytes]";
                continue;
            }
            if (lower == "url" && it.value().is_string()) {
                out[key] =
                    anonymize_text(redact_url(it.value().get_ref<const std::string&>()));
                continue;
            }
            out[key] = anonymize_json(it.value());
        }
        return out;
    }
    return j;
}

// Tolerant read: missing/corrupt/partial -> empty array. A registry larger
// than the 4 MiB cap is rotated to .bak instead of silently discarding the
// history on the next write.
ordered_json read_registry_array(const std::filesystem::path& path) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (!ec && size > 4u * 1024u * 1024u) {
        const auto bak = platform::path_from_utf8(platform::path_to_utf8(path) + ".bak");
        std::error_code rot_ec;
        std::filesystem::remove(bak, rot_ec);
        std::filesystem::rename(path, bak, rot_ec);
        if (!rot_ec) {
            std::fprintf(stderr, "[INFO] error registry exceeded 4 MiB; rotated to %s\n",
                         platform::path_to_utf8(bak).c_str());
        }
        return ordered_json::array();
    }
    const auto text = platform::read_file_text(path, 4 * 1024 * 1024);
    if (!text) return ordered_json::array();
    try {
        ordered_json j = ordered_json::parse(*text, nullptr, false);
        if (j.is_discarded() || !j.is_array()) return ordered_json::array();
        return j;
    } catch (...) {
        return ordered_json::array();
    }
}

bool write_registry(const std::filesystem::path& path, const ordered_json& entries) {
    return platform::atomic_write_text(
        path, entries.dump(-1, ' ', false, ordered_json::error_handler_t::replace));
}

}  // namespace

ErrorRegistry& ErrorRegistry::instance() {
    static ErrorRegistry registry;
    return registry;
}

std::filesystem::path ErrorRegistry::registry_path() const {
    return registry_dir() / L"registry.json";
}

std::string ErrorRegistry::record(const std::string& tool, const ordered_json& args,
                                  std::string_view exception_type,
                                  std::string_view exception_message, std::string_view file_line,
                                  std::string_view traceback) {
    const auto path = registry_path();
    {
        std::error_code dir_ec;
        std::filesystem::create_directories(path.parent_path(), dir_ec);
    }
    const auto lock_path = platform::path_from_utf8(platform::path_to_utf8(path) + ".lock");
    // Never write unlocked: a timeout would lose concurrent entries. Retry
    // acquisition three times, then fail the record with an [INFO] note.
    std::optional<platform::FileLock> lock;
    for (int attempt = 0; attempt < 3; ++attempt) {
        lock.emplace(lock_path, 500);
        if (lock->acquired()) break;
        lock.reset();
    }
    if (!lock || !lock->acquired()) {
        std::fprintf(stderr, "[INFO] error registry lock timeout; record dropped\n");
        return {};
    }

    ordered_json entries = read_registry_array(path);

    ordered_json entry = ordered_json::object();
    entry["id"] = crypto::random_hex8();
    entry["timestamp"] = platform::now_epoch_ms();
    entry["tool"] = anonymize_text(tool);
    entry["parameters"] = anonymize_json(args.is_object() ? args : ordered_json::object());
    entry["exception_type"] = anonymize_text(exception_type);
    entry["exception_message"] = anonymize_text(exception_message);
    entry["traceback"] = anonymize_text(traceback);
    entry["file_line"] = anonymize_text(file_line);
    entry["auto_fix_attempted"] = false;
    entry["auto_fix_success"] = nullptr;  // bool | null

    ordered_json updated = ordered_json::array();
    updated.push_back(entry);  // newest-first
    std::size_t kept = 1;
    for (const auto& e : entries) {
        if (kept >= kMaxEntries) break;
        updated.push_back(e);
        ++kept;
    }

    write_registry(path, updated);
    return entry["id"].get<std::string>();
}

bool ErrorRegistry::mark_auto_fix(const std::string& entry_id, bool success) {
    const auto path = registry_path();
    {
        std::error_code dir_ec;
        std::filesystem::create_directories(path.parent_path(), dir_ec);
    }
    const auto lock_path = platform::path_from_utf8(platform::path_to_utf8(path) + ".lock");
    std::optional<platform::FileLock> lock;
    for (int attempt = 0; attempt < 3; ++attempt) {
        lock.emplace(lock_path, 500);
        if (lock->acquired()) break;
        lock.reset();
    }
    if (!lock || !lock->acquired()) {
        std::fprintf(stderr, "[INFO] error registry lock timeout; mark_auto_fix dropped\n");
        return false;
    }

    ordered_json entries = read_registry_array(path);
    bool found = false;
    for (auto& e : entries) {
        if (e.is_object() && json_string_or(e, "id") == entry_id) {
            e["auto_fix_attempted"] = true;
            e["auto_fix_success"] = success;
            found = true;
        }
    }
    if (!found) return false;
    return write_registry(path, entries);
}

}  // namespace vibezoo::storage
