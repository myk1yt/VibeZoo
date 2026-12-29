#include "ast/workspace_walker.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <iterator>
#include <optional>
#include <set>
#include <sstream>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "ast/ast_engine.hpp"
#include "platform/platform.hpp"
#include "tools/tool_common.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

namespace vibezoo::ast {
namespace {

namespace fs = std::filesystem;

#ifdef _WIN32
constexpr bool kCaseInsensitive = true;
#else
constexpr bool kCaseInsensitive = false;
#endif

inline char ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

std::string lower_ascii(std::string s) {
    for (char& c : s) c = ascii_lower(c);
    return s;
}

#ifdef _WIN32
// `\\?\C:\...` -> `C:\...`, `\\?\UNC\server\share` -> `\\server\share`.
// Traversal uses platform::path_for_io (extended-length prefix for long
// paths), so directory entries come back prefixed; every stored path, key and
// display string must be the plain form.
fs::path plain_path(const fs::path& path) {
    const std::wstring& wide = path.native();
    if (wide.rfind(L"\\\\?\\UNC\\", 0) == 0) return fs::path(L"\\\\" + wide.substr(8));
    if (wide.rfind(L"\\\\?\\", 0) == 0) return fs::path(wide.substr(4));
    return path;
}
#else
fs::path plain_path(const fs::path& path) { return path; }
#endif

std::string to_slash_utf8(const fs::path& path) {
    std::string text = platform::path_to_utf8(path);
    std::replace(text.begin(), text.end(), '\\', '/');
    return text;
}

bool prefix_match(std::string_view full, std::string_view prefix) {
    if (full.size() < prefix.size()) return false;
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        const char a = kCaseInsensitive ? ascii_lower(full[i]) : full[i];
        const char b = kCaseInsensitive ? ascii_lower(prefix[i]) : prefix[i];
        if (a != b) return false;
    }
    return true;
}

// Root-relative forward-slash form: the single convention for display,
// matching and cross-module file keys (tool_code_graph's file_key() derives
// from relative_display() and only normalizes separators again).
std::string relative_slash(const fs::path& root, const fs::path& path) {
    const std::string r = to_slash_utf8(root);
    const std::string p = to_slash_utf8(path);
    if (!r.empty()) {
        std::string_view rr(r);
        while (rr.size() > 1 && rr.back() == '/') rr.remove_suffix(1);
        if (prefix_match(p, rr) && (p.size() == rr.size() || p[rr.size()] == '/')) {
            std::size_t start = rr.size();
            while (start < p.size() && p[start] == '/') ++start;
            return p.substr(start);
        }
    }
    std::error_code ec;
    const fs::path rel = fs::relative(path, root, ec);
    if (!ec && !rel.empty()) return to_slash_utf8(rel);
    return p;
}

// ---------------------------------------------------------------------------
// Linear-time (O(pattern * text)) deterministic glob matcher.
//
// No regular expressions: `std::regex` backtracking turned a hostile
// .gitignore (`*a*a*a*a*a*a*a*a*b`) into catastrophic ReDoS. Tokens:
//   *      one path segment   (never crosses '/')
//   ?      one non-'/' char
//   [..]   character class    (never matches '/')
//   **/    zero or more whole directory segments
//   **     (as a full segment) anything, including '/'
// ---------------------------------------------------------------------------

struct GlobToken {
    enum class Kind : std::uint8_t { kLiteral, kQmark, kClass, kStarSeg, kStarAny, kStarDir };
    Kind kind = Kind::kLiteral;
    char ch = 0;
    std::array<std::uint64_t, 2> class_bits{};
    bool class_negate = false;

