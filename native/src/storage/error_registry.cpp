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

// Canonical registry directory: <vibezoo_home>/.vibezoo-errors where
// vibezoo_home() uses non-empty VIBEZOO_HOME, else <USERPROFILE>/.vibezoo.
std::filesystem::path registry_dir() {
    return platform::vibezoo_home() / L".vibezoo-errors";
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

// Linear-time scrubber for URLs (strips userinfo, query, fragment) and common
// secret/token formats inside free-form exception messages and tracebacks.
std::string scrub_secrets_and_urls(std::string_view text) {
    auto ascii_lower = [](char c) -> char {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
    };
    auto starts_with_ci = [&](std::size_t pos, std::string_view prefix) -> bool {
        if (pos + prefix.size() > text.size()) return false;
        for (std::size_t k = 0; k < prefix.size(); ++k) {
            if (ascii_lower(text[pos + k]) != ascii_lower(prefix[k])) return false;
        }
        return true;
    };
    auto is_ident = [](char c) -> bool {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
    };
    auto is_token_char = [](char c) -> bool {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '-' ||
               c == '.' || c == '~' || c == '+' || c == '/' || c == '=';
    };
    auto is_url_end = [](char c) -> bool {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '"' || c == '\'' ||
               c == '<' || c == '>' || c == ')' || c == ']' || c == '}' || c == ',' || c == ';';
    };
    auto left_boundary = [&](std::size_t pos) -> bool {
        return pos == 0 || (!is_ident(text[pos - 1]) && text[pos - 1] != '-');
    };

    std::string out;
    out.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        // 1. http:// or https:// URLs -> strip userinfo, ?query, #fragment
        if (starts_with_ci(i, "http://") || starts_with_ci(i, "https://")) {
            std::size_t end = i;
            while (end < text.size() && !is_url_end(text[end])) ++end;
            out += redact_url(text.substr(i, end - i));
            i = end;
            continue;
        }
        // 2. Bearer <token>
        if (left_boundary(i) && starts_with_ci(i, "bearer")) {
            std::size_t j = i + 6u;
            if (j < text.size() && (text[j] == ' ' || text[j] == '\t')) {
                while (j < text.size() && (text[j] == ' ' || text[j] == '\t')) ++j;
                std::size_t end = j;
                while (end < text.size() && is_token_char(text[end])) ++end;
                if (end > j) {
                    out.append(text.substr(i, j - i));
                    out += "[redacted]";
                    i = end;
                    continue;
                }
            }
        }
        // 3. Common provider secret prefixes
        if (left_boundary(i)) {
            struct PrefixRule {
                std::string_view prefix;
                std::size_t min_tail;
                bool uppercase_alnum_only;
            };
            static constexpr PrefixRule kRules[] = {
                {"github_pat_", 8u, false},
                {"ghp_", 8u, false},
                {"AKIA", 12u, true},
                {"AIza", 16u, false},
                {"sk-", 8u, false},
                {"xox", 10u, false},
            };
            bool matched = false;
            for (const PrefixRule& rule : kRules) {
                if (i + rule.prefix.size() > text.size()) continue;
                if (text.compare(i, rule.prefix.size(), rule.prefix) != 0) continue;
                std::size_t end = i + rule.prefix.size();
                if (rule.prefix == "xox") {
                    if (end + 1u >= text.size() || text[end] < 'a' || text[end] > 'z' ||
                        text[end + 1u] != '-') {
                        continue;
                    }
                    end += 2u;
                }
                const std::size_t tail_start = end;
                while (end < text.size()) {
                    const char c = text[end];
                    const bool ok = rule.uppercase_alnum_only
                                        ? ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
                                        : (std::isalnum(static_cast<unsigned char>(c)) != 0 ||
                                           c == '_' || c == '-');
                    if (!ok) break;
                    ++end;
                }
                if (end - tail_start >= rule.min_tail) {
                    out += "[redacted]";
                    i = end;
                    matched = true;
                    break;
                }
            }
            if (matched) continue;
        }
        out.push_back(text[i]);
        ++i;
    }
    return out;
}

// Iteratively anonymizes every string value (keys stay as-is) using an
// explicit stack so deeply nested JSON frames cannot overflow the call stack.
// Sensitive keys are reduced to a byte-count summary; url values keep
// scheme+host+path only; depths beyond 1024 are replaced with "[depth_limit]".
ordered_json anonymize_json(const ordered_json& root) {
    constexpr std::size_t kMaxDepth = 1024u;
    if (!root.is_structured()) {
        if (root.is_string()) {
            return ordered_json(anonymize_text(root.get_ref<const std::string&>()));
        }
        return root;
    }

    struct Frame {
        const ordered_json* src = nullptr;
        ordered_json* dst = nullptr;
        std::size_t depth = 0;
        std::size_t index = 0;
        ordered_json::const_iterator obj_it{};
        bool is_object = false;
    };

    ordered_json result = root.is_object() ? ordered_json::object() : ordered_json::array();
    std::vector<Frame> stack;
    stack.push_back(Frame{&root, &result, 0u, 0u, root.begin(), root.is_object()});

    while (!stack.empty()) {
        Frame& frame = stack.back();
        if (frame.is_object) {
            if (frame.obj_it == frame.src->end()) {
                stack.pop_back();
                continue;
            }
            const std::string key = frame.obj_it.key();
            const ordered_json& val = frame.obj_it.value();
            const std::size_t next_depth = frame.depth + 1u;
            ++frame.obj_it;

            std::string lower = key;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            if (is_sensitive_key(lower)) {
                (*frame.dst)[key] =
                    "[redacted: " + std::to_string(json_payload_bytes(val)) + " bytes]";
                continue;
            }
            if (lower == "url" && val.is_string()) {
                (*frame.dst)[key] =
                    anonymize_text(redact_url(val.get_ref<const std::string&>()));
                continue;
            }
            if (val.is_string()) {
                (*frame.dst)[key] = anonymize_text(val.get_ref<const std::string&>());
                continue;
            }
            if (val.is_structured()) {
                if (next_depth > kMaxDepth) {
                    (*frame.dst)[key] = "[depth_limit]";
                    continue;
                }
                (*frame.dst)[key] =
                    val.is_object() ? ordered_json::object() : ordered_json::array();
                ordered_json* child_dst = &((*frame.dst)[key]);
                stack.push_back(Frame{&val, child_dst, next_depth, 0u, val.begin(),
                                      val.is_object()});
                continue;
            }
            (*frame.dst)[key] = val;
        } else {
            if (frame.index >= frame.src->size()) {
                stack.pop_back();
                continue;
            }
            const ordered_json& val = (*frame.src)[frame.index++];
            const std::size_t next_depth = frame.depth + 1u;
            if (val.is_string()) {
                frame.dst->push_back(anonymize_text(val.get_ref<const std::string&>()));
                continue;
            }
            if (val.is_structured()) {
                if (next_depth > kMaxDepth) {
                    frame.dst->push_back("[depth_limit]");
                    continue;
                }
                frame.dst->push_back(
                    val.is_object() ? ordered_json::object() : ordered_json::array());
                ordered_json* child_dst = &(frame.dst->back());
                stack.push_back(Frame{&val, child_dst, next_depth, 0u, val.begin(),
                                      val.is_object()});
                continue;
            }
            frame.dst->push_back(val);
        }
    }
    return result;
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
    entry["exception_message"] = anonymize_text(scrub_secrets_and_urls(exception_message));
    entry["traceback"] = anonymize_text(scrub_secrets_and_urls(traceback));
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