    bool class_match(unsigned char c) const {
        if (c == '/') return false;
        const bool in = c < 128 && ((class_bits[c >> 6] >> (c & 63)) & 1u) != 0;
        return class_negate ? !in : in;
    }
};

inline void class_set(std::array<std::uint64_t, 2>& bits, unsigned char c) {
    if (c < 128) bits[c >> 6] |= 1ull << (c & 63);
}

// Compiles `pattern` (forward-slash normalized by the caller). Returns false
// with `error` for malformed input (unterminated character class).
bool compile_glob(std::string_view pattern, std::vector<GlobToken>* out, std::string* error) {
    out->clear();
    out->reserve(pattern.size());
    const std::size_t n = pattern.size();
    for (std::size_t i = 0; i < n;) {
        const char c = pattern[i];
        if (c == '*') {
            std::size_t j = i;
            while (j < n && pattern[j] == '*') ++j;
            const std::size_t count = j - i;
            const bool at_segment_start = i == 0 || pattern[i - 1] == '/';
            if (count >= 2 && at_segment_start && j < n && pattern[j] == '/') {
                out->push_back(GlobToken{GlobToken::Kind::kStarDir});
                i = j + 1;
                continue;
            }
            if (count >= 2 && at_segment_start && j == n) {
                out->push_back(GlobToken{GlobToken::Kind::kStarAny});
                i = j;
                continue;
            }
            if (out->empty() || out->back().kind != GlobToken::Kind::kStarSeg) {
                out->push_back(GlobToken{GlobToken::Kind::kStarSeg});
            }
            i = j;
            continue;
        }
        if (c == '?') {
            out->push_back(GlobToken{GlobToken::Kind::kQmark});
            ++i;
            continue;
        }
        if (c == '[') {
            std::size_t j = i + 1;
            GlobToken token;
            token.kind = GlobToken::Kind::kClass;
            if (j < n && (pattern[j] == '!' || pattern[j] == '^')) {
                token.class_negate = true;
                ++j;
            }
            bool closed = false;
            bool first = true;
            while (j < n) {
                if (pattern[j] == ']' && !first) {
                    closed = true;
                    ++j;
                    break;
                }
                first = false;
                unsigned char lo = static_cast<unsigned char>(pattern[j]);
                if (j + 2 < n && pattern[j + 1] == '-' && pattern[j + 2] != ']') {
                    unsigned char hi = static_cast<unsigned char>(pattern[j + 2]);
                    if (hi < lo) std::swap(lo, hi);
                    for (unsigned k = lo; k <= hi && k < 128; ++k) {
                        class_set(token.class_bits, static_cast<unsigned char>(k));
                    }
                    j += 3;
                } else {
                    class_set(token.class_bits, lo);
                    ++j;
                }
            }
            if (!closed) {
                if (error != nullptr) *error = "unterminated character class";
                return false;
            }
            if (kCaseInsensitive) {
                for (int k = 'a'; k <= 'z'; ++k) {
                    if ((token.class_bits[static_cast<std::size_t>(k) >> 6] >>
                         (static_cast<std::size_t>(k) & 63)) &
                        1u) {
                        class_set(token.class_bits, static_cast<unsigned char>(k - 32));
                    }
                }
                for (int k = 'A'; k <= 'Z'; ++k) {
                    if ((token.class_bits[static_cast<std::size_t>(k) >> 6] >>
                         (static_cast<std::size_t>(k) & 63)) &
                        1u) {
                        class_set(token.class_bits, static_cast<unsigned char>(k + 32));
                    }
                }
            }
            out->push_back(token);
            i = j;
            continue;
        }
        char literal = c;
        if (kCaseInsensitive && literal >= 'A' && literal <= 'Z') {
            literal = static_cast<char>(literal - 'A' + 'a');
        }
        GlobToken token;
        token.kind = GlobToken::Kind::kLiteral;
        token.ch = literal;
        out->push_back(token);
        ++i;
    }
    return true;
}

inline bool char_eq(char a, char b) {
    if (a == b) return true;
    if (!kCaseInsensitive) return false;
    return ascii_lower(a) == ascii_lower(b);
}

// DP matching: row[j] = tokens[i..] matches text[j..]. Time O(P*S), memory
// O(S) in two reused thread-local rows.
bool glob_match(const std::vector<GlobToken>& tokens, std::string_view text) {
    const std::size_t n = text.size();
    thread_local std::vector<unsigned char> row_a;
    thread_local std::vector<unsigned char> row_b;
    row_a.assign(n + 1, 0);
    row_b.assign(n + 1, 0);
    std::vector<unsigned char>* next_row = &row_a;
    std::vector<unsigned char>* cur_row = &row_b;
    (*next_row)[n] = 1;
    for (std::size_t ti = tokens.size(); ti-- > 0;) {
        const GlobToken& token = tokens[ti];
        switch (token.kind) {
            case GlobToken::Kind::kLiteral:
                for (std::size_t j = 0; j < n; ++j) {
                    (*cur_row)[j] = char_eq(text[j], token.ch) ? (*next_row)[j + 1] : 0;
                }
                (*cur_row)[n] = 0;
                break;
            case GlobToken::Kind::kQmark:
                for (std::size_t j = 0; j < n; ++j) {
                    (*cur_row)[j] = text[j] != '/' ? (*next_row)[j + 1] : 0;
                }
                (*cur_row)[n] = 0;
                break;
            case GlobToken::Kind::kClass:
                for (std::size_t j = 0; j < n; ++j) {
                    (*cur_row)[j] =
                        token.class_match(static_cast<unsigned char>(text[j])) ? (*next_row)[j + 1] : 0;
                }
                (*cur_row)[n] = 0;
                break;
            case GlobToken::Kind::kStarSeg:
                (*cur_row)[n] = (*next_row)[n];
                for (std::size_t j = n; j-- > 0;) {
                    (*cur_row)[j] =
                        ((*next_row)[j] || (text[j] != '/' && (*cur_row)[j + 1] != 0)) ? 1 : 0;
                }
                break;
            case GlobToken::Kind::kStarAny:
                (*cur_row)[n] = (*next_row)[n];
                for (std::size_t j = n; j-- > 0;) {
                    (*cur_row)[j] = ((*next_row)[j] || (*cur_row)[j + 1] != 0) ? 1 : 0;
                }
                break;
            case GlobToken::Kind::kStarDir: {
                (*cur_row)[n] = (*next_row)[n];
                unsigned char consume_next = 0;
                for (std::size_t j = n; j-- > 0;) {
                    if (text[j] == '/') {
                        consume_next = ((*next_row)[j + 1] || (*cur_row)[j + 1]) ? 1 : 0;
                    }
                    (*cur_row)[j] = ((*next_row)[j] || consume_next) ? 1 : 0;
                }
                break;
            }
        }
        std::swap(next_row, cur_row);
    }
    return (*next_row)[0] != 0;
}

// ---------------------------------------------------------------------------
// file_patterns
// ---------------------------------------------------------------------------

struct GlobPattern {
    std::vector<GlobToken> tokens;
    bool basename_only = false;  // no '/': matches the basename at any depth
};

std::string_view trim_ws(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
    return text;
}

// Parses the comma/semicolon separated file_patterns string. Fail-closed: a
// non-empty input that yields no usable pattern, or a malformed pattern,
// throws instead of silently matching every file.
std::vector<GlobPattern> compile_file_patterns(std::string_view patterns) {
    std::vector<GlobPattern> compiled;
    if (patterns.empty()) return compiled;
    std::string_view rest(patterns);
    while (!rest.empty()) {
        const auto comma = rest.find(',');
        const auto semi = rest.find(';');
        const auto end = std::min(comma, semi);
        std::string token(trim_ws(rest.substr(0, end)));
        rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);
        if (token.empty()) continue;
        std::replace(token.begin(), token.end(), '\\', '/');
        if (token.rfind("./", 0) == 0) token.erase(0, 2);
        while (token.size() > 1 && token.back() == '/') token.pop_back();
        if (token.empty() || token == "/") continue;
        GlobPattern rule;
        std::string error;
        if (!compile_glob(token, &rule.tokens, &error)) {
            throw mcp::ToolError("invalid file_patterns: '" + token + "' (" + error + ")");
        }
        rule.basename_only = token.find('/') == std::string::npos;
        compiled.push_back(std::move(rule));
    }
    if (compiled.empty()) {
        throw mcp::ToolError("invalid file_patterns: no usable pattern in '" +
                             std::string(patterns) + "'");
    }
    return compiled;
}

bool matches_file_rules(const std::vector<GlobPattern>& rules, const std::string& rel) {
    if (rules.empty()) return true;
    const auto slash = rel.rfind('/');
    const std::string_view base =
        slash == std::string::npos ? std::string_view(rel) : std::string_view(rel).substr(slash + 1);
    for (const GlobPattern& rule : rules) {
        if (rule.basename_only) {
            if (glob_match(rule.tokens, base)) return true;
        } else if (glob_match(rule.tokens, rel)) {
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// .gitignore / ignore-rule engine (Git semantics)
// ---------------------------------------------------------------------------

struct IgnoreRule {
    std::string owner;  // directory owning the rule, root-relative with '/'
    std::vector<GlobToken> tokens;
    bool basename_only = false;  // no internal '/': any depth below owner
    bool dir_only = false;       // trailing '/': directories only
    bool negate = false;         // leading '!'
};

void load_ignore_file(const fs::path& file, const std::string& owner,
                      std::vector<IgnoreRule>& rules) {
    auto text = platform::read_file_text(file, 1024 * 1024);
    if (!text) return;
    std::istringstream lines(*text);
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto first = line.find_first_not_of(" \t");
        if (first == std::string::npos || line[first] == '#') continue;
        line.erase(0, first);
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.pop_back();
        if (line.empty()) continue;
        bool negate = false;
        if (line.front() == '!') {
            negate = true;
            line.erase(0, 1);
        }
        bool dir_only = false;
        while (!line.empty() && line.back() == '/') {
            dir_only = true;
            line.pop_back();
        }
        bool anchored = false;
        if (!line.empty() && line.front() == '/') {
            anchored = true;
            line.erase(0, 1);
        }
        if (line.empty()) continue;
        std::replace(line.begin(), line.end(), '\\', '/');
        const bool internal_slash = line.find('/') != std::string::npos;
        IgnoreRule rule;
        rule.owner = owner;
        rule.dir_only = dir_only;
        rule.negate = negate;
        rule.basename_only = !anchored && !internal_slash;
        if (kCaseInsensitive) line = lower_ascii(std::move(line));
        std::string error;
        if (!compile_glob(line, &rule.tokens, &error)) continue;
        rules.push_back(std::move(rule));
    }
}

void load_ignore_dir(const fs::path& dir, const std::string& owner,
                     std::vector<IgnoreRule>& rules) {
    for (const char* name : {".gitignore", ".rooignore", ".yoloignore"}) {
        load_ignore_file(dir / name, owner, rules);
    }
}

// User-configured excludes: unconditional, highest priority (they are never
// overturned by a later `!` negation in a nested .gitignore).
void add_config_excludes(const std::vector<std::string>& patterns,
                         std::vector<IgnoreRule>& rules) {
    for (std::string line : patterns) {
        const auto first = line.find_first_not_of(" \t");
        if (first == std::string::npos) continue;
        line.erase(0, first);
        while (!line.empty() &&
               (line.back() == '/' || line.back() == ' ' || line.back() == '\t')) {
            line.pop_back();
        }
        if (line.empty()) continue;
        std::replace(line.begin(), line.end(), '\\', '/');
        bool anchored = false;
        if (line.front() == '/') {
            anchored = true;
            line.erase(0, 1);
        }
        if (line.empty()) continue;
        IgnoreRule rule;
        rule.basename_only = !anchored && line.find('/') == std::string::npos;
        if (kCaseInsensitive) line = lower_ascii(std::move(line));
        std::string error;
        if (!compile_glob(line, &rule.tokens, &error)) continue;
        rules.push_back(std::move(rule));
    }
}

bool ignore_rule_matches(const IgnoreRule& rule, const std::string& rel, bool is_dir) {
    if (rule.dir_only && !is_dir) return false;
    std::string_view candidate(rel);
    if (!rule.owner.empty()) {
        if (rel.size() <= rule.owner.size() ||
            rel.compare(0, rule.owner.size(), rule.owner) != 0 ||
            rel[rule.owner.size()] != '/') {
            return false;
        }
        candidate = std::string_view(rel).substr(rule.owner.size() + 1);
    }
    if (candidate.empty()) return false;
    if (rule.basename_only) {
        const auto slash = candidate.rfind('/');
        if (slash != std::string_view::npos) candidate = candidate.substr(slash + 1);
    }
    return glob_match(rule.tokens, candidate);
}

bool is_ignored(const std::string& rel, bool is_dir, const std::vector<IgnoreRule>& rules,
                const std::vector<IgnoreRule>& config) {
    bool result = false;
    for (const IgnoreRule& rule : rules) {
        if (ignore_rule_matches(rule, rel, is_dir)) result = !rule.negate;
    }
    if (result) return true;
    for (const IgnoreRule& rule : config) {
        if (ignore_rule_matches(rule, rel, is_dir)) return true;
    }
    return false;
}

// Hard-coded skips: only obvious vendor/cache directories globally; project
// build output directories (build/dist/out/target/coverage) only directly
// under the root, so `src/target/` source folders stay visible.
bool skipped_dir(std::string_view name_view, const std::string& rel) {
    const std::string name = kCaseInsensitive ? lower_ascii(std::string(name_view))
                                              : std::string(name_view);
    static const std::set<std::string, std::less<>> kGlobalSkip = {
        ".git", "node_modules", "__pycache__", ".venv", "venv", ".next", ".nuxt", ".cache"};
    if (kGlobalSkip.contains(name)) return true;
    if (rel.find('/') == std::string::npos) {
        static const std::set<std::string, std::less<>> kRootOnlySkip = {
            "build", "dist", "out", "target", "coverage"};
        if (kRootOnlySkip.contains(name)) return true;
    }
    return false;
}

#ifdef _WIN32
// Only symlinks and junctions are refused. Cloud placeholders (OneDrive Files
// On-Demand), ProjFS and WOF-compressed entries are regular content.
bool is_skipped_reparse_entry(const fs::path& path) {
    const std::wstring wide = platform::path_for_io(path).wstring();
    const DWORD attrs = ::GetFileAttributesW(wide.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
        return false;
    }
    WIN32_FIND_DATAW data{};
    const HANDLE find = ::FindFirstFileW(wide.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return true;  // unknown tag: fail closed
    ::FindClose(find);
    return is_traversal_reparse_tag(static_cast<std::uint32_t>(data.dwReserved0));
}
#endif

}  // namespace

bool is_traversal_reparse_tag(std::uint32_t tag) noexcept {
    // IO_REPARSE_TAG_MOUNT_POINT (junction) and IO_REPARSE_TAG_SYMLINK.
    return tag == 0xA0000003u || tag == 0xA000000Cu;
}

bool matches_file_patterns(const std::filesystem::path& root, const std::filesystem::path& path,
                           std::string_view patterns) {
    const std::vector<GlobPattern> rules = compile_file_patterns(patterns);
    if (rules.empty()) return true;
    const std::string rel = relative_slash(plain_path(root), plain_path(path));
    return matches_file_rules(rules, rel);
}

std::vector<std::filesystem::path> walk_workspace(const std::filesystem::path& root_in,
                                                  std::string_view file_patterns,
                                                  bool sources_only,
                                                  const std::filesystem::path& only_dir,
                                                  const WalkOptions* options) {
    if (options != nullptr && options->skipped_oversized != nullptr) {
        *options->skipped_oversized = 0;
    }
    // Validate patterns before touching the filesystem (fail closed).
    const std::vector<GlobPattern> file_rules = compile_file_patterns(file_patterns);
    if (root_in.empty()) return {};
    const std::uint64_t max_file_bytes =
        options == nullptr || options->max_file_bytes == 0 ? 8u * 1024u * 1024u
                                                           : options->max_file_bytes;

    // Canonicalize the root once; the traversal below is lexical from there.
    const fs::path root = plain_path(platform::canonical_or_lexical(root_in));
    std::size_t skipped_oversized = 0;

    std::vector<IgnoreRule> ignore_rules;
    load_ignore_dir(root, std::string(), ignore_rules);
    std::vector<IgnoreRule> config_rules;
    if (options != nullptr) add_config_excludes(options->exclude, config_rules);

    fs::path start = root;
    if (!only_dir.empty()) {
        start = plain_path(platform::canonical_or_lexical(only_dir));
        // Load every intermediate .gitignore between root and only_dir so a
        // subtree walk honors rules declared above its start directory.
        const std::string rel_dir = relative_slash(root, start);
        if (!rel_dir.empty() && rel_dir != ".." && rel_dir.rfind("../", 0) != 0) {
            std::string prefix;
            std::size_t pos = 0;
            while (pos < rel_dir.size()) {
                const std::size_t slash = rel_dir.find('/', pos);
                const std::string component =
                    rel_dir.substr(pos, slash == std::string::npos ? std::string::npos : slash - pos);
                if (!component.empty()) {
                    prefix = prefix.empty() ? component : prefix + "/" + component;
                    load_ignore_dir(root / platform::path_from_utf8(prefix), prefix, ignore_rules);
                }
                if (slash == std::string::npos) break;
                pos = slash + 1;
            }
        } else if (rel_dir == ".." || rel_dir.rfind("../", 0) == 0) {
            load_ignore_dir(start, std::string(), ignore_rules);
        }
    }

    std::vector<fs::path> files;
    std::vector<fs::path> pending;
    pending.push_back(start);
    while (!pending.empty()) {
        const fs::path dir = std::move(pending.back());
        pending.pop_back();
        std::error_code ec;
        fs::directory_iterator it(platform::path_for_io(dir),
                                  fs::directory_options::skip_permission_denied, ec);
        const fs::directory_iterator end;
        while (!ec && it != end) {
            const fs::directory_entry entry = *it;
            ec.clear();
            it.increment(ec);
            const fs::path entry_path = plain_path(entry.path());
            const std::string rel = relative_slash(root, entry_path);
            if (rel.empty()) continue;
#ifdef _WIN32
            if (is_skipped_reparse_entry(entry_path)) continue;
#endif
            std::error_code type_ec;
            if (entry.is_symlink(type_ec)) continue;
            type_ec.clear();
            if (entry.is_directory(type_ec)) {
                const std::string name = platform::path_to_utf8(entry_path.filename());
                if (skipped_dir(name, rel)) continue;
                if (is_ignored(rel, true, ignore_rules, config_rules)) continue;
                load_ignore_dir(entry_path, rel, ignore_rules);
                pending.push_back(entry_path);
            } else if (entry.is_regular_file(type_ec)) {
                if (is_ignored(rel, false, ignore_rules, config_rules)) continue;
                if (sources_only && !is_supported_source(entry_path)) continue;
                if (!matches_file_rules(file_rules, rel)) continue;
                std::error_code size_ec;
                std::uintmax_t size = entry.file_size(size_ec);
                if (size_ec) {
                    size_ec.clear();
                    size = fs::file_size(platform::path_for_io(entry_path), size_ec);
                }
                if (size_ec) continue;
                if (size > max_file_bytes) {
                    ++skipped_oversized;
                    continue;
                }
                files.push_back(entry_path);
            }
        }
    }
    std::sort(files.begin(), files.end());

    std::vector<fs::path> valid_files;
    valid_files.reserve(files.size());
    constexpr std::size_t kParallelThreshold = 512;
    constexpr std::size_t kChunk = 64;
    const unsigned hw = std::thread::hardware_concurrency();
    const std::size_t workers =
        std::min<std::size_t>(std::max<unsigned>(1u, hw), 8u);
    auto confine_one = [&root](const fs::path& path) -> std::optional<fs::path> {
        try {
            return tools::confine_to_directory(root, path);
        } catch (const mcp::ToolError&) {
            return std::nullopt;
        }
    };
    if (files.size() < kParallelThreshold || workers <= 1) {
        for (const fs::path& path : files) {
            if (auto confined = confine_one(path)) valid_files.push_back(std::move(*confined));
        }
    } else {
        std::vector<std::vector<fs::path>> slots(workers);
        std::atomic<std::size_t> cursor{0};
        std::vector<std::thread> threads;
        struct ThreadJoinGuard {
            std::vector<std::thread>& threads;
            ~ThreadJoinGuard() {
                for (std::thread& thread : threads) {
                    if (thread.joinable()) thread.join();
                }
            }
        };
        ThreadJoinGuard join_guard{threads};
        threads.reserve(workers);
        for (std::size_t w = 0; w < workers; ++w) {
            threads.emplace_back([&, w] {
                std::vector<fs::path>& out = slots[w];
                for (;;) {
                    const std::size_t begin = cursor.fetch_add(kChunk);
                    if (begin >= files.size()) break;
                    const std::size_t limit = std::min(files.size(), begin + kChunk);
                    for (std::size_t i = begin; i < limit; ++i) {
                        if (auto confined = confine_one(files[i])) {
                            out.push_back(std::move(*confined));
                        }
                    }
                }
            });
        }
        for (std::thread& thread : threads) {
            if (thread.joinable()) thread.join();
        }
        for (std::vector<fs::path>& slot : slots) {
            valid_files.insert(valid_files.end(), std::make_move_iterator(slot.begin()),
                               std::make_move_iterator(slot.end()));
        }
    }
    std::sort(valid_files.begin(), valid_files.end());
    if (options != nullptr && options->skipped_oversized != nullptr) {
        *options->skipped_oversized = skipped_oversized;
    }
    return valid_files;
}

std::string relative_display(const std::filesystem::path& root, const std::filesystem::path& path) {
    const fs::path r = plain_path(root);
    const fs::path p = plain_path(path);
    const std::string slash = relative_slash(r, p);
    if (!slash.empty()) return slash;
    std::string rs = to_slash_utf8(r);
    std::string ps = to_slash_utf8(p);
    while (rs.size() > 1 && rs.back() == '/') rs.pop_back();
    while (ps.size() > 1 && ps.back() == '/') ps.pop_back();
    bool same = rs.size() == ps.size();
    for (std::size_t i = 0; same && i < rs.size(); ++i) {
        same = kCaseInsensitive ? ascii_lower(rs[i]) == ascii_lower(ps[i]) : rs[i] == ps[i];
    }
    if (same) return ".";
    return to_slash_utf8(p);
}

}  // namespace vibezoo::ast
