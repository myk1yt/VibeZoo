#include "tools/tool_audit.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "ast/ast_engine.hpp"
#include "ast/workspace_walker.hpp"
#include "mcp/tool_schemas.hpp"
#include "platform/platform.hpp"
#include "platform/process.hpp"
#include "settings.hpp"
#include "tools/tool_common.hpp"

namespace vibezoo::tools {
namespace {

using mcp::ToolError;
namespace fs = std::filesystem;

struct Finding {
    std::string severity;
    std::size_t line = 0;
    std::string message;
};

std::string arg_string(const mcp::json& args, const char* key, std::string fallback = {}) {
    const auto it = args.find(key);
    if (it == args.end() || it->is_null()) return fallback;
    if (!it->is_string()) throw ToolError(std::string(key) + " must be a string");
    return it->get<std::string>();
}

bool arg_bool(const mcp::json& args, const char* key, bool fallback) {
    const auto it = args.find(key);
    if (it == args.end() || it->is_null()) return fallback;
    if (!it->is_boolean()) throw ToolError(std::string(key) + " must be a boolean");
    return it->get<bool>();
}

double entropy(std::string_view token) {
    if (token.empty()) return 0.0;
    std::array<std::size_t, 128> counts{};
    for (unsigned char c : token) {
        if (c < counts.size()) ++counts[c];
    }
    double result = 0.0;
    for (auto count : counts) {
        if (!count) continue;
        const double p = static_cast<double>(count) / static_cast<double>(token.size());
        result -= p * std::log2(p);
    }
    return result;
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool is_hex_token(std::string_view token) {
    if (token.empty()) return false;
    return std::all_of(token.begin(), token.end(),
                       [](unsigned char c) { return std::isxdigit(c) != 0; });
}

bool ascii_iequals(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) return false;
    for (std::size_t i = 0; i < left.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(left[i])) !=
            std::tolower(static_cast<unsigned char>(right[i]))) {
            return false;
        }
    }
    return true;
}

bool ascii_icontains(std::string_view haystack, std::string_view needle_lower) {
    if (needle_lower.empty()) return true;
    if (haystack.size() < needle_lower.size()) return false;
    for (std::size_t i = 0; i + needle_lower.size() <= haystack.size(); ++i) {
        bool match = true;
        for (std::size_t j = 0; j < needle_lower.size(); ++j) {
            if (std::tolower(static_cast<unsigned char>(haystack[i + j])) != needle_lower[j]) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

bool is_uuid_token(std::string_view token) {
    if (token.size() != 36) return false;
    for (std::size_t i = 0; i < token.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (token[i] != '-') return false;
        } else if (!std::isxdigit(static_cast<unsigned char>(token[i]))) {
            return false;
        }
    }
    return true;
}

// Non-secret literals that show up in config/code examples: undefined/null/
// booleans, YOUR_* templates, <...> angle placeholders, *** masks, "example",
// "changeme", and single-character runs like "xxxxxxxx".
bool is_placeholder_value(std::string_view token) {
    if (token.empty()) return true;
    if (ascii_iequals(token, "undefined") || ascii_iequals(token, "null") ||
        ascii_iequals(token, "true") || ascii_iequals(token, "false") ||
        ascii_iequals(token, "none")) {
        return true;
    }
    if (token.size() >= 5 && ascii_iequals(token.substr(0, 5), "your_")) return true;
    static constexpr std::string_view markers[] = {
        "example", "changeme", "change_me", "placeholder", "***",
        "<",       ">",        "http://",   "https://"};
    for (const auto marker : markers) {
        if (ascii_icontains(token, marker)) return true;
    }
    return std::all_of(token.begin(), token.end(),
                       [&](char c) { return c == token.front(); });
}

// Base64-looking strings whose only non-alphanumerics are path separators are
// import/module paths ("components/AuthenticationProvider/index"), not secrets.
bool looks_like_path(std::string_view token) {
    if (token.find('/') == std::string_view::npos && token.find('\\') == std::string_view::npos) {
        return false;
    }
    for (char c : token) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (!(std::isalnum(uc) || c == '/' || c == '\\' || c == '.' || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

// Letters/underscore-only tokens with two or more lower->upper transitions are
// PascalCase/camelCase identifiers, not random secrets.
bool looks_like_identifier(std::string_view token) {
    if (token.empty()) return false;
    std::size_t transitions = 0;
    for (std::size_t i = 0; i < token.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(token[i]);
        if (std::isdigit(c)) return false;
        if (!(std::isalnum(c) || c == '_')) return false;
        if (i > 0 && std::islower(static_cast<unsigned char>(token[i - 1])) && std::isupper(c)) {
            ++transitions;
        }
    }
    return transitions >= 2;
}

constexpr std::string_view kCredentialKeywords[] = {
    "api_key",     "api-key",      "apikey",       "secret",
    "token",       "password",     "passwd",       "credential",
    "access_key",  "access-key",   "accesskey",    "private_key",
    "private-key", "privatekey",   "authorization", "client_secret"};

bool in_credential_context(std::string_view line_lower) {
    for (const auto key : kCredentialKeywords) {
        if (line_lower.find(key) != std::string_view::npos) return true;
    }
    return false;
}

// True when the token is immediately preceded by a digest label
// (`sha256:"..."`, `integrity: "..."`, `sha512-...`). Only the adjacent token
// is exempted, never the whole line.
bool preceded_by_digest_label(std::string_view chunk, std::size_t token_start) {
    const std::size_t begin = token_start > 48 ? token_start - 48 : 0;
    std::string window = lower(std::string(chunk.substr(begin, token_start - begin)));
    while (!window.empty() && (window.back() == ' ' || window.back() == '\t' ||
                               window.back() == '"' || window.back() == '\'')) {
        window.pop_back();
    }
    static constexpr std::string_view labels[] = {
        "sha256:", "sha256=", "sha256-", "sha512:", "sha512-",
        "sha384:", "sha384-", "sha1:",   "md5:",    "integrity:", "integrity="};
    for (const auto label : labels) {
        if (window.ends_with(label)) return true;
    }
    return false;
}

bool credential_literal_is_secret(std::string_view token) {
    if (token.size() < 8) return false;
    if (is_placeholder_value(token)) return false;
    if (looks_like_path(token)) return false;
    if (looks_like_identifier(token)) return false;
    return true;
}

struct SecretRule {
    std::string label;
    std::regex pattern;
    enum class Kind { kPlain, kOpenAiKey } kind = Kind::kPlain;
    // Cheap literal prefilter: the regex only runs when the chunk contains at
    // least one of these strings.
    std::vector<std::string> required_any;
    bool case_insensitive = false;
};

std::vector<SecretRule> builtin_secret_rules() {
    std::vector<SecretRule> rules;
    const auto add = [&rules](std::string label, const char* pattern,
                              std::vector<std::string> required_any,
                              SecretRule::Kind kind = SecretRule::Kind::kPlain,
                              bool case_insensitive = false) {
        const auto flags = case_insensitive
                               ? (std::regex::ECMAScript | std::regex::icase)
                               : std::regex::ECMAScript;
        rules.push_back(SecretRule{std::move(label), std::regex(pattern, flags), kind,
                                   std::move(required_any), case_insensitive});
    };
    add("AWS access key", R"((?:AKIA|ASIA)[0-9A-Z]{16})", {"AKIA", "ASIA"});
    add("GitHub fine-grained token", R"(github_pat_[A-Za-z0-9_]{22,})", {"github_pat_"});
    add("AWS secret access key",
        R"((?:aws_secret_access_key|aws_session_token)["']?\s*[:=]\s*["']?[A-Za-z0-9/+=]{40})",
        {"aws_secret_access_key", "aws_session_token"}, SecretRule::Kind::kPlain, true);
    add("GitHub token", R"(gh[pousr]_[A-Za-z0-9]{36})", {"gh"});
    add("Anthropic key", R"(\bsk-ant-[A-Za-z0-9_-]{20,})", {"sk-ant-"});
    add("OpenAI key", R"(\bsk-[A-Za-z0-9_-]{20,})", {"sk-"}, SecretRule::Kind::kOpenAiKey);
    add("Stripe key", R"(sk_(?:live|test)_[0-9A-Za-z]{20,})", {"sk_live_", "sk_test_"});
    add("Slack token", R"(xox[baprs]-[0-9A-Za-z-]{10,})", {"xox"});
    add("Google API key", R"(AIza[0-9A-Za-z_-]{35})", {"AIza"});
    add("JWT", R"(eyJ[A-Za-z0-9_-]{8,}\.[A-Za-z0-9_-]{8,}\.[A-Za-z0-9_-]{8,})", {"eyJ"});
    add("PEM private key",
        R"(-----BEGIN (?:RSA |EC |OPENSSH |DSA |ENCRYPTED )?PRIVATE KEY-----)",
        {"PRIVATE KEY-----"});
    return rules;
}

// Linear scan for `scheme://user:password@host` credential URIs (replaces a
// std::regex alternation whose MSVC backtracking was quadratic on long lines).
bool chunk_has_db_uri_credentials(std::string_view chunk) {
    static constexpr std::string_view schemes[] = {"postgres", "postgresql", "mysql",
                                                   "mongodb",  "mongodb+srv", "redis",
                                                   "amqp"};
    std::size_t pos = 0;
    while ((pos = chunk.find("://", pos)) != std::string_view::npos) {
        std::size_t begin = pos;
        while (begin > 0) {
            const unsigned char c = static_cast<unsigned char>(chunk[begin - 1]);
            if (!(std::isalnum(c) || c == '+' || c == '-' || c == '.')) break;
            --begin;
        }
        std::string scheme = lower(std::string(chunk.substr(begin, pos - begin)));
        bool known = false;
        for (const auto candidate : schemes) {
            if (scheme == candidate) {
                known = true;
                break;
            }
        }
        if (known) {
            std::size_t user_end = pos + 3;
            while (user_end < chunk.size()) {
                const unsigned char c = static_cast<unsigned char>(chunk[user_end]);
                if (c == '/' || c == ':' || c == '@' || std::isspace(c)) break;
                ++user_end;
            }
            if (user_end > pos + 3 && user_end < chunk.size() && chunk[user_end] == ':') {
                std::size_t pass_end = user_end + 1;
                while (pass_end < chunk.size()) {
                    const unsigned char c = static_cast<unsigned char>(chunk[pass_end]);
                    if (c == '/' || c == '@' || std::isspace(c)) break;
                    ++pass_end;
                }
                if (pass_end > user_end + 1 && pass_end < chunk.size() &&
                    chunk[pass_end] == '@') {
                    return true;
                }
            }
        }
        pos += 3;
    }
    return false;
}

bool chunk_has_credential_keyword(std::string_view chunk_lower) {
    for (const auto keyword : kCredentialKeywords) {
        if (chunk_lower.find(keyword) != std::string_view::npos) return true;
    }
    return false;
}

using UserRuleList = std::vector<std::pair<std::string, std::regex>>;

// User secret_patterns are recompiled whenever the configured pattern list
// changes instead of being frozen for the process lifetime. `(?i)` selects
// case-insensitive matching; every other pattern stays case-sensitive.
std::shared_ptr<const UserRuleList> user_secret_rules() {
    const auto patterns = settings::instance().audit.secret_patterns;
    std::uint64_t hash = 1469598103934665603ull;
    for (const auto& pattern : patterns) {
        for (unsigned char c : pattern) {
            hash ^= c;
            hash *= 1099511628211ull;
        }
        hash ^= 0xffu;
        hash *= 1099511628211ull;
    }
    static std::mutex mutex;
    static std::uint64_t cached_hash = 0;
    static bool has_cache = false;
    static std::shared_ptr<const UserRuleList> cached;
    std::lock_guard<std::mutex> lock(mutex);
    if (has_cache && hash == cached_hash) return cached;
    auto compiled = std::make_shared<UserRuleList>();
    for (std::size_t i = 0; i < patterns.size(); ++i) {
        const std::string& raw = patterns[i];
        const bool icase = raw.starts_with("(?i)");
        const std::string body = icase ? raw.substr(4) : raw;
        try {
            compiled->emplace_back("User secret pattern " + std::to_string(i + 1),
                                   icase ? std::regex(body, std::regex::icase)
                                         : std::regex(body));
        } catch (const std::regex_error&) {
        }
    }
    cached = std::move(compiled);
    cached_hash = hash;
    has_cache = true;
    return cached;
}

std::vector<Finding> scan_secrets(const std::string& text) {
    static const std::vector<SecretRule> rules = builtin_secret_rules();
    const auto user_rules = *user_secret_rules();
    const double base_threshold = settings::instance().audit.entropy_threshold;
    constexpr std::size_t kChunkSize = 8192;
    constexpr std::size_t kChunkOverlap = 256;
    const auto is_token_char = [](unsigned char c) {
        return std::isalnum(c) || c == '+' || c == '/' || c == '=' || c == '_' || c == '-';
    };
    std::vector<Finding> findings;
    std::set<std::pair<std::size_t, std::string>> seen;
    std::set<std::pair<std::size_t, std::string>> entropy_seen;

    std::size_t start = 0;
    std::size_t number = 1;
    while (start <= text.size()) {
        const auto end = text.find('\n', start);
        std::string line = text.substr(start, end == std::string::npos ? end : end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) {
            const std::string context = lower(line);
            const bool credential_context = in_credential_context(context);
            for (std::size_t offset = 0; offset < line.size();) {
                const std::size_t len = std::min(kChunkSize, line.size() - offset);
                const std::string_view chunk(line.data() + offset, len);
                const std::string_view chunk_lower(context.data() + offset, len);
                const bool credential_keyword = chunk_has_credential_keyword(chunk_lower);
                const auto add_finding = [&](const std::string& label) {
                    if (seen.emplace(number, label).second) {
                        findings.push_back({"high", number, "Secret detected: " + label});
                    }
                };
                const auto consider_entropy = [&](std::string_view token, std::size_t token_start) {
                    if (token.size() < 20 || token.size() > 128) return;
                    if (is_uuid_token(token) || is_placeholder_value(token) ||
                        looks_like_path(token) || looks_like_identifier(token)) {
                        return;
                    }
                    const bool hex = token.size() >= 32 && is_hex_token(token);
                    if (hex && preceded_by_digest_label(chunk, token_start)) return;
                    double threshold = base_threshold;
                    if (hex && credential_context) threshold = std::min(threshold, 3.4);
                    const double score = entropy(token);
                    if (score >= threshold &&
                        entropy_seen.emplace(number, std::string(token)).second) {
                        findings.push_back({"high", number,
                                            "High-entropy secret candidate (H=" +
                                                std::to_string(score).substr(0, 4) + ")"});
                    }
                };

                if (chunk.find("://") != std::string_view::npos &&
                    chunk_has_db_uri_credentials(chunk)) {
                    add_finding("Database URI with credentials");
                }
                for (const auto& rule : rules) {
                    if (seen.contains({number, rule.label})) continue;
                    bool needed = false;
                    const std::string_view haystack = rule.case_insensitive ? chunk_lower : chunk;
                    for (const auto& literal : rule.required_any) {
                        if (haystack.find(literal) != std::string_view::npos) {
                            needed = true;
                            break;
                        }
                    }
                    if (!needed) continue;
                    try {
                        for (std::cregex_iterator it(chunk.data(),
                                                     chunk.data() + chunk.size(), rule.pattern),
                             finish;
                             it != finish; ++it) {
                            if (rule.kind == SecretRule::Kind::kOpenAiKey &&
                                it->str(0).starts_with("sk-ant-")) {
                                continue;
                            }
                            add_finding(rule.label);
                            break;
                        }
                    } catch (const std::regex_error&) {
                    }
                }
                for (const auto& [label, pattern] : user_rules) {
                    if (seen.contains({number, label})) continue;
                    try {
                        if (std::regex_search(chunk.data(), chunk.data() + chunk.size(), pattern)) {
                            add_finding(label);
                        }
                    } catch (const std::regex_error&) {
                    }
                }
                if (credential_keyword) {
                    for (const auto keyword : kCredentialKeywords) {
                        std::size_t search_from = 0;
                        while (true) {
                            const std::size_t pos = chunk_lower.find(keyword, search_from);
                            if (pos == std::string_view::npos) break;
                            search_from = pos + keyword.size();
                            std::size_t i = pos + keyword.size();
                            // Skip trailing key identifier chars (e.g. "api_key_live", "db.password").
                            std::size_t suffix_skipped = 0;
                            while (i < len && suffix_skipped < 32) {
                                const unsigned char kc = static_cast<unsigned char>(chunk[i]);
                                if (!(std::isalnum(kc) || kc == '_' || kc == '.' || kc == '-')) {
                                    break;
                                }
                                ++i;
                                ++suffix_skipped;
                            }
                            // Skip optional closing quote for JSON / dict keys (e.g. "api_key":).
                            if (i < len && (chunk[i] == '"' || chunk[i] == '\'')) {
                                ++i;
                            }
                            while (i < len &&
                                   (chunk[i] == ' ' || chunk[i] == '\t')) {
                                ++i;
                            }
                            if (i >= len || (chunk[i] != ':' && chunk[i] != '=')) continue;
                            ++i;
                            while (i < len &&
                                   std::isspace(static_cast<unsigned char>(chunk[i]))) {
                                ++i;
                            }
                            if (i >= len) continue;
                            // Unquoted assignment: high-entropy candidate only.
                            std::size_t token_end = i;
                            while (token_end < len &&
                                   is_token_char(static_cast<unsigned char>(chunk[token_end]))) {
                                ++token_end;
                            }
                            if (token_end - i >= 20) {
                                const std::size_t token_len =
                                    std::min<std::size_t>(token_end - i, 128);
                                consider_entropy(chunk.substr(i, token_len), i);
                            }
                            // Quoted literal: `token: "..."` credential assignment.
                            const char quote = chunk[i];
                            if (quote != '"' && quote != '\'') continue;
                            const std::size_t quote_start = i + 1;
                            std::size_t quote_end = quote_start;
                            while (quote_end < len) {
                                const char c = chunk[quote_end];
                                if (c == '"' || c == '\'' || c == '\r' || c == '\n') break;
                                ++quote_end;
                            }
                            if (quote_end >= len || chunk[quote_end] != quote) continue;
                            const std::string_view literal =
                                chunk.substr(quote_start, quote_end - quote_start);
                            if (credential_literal_is_secret(literal)) {
                                add_finding("credential assignment");
                            }
                        }
                    }
                }
                // Generic high-entropy quoted scan (linear, no regex).
                for (std::size_t i = 0; i + 1 < len; ++i) {
                    const char quote = chunk[i];
                    if (quote != '"' && quote != '\'') continue;
                    std::size_t j = i + 1;
                    bool valid = true;
                    while (j < len) {
                        const unsigned char c = static_cast<unsigned char>(chunk[j]);
                        if (c == '"' || c == '\'') break;
                        if (!is_token_char(c) || j - i > 128) {
                            valid = false;
                            break;
                        }
                        ++j;
                    }
                    if (!valid || j >= len || chunk[j] != quote) continue;
                    const std::size_t token_len = j - i - 1;
                    if (token_len >= 20 && token_len <= 128) {
                        consider_entropy(chunk.substr(i + 1, token_len), i + 1);
                        i = j;
                    }
                }
                if (offset + len >= line.size()) break;
                offset += kChunkSize - kChunkOverlap;
            }
        }
        if (end == std::string::npos) break;
        start = end + 1;
        ++number;
    }
    return findings;
}

std::string normalize_for_audit(std::string text) {
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    return text;
}

struct FunctionMetric {
    ast::FunctionInfo info;
    std::size_t complexity = 1;
    std::size_t cognitive = 0;
    std::string scope;
};

bool is_nesting_type(std::string_view type) {
    static constexpr std::string_view kNestingTypes[] = {
        "if_statement",  "if_expression",    "for_statement",  "for_in_statement",
        "for_range_loop", "for_expression",  "while_statement", "while_expression",
        "loop_expression", "do_statement",   "switch_statement", "match_expression",
        "try_statement", "catch_clause",     "except_clause"};
    return std::any_of(std::begin(kNestingTypes), std::end(kNestingTypes),
                       [&](std::string_view candidate) { return candidate == type; });
}

// Structural nesting nodes (also decision points) and decision-only nodes from
// the audit spec. `binary_expression` is only a decision when its direct
// operator token is `&&`, `||` or `??`.
std::vector<ast::AstNodeRange> decision_nodes(const fs::path& path, std::string_view text) {
    return ast::AstEngine::instance().node_ranges(
        path, text,
        {"if_statement", "if_expression", "for_statement", "for_in_statement",
         "for_range_loop", "for_expression", "while_statement", "while_expression",
         "loop_expression", "do_statement", "switch_statement", "match_expression",
         "try_statement", "catch_clause", "except_clause", "elif_clause", "switch_case",
         "case_statement", "expression_case", "type_case", "communication_case", "match_arm",
         "conditional_expression", "ternary_expression", "boolean_operator",
         "binary_expression"});
}

std::vector<FunctionMetric> function_metrics_with(const fs::path& path, std::string_view text,
                                                  const std::vector<ast::FunctionInfo>& functions,
                                                  std::size_t max_nesting_depth) {
    const auto decisions = decision_nodes(path, text);
    std::vector<FunctionMetric> metrics;
    for (const auto& fn : functions) {
        if (fn.kind != "function" && fn.kind != "method") continue;
        FunctionMetric metric;
        metric.info = fn;
        std::size_t best_span = std::numeric_limits<std::size_t>::max();
        for (const auto& other : functions) {
            if (&other == &fn) continue;
            if (other.start_line <= fn.start_line && other.end_line >= fn.end_line &&
                (other.start_line != fn.start_line || other.end_line != fn.end_line)) {
                const std::size_t span = other.end_line - other.start_line;
                if (span < best_span) {
                    best_span = span;
                    metric.scope = other.name;
                }
            }
        }
        for (const auto& node : decisions) {
            if (node.start_line < fn.start_line || node.end_line > fn.end_line) continue;
            bool nested = false;
            for (const auto& other : functions) {
                if (&other == &fn) continue;
                if (other.start_line >= fn.start_line && other.end_line <= fn.end_line &&
                    node.start_line >= other.start_line && node.end_line <= other.end_line &&
                    (other.start_line != fn.start_line || other.end_line != fn.end_line)) {
                    nested = true;
                    break;
                }
            }
            if (nested) continue;
            if (node.type == "binary_expression") {
                // Count this node's own direct "&&" / "||" / "??" operator token
                // (from the AST children), so `a && b || c` adds exactly 2 across
                // its two binary_expression nodes instead of double-counting
                // every nested operator in the outer node's text.
                if (node.op_text == "&&" || node.op_text == "||" || node.op_text == "??") {
                    ++metric.complexity;
                }
                continue;
            }
            ++metric.complexity;
            if (is_nesting_type(node.type) && node.nesting_depth > max_nesting_depth) {
                metric.cognitive += node.nesting_depth - max_nesting_depth;
            }
        }
        metrics.push_back(std::move(metric));
    }
    return metrics;
}

std::vector<FunctionMetric> function_metrics(const fs::path& path, std::string_view text,
                                             std::size_t max_nesting_depth) {
    const auto functions = ast::AstEngine::instance().functions(path, text);
    return function_metrics_with(path, text, functions, max_nesting_depth);
}

bool is_minified_source(const fs::path& path) {
    const std::string name = lower(platform::path_to_utf8(path.filename()));
    return name.ends_with(".min.js") || name.ends_with(".min.mjs") ||
           name.ends_with(".min.cjs") || name.ends_with(".min.css") ||
           name.ends_with(".bundle.js");
}

std::string minified_skip_note(std::size_t count) {
    if (count == 0) return {};
    return "Skipped " + std::to_string(count) +
           " minified file(s): AST quality signals only; secret scanning still applied.\n";
}

std::vector<Finding> audit_text(const fs::path& path, const std::string& text,
                                const std::set<std::size_t>& changed_lines = {},
                                bool diff_scoped = false) {
    // Spec §5.3: diff audits ONLY added/modified lines. Pre-existing secrets
    // on untouched lines must not be flagged. Build a text where untouched
    // lines are blanked (line numbers preserved) so scan_secrets still
    // reports the original 1-based line numbers. A diff with no added lines
    // (pure deletion) scans nothing rather than falling back to the whole file.
    std::vector<Finding> findings;
    if (!diff_scoped) {
        findings = scan_secrets(text);
    } else if (!changed_lines.empty()) {
        std::string sliced;
        sliced.reserve(text.size());
        std::size_t start = 0;
        std::size_t number = 1;
        while (start <= text.size()) {
            const auto end = text.find('\n', start);
            const std::size_t len = (end == std::string::npos ? text.size() : end) - start;
            if (changed_lines.contains(number)) {
                sliced.append(text, start, len);
            }
            sliced.push_back('\n');
            if (end == std::string::npos) break;
            start = end + 1;
            ++number;
        }
        findings = scan_secrets(sliced);
    }
    const bool has_changes = !diff_scoped || !changed_lines.empty();
    if (!has_changes) return findings;
    // Secret scanning covers every text file; AST findings only apply to
    // non-minified grammars the AST engine can parse cleanly.
    if (!ast::is_supported_source(path) || is_minified_source(path)) return findings;
    auto& engine = ast::AstEngine::instance();
    const auto& audit_settings = settings::instance().audit;
    static const std::regex marker(R"(\b(?:TODO|FIXME|HACK|BUG)\b)");
    for (const auto& comment :
         engine.node_ranges(path, text, {"comment", "line_comment", "block_comment"})) {
        if (diff_scoped &&
            !std::any_of(changed_lines.begin(), changed_lines.end(), [&](std::size_t line) {
                return line >= comment.start_line && line <= comment.end_line;
            })) continue;
        const auto begin = std::min<std::size_t>(comment.start_byte, text.size());
        const auto end = std::min<std::size_t>(comment.end_byte, text.size());
        if (end <= begin) continue;
        bool marked = false;
        try {
            marked = std::regex_search(text.data() + begin, text.data() + end, marker);
        } catch (const std::regex_error&) {
        }
        if (marked) {
            findings.push_back({"medium", comment.start_line, "Maintenance marker TODO/FIXME/HACK/BUG"});
        }
    }
    const auto functions = engine.functions(path, text);
    const auto metrics =
        function_metrics_with(path, text, functions, audit_settings.max_nesting_depth);
    for (const auto& metric : metrics) {
        const bool changed = !diff_scoped ||
            std::any_of(changed_lines.begin(), changed_lines.end(), [&](std::size_t line) {
                return line >= metric.info.start_line && line <= metric.info.end_line;
            });
        if (!changed) continue;
        if (metric.complexity >= audit_settings.complexity_high) {
            findings.push_back({"high", metric.info.start_line,
                                "Function `" + metric.info.name + "` cyclomatic complexity " +
                                    std::to_string(metric.complexity)});
        } else if (metric.complexity >= audit_settings.complexity_warn) {
            findings.push_back({"medium", metric.info.start_line,
                                "Function `" + metric.info.name + "` cyclomatic complexity " +
                                    std::to_string(metric.complexity)});
        } else {
            findings.push_back({"info", metric.info.start_line,
                                "Function `" + metric.info.name + "` cyclomatic complexity " +
                                    std::to_string(metric.complexity)});
        }
        if (metric.cognitive > 0) {
            findings.push_back({"medium", metric.info.start_line,
                                "Function `" + metric.info.name + "` nesting penalty " +
                                    std::to_string(metric.cognitive) + " above depth " +
                                    std::to_string(audit_settings.max_nesting_depth)});
        }
        if (metric.info.end_line > metric.info.start_line &&
            metric.info.end_line - metric.info.start_line + 1 >
                audit_settings.oversized_function_lines) {
            findings.push_back({"medium", metric.info.start_line,
                                "Oversized function `" + metric.info.name + "`: " +
                                    std::to_string(metric.info.end_line - metric.info.start_line + 1) + " lines"});
        }
    }
    for (const auto& cls : functions) {
        if (cls.kind != "class") continue;
        std::size_t methods = 0;
        for (const auto& fn : functions) {
            if (fn.kind == "method" && fn.start_line >= cls.start_line && fn.end_line <= cls.end_line) ++methods;
        }
        if (methods <= audit_settings.god_class_methods) continue;
        if (diff_scoped &&
            !std::any_of(changed_lines.begin(), changed_lines.end(), [&](std::size_t line) {
                return line >= cls.start_line && line <= cls.end_line;
            })) continue;
        findings.push_back({"high", cls.start_line, "God class `" + cls.name + "`: " +
                                                       std::to_string(methods) + " methods"});
    }
    return findings;
}

bool severity_passes(const std::string& finding_severity, const std::string& severity) {
    if (severity == "high") return finding_severity == "high";
    if (severity == "medium") return finding_severity == "high" || finding_severity == "medium";
    return true;
}

std::size_t count_findings(const std::vector<Finding>& findings, const std::string& severity) {
    return static_cast<std::size_t>(
        std::count_if(findings.begin(), findings.end(), [&](const Finding& finding) {
            return severity_passes(finding.severity, severity);
        }));
}

std::string format_findings(const fs::path& root, const fs::path& path,
                            const std::vector<Finding>& findings, const std::string& severity) {
    std::ostringstream out;
    out << "### " << ast::relative_display(root, path) << "\n";
    std::size_t count = 0;
    for (const auto& finding : findings) {
        if (!severity_passes(finding.severity, severity)) continue;
        out << "- **" << finding.severity << "** L" << finding.line << ": " << finding.message << "\n";
        ++count;
    }
    if (!count) out << "- No findings at severity `" << severity << "`.\n";
    return out.str();
}

bool git_available(std::string& git_path) {
    git_path = platform::resolve_executable("git");
    return !git_path.empty();
}

platform::ProcessSpec git_spec(const std::string& git, const fs::path& root,
                               std::vector<std::string> args) {
    return make_hardened_git_spec(git, root, std::move(args));
}

struct Hunk {
    std::size_t old_start = 0;
    std::size_t old_count = 0;
    std::size_t new_start = 0;
    std::size_t new_count = 0;
    std::vector<std::pair<bool, std::string>> lines;
};

struct FileDiff {
    fs::path path;
    std::vector<Hunk> hunks;
    std::set<std::size_t> added_lines;
    std::set<std::size_t> deleted_lines;
    bool untracked = false;
};

// Parses git's `+++ <path>` value. git C-quotes paths containing special
// characters: `+++ "b/path with \"q\""` (double quotes, \\ and \" escapes,
// \t \n \NNN octal). Returns the b/-stripped path, or empty when the line is
// not an added-file header.
std::string parse_plus_path(const std::string& line) {
    if (!line.starts_with("+++ ")) return {};
    std::string value = line.substr(4);
    if (!value.empty() && value.back() == '\r') value.pop_back();
    if (!value.empty() && value.front() == '"') {
        std::string unescaped;
        bool closed = false;
        for (std::size_t i = 1; i < value.size(); ++i) {
            const char c = value[i];
            if (c == '"') {
                closed = true;
                break;
            }
            if (c != '\\' || i + 1 >= value.size()) {
                unescaped.push_back(c);
                continue;
            }
            const char n = value[++i];
            switch (n) {
                case 'n': unescaped.push_back('\n'); break;
                case 't': unescaped.push_back('\t'); break;
                case 'r': unescaped.push_back('\r'); break;
                case 'a': unescaped.push_back('\a'); break;
                case 'b': unescaped.push_back('\b'); break;
                case 'f': unescaped.push_back('\f'); break;
                case 'v': unescaped.push_back('\v'); break;
                case '\\': unescaped.push_back('\\'); break;
                case '"': unescaped.push_back('"'); break;
                default: {
                    const bool octal = n >= '0' && n <= '7' && i + 2 < value.size() &&
                                       value[i + 1] >= '0' && value[i + 1] <= '7' &&
                                       value[i + 2] >= '0' && value[i + 2] <= '7';
                    const int oct = octal ? (n - '0') * 64 + (value[i + 1] - '0') * 8 +
                                                (value[i + 2] - '0')
                                          : -1;
                    if (octal && oct >= 0 && oct <= 255) {
                        unescaped.push_back(static_cast<char>(oct));
                        i += 2;
                    } else {
                        unescaped.push_back(n);
                    }
                }
            }
        }
        if (!closed) return {};
        value = std::move(unescaped);
    }
    if (value.starts_with("b/")) value.erase(0, 2);
    return value;
}

// Confines a repo-root-relative diff path against the git repo root.
std::optional<fs::path> confine_repo_path(const fs::path& repo_root,
                                          const fs::path& workspace_root,
                                          const std::string& relative) {
    if (relative.empty()) return std::nullopt;
    try {
        // `git diff` paths are repo-root relative: combine repo_root + path
        // before confining, never the process cwd. git prints quoted paths
        // as UTF-8 bytes (octal escapes), so decode as UTF-8 on Windows.
#ifdef _WIN32
        const fs::path rel_path(platform::utf8_to_utf16(relative));
#else
        const fs::path rel_path(relative);
#endif
        const fs::path combined = repo_root / rel_path;
        const fs::path confined = confine_to_directory(repo_root, combined);
        // When target_path pins a subdirectory (workspace_root inside the
        // repo), audit only that subtree.
        if (!path_is_within(workspace_root, confined)) return std::nullopt;
        return confined;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

struct ParsedDiff {
    std::vector<FileDiff> files;
    std::size_t skipped_paths = 0;
};

ParsedDiff parse_diff(const fs::path& root, const fs::path& repo_root, const std::string& diff) {
    ParsedDiff out;
    std::vector<FileDiff>& files = out.files;
    std::istringstream stream(diff);
    std::string line;
    static const std::regex hunk_header(
        R"(^@@ -([0-9]+)(?:,([0-9]+))? \+([0-9]+)(?:,([0-9]+))? @@)");
    FileDiff current;
    Hunk* hunk = nullptr;
    std::size_t old_rem = 0;
    std::size_t new_rem = 0;
    const auto parse_size = [](const std::string& text) -> std::optional<std::size_t> {
        try {
            const unsigned long long value = std::stoull(text);
            if (value > std::numeric_limits<std::size_t>::max()) return std::nullopt;
            return static_cast<std::size_t>(value);
        } catch (const std::exception&) {
            return std::nullopt;
        }
    };
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        // While a hunk body is being consumed, a leading '+'/'-'/' ' is data,
        // never a file header: a `+++ ` or `@@ ... @@` added line cannot
        // hijack the rest of the diff.
        if (old_rem > 0 || new_rem > 0) {
            if (line.empty()) continue;
            const char tag = line.front();
            if (tag == '+') {
                if (new_rem > 0) --new_rem;
                if (hunk) {
                    const std::size_t number = hunk->new_start + hunk->new_count;
                    ++hunk->new_count;
                    current.added_lines.insert(number);
                    hunk->lines.emplace_back(true, line.substr(1));
                }
                continue;
            }
            if (tag == '-') {
                if (old_rem > 0) --old_rem;
                if (hunk) {
                    const std::size_t number = hunk->old_start + hunk->old_count;
                    ++hunk->old_count;
                    current.deleted_lines.insert(number);
                    hunk->lines.emplace_back(false, line.substr(1));
                }
                continue;
            }
            if (tag == ' ') {
                if (old_rem > 0) --old_rem;
                if (new_rem > 0) --new_rem;
                if (hunk) {
                    ++hunk->new_count;
                    ++hunk->old_count;
                }
                continue;
            }
            if (tag == '\\') continue;  // "\ No newline at end of file"
            old_rem = 0;
            new_rem = 0;
            hunk = nullptr;
        }
        if (line.starts_with("+++ ")) {
            if (!current.path.empty()) files.push_back(std::move(current));
            current = FileDiff{};
            hunk = nullptr;
            const std::string rel = parse_plus_path(line);
            if (rel.empty() || rel == "/dev/null") continue;  // deleted file
            const auto confined = confine_repo_path(repo_root, root, rel);
            if (!confined) {
                ++out.skipped_paths;
                continue;
            }
            current.path = *confined;
        } else if (line.starts_with("diff --git ")) {
            if (!current.path.empty()) {
                files.push_back(std::move(current));
                current = FileDiff{};
                hunk = nullptr;
            }
        } else if (std::smatch match; std::regex_search(line, match, hunk_header)) {
            const auto old_start = parse_size(match[1].str());
            const auto new_start = parse_size(match[3].str());
            const auto count_of = [&](const std::ssub_match& group) -> std::optional<std::size_t> {
                if (!group.matched) return std::size_t{1};
                return parse_size(group.str());
            };
            const auto old_count = count_of(match[2]);
            const auto new_count = count_of(match[4]);
            if (!old_start || !new_start || !old_count || !new_count) {
                old_rem = 0;
                new_rem = 0;
                hunk = nullptr;
                continue;
            }
            old_rem = *old_count;
            new_rem = *new_count;
            if (current.path.empty()) {
                hunk = nullptr;
                continue;
            }
            Hunk parsed;
            parsed.old_start = *old_start;
            parsed.old_count = 0;
            parsed.new_start = *new_start;
            parsed.new_count = 0;
            current.hunks.push_back(std::move(parsed));
            hunk = &current.hunks.back();
        }
    }
    if (!current.path.empty()) files.push_back(std::move(current));
    return out;
}

bool valid_base_ref(const std::string& ref) {
    if (ref.empty()) return true;
    if (ref.starts_with('-') || ref.find("..") != std::string::npos ||
        ref.find("@{") != std::string::npos) {
        return false;
    }
    return std::all_of(ref.begin(), ref.end(), [](unsigned char c) {
        return std::isalnum(c) || c == '/' || c == '.' || c == '_' || c == '-' || c == '~' ||
               c == '^';
    });
}

std::optional<std::string> git_file_at(const std::string& git, const fs::path& repo_root,
                                       const std::string& ref, const fs::path& path) {
    // Repo-root-relative path (git show accepts the repo-relative spelling).
    std::string rel = platform::path_to_utf8(path);
    std::string root_str = platform::path_to_utf8(repo_root);
    std::replace(rel.begin(), rel.end(), '\\', '/');
    std::replace(root_str.begin(), root_str.end(), '\\', '/');
#ifdef _WIN32
    auto ieq = [](std::string_view a, std::string_view b) {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(a[i])) !=
                std::tolower(static_cast<unsigned char>(b[i]))) {
                return false;
            }
        }
        return true;
    };
#else
    auto ieq = [](std::string_view a, std::string_view b) { return a == b; };
#endif
    if (rel.size() > root_str.size() + 1 && rel[root_str.size()] == '/' &&
        ieq(std::string_view(rel).substr(0, root_str.size()), root_str)) {
        rel = rel.substr(root_str.size() + 1);
    }
    auto spec = git_spec(git, repo_root, std::vector<std::string>{"show", ref + ":" + rel});
    const auto result = platform::ProcessRunner::run(spec);
    if (result.exit_code != 0) return std::nullopt;
    return result.stdout_text;
}

std::size_t count_dangling(const std::string& git, const fs::path& repo_root,
                           const fs::path& root, const std::string& symbol,
                           const fs::path& changed, std::map<std::string, std::size_t>& cache) {
    // The cached count excludes one changed file, so it is only valid for that
    // exact changed path; the key carries both the scope root and the changed
    // file so a second changed file never reuses a stale exclusion.
    const std::string key = platform::path_to_utf8(root) + "\n" + symbol + "\n" +
                            platform::path_to_utf8(changed);
    if (const auto found = cache.find(key); found != cache.end()) return found->second;
    std::string scope = ".";
    {
        std::error_code rel_ec;
        const fs::path rel = fs::relative(root, repo_root, rel_ec);
        if (!rel_ec) {
            std::string rel_text = platform::path_to_utf8(rel);
            std::replace(rel_text.begin(), rel_text.end(), '\\', '/');
            if (!rel_text.empty() && rel_text != ".") scope = rel_text;
        }
    }
    std::vector<std::string> grep_args;
    grep_args.push_back("grep");
    grep_args.push_back("-n");
    grep_args.push_back("-w");
    grep_args.push_back("-F");
    grep_args.push_back("-e");
    grep_args.push_back(symbol);
    grep_args.push_back("--");
    grep_args.push_back(scope);
    auto spec = git_spec(git, repo_root, std::move(grep_args));
    const auto result = platform::ProcessRunner::run(spec);
    std::set<std::string> candidates;
    std::istringstream stream(result.stdout_text);
    std::string line;
    while (std::getline(stream, line)) {
        const auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        const fs::path relative(platform::path_from_utf8(line.substr(0, colon)));
        if (ast::is_supported_source(relative)) {
            std::string rel_utf8 = platform::path_to_utf8(relative);
            std::replace(rel_utf8.begin(), rel_utf8.end(), '\\', '/');
            candidates.insert(std::move(rel_utf8));
        }
    }
    std::size_t count = 0;
    for (const auto& candidate : candidates) {
        // `git grep` prints paths relative to the cwd it ran in (repo_root).
        std::error_code cec;
        fs::path full = repo_root / platform::path_from_utf8(candidate);
        if (!fs::exists(full, cec)) continue;
        fs::path path = platform::canonical_or_lexical(full);
        if (!path_is_within(root, path)) continue;
        if (path == changed) continue;
        if (!ast::AstEngine::instance().find_identifier_nodes(path, symbol).empty()) ++count;
    }
    cache[key] = count;
    return count;
}

std::vector<Finding> removed_export_findings(const std::string& git, const fs::path& repo_root,
                                              const fs::path& root, const FileDiff& file,
                                              const std::string& old_text,
                                              const std::string& new_text,
                                              std::map<std::string, std::size_t>& dangling_cache) {
    std::vector<Finding> findings;
    auto& engine = ast::AstEngine::instance();
    const auto old_functions = engine.functions(file.path, old_text);
    const auto new_functions = engine.functions(file.path, new_text);
    std::set<std::string> current_exports;
    for (const auto& fn : new_functions) if (fn.exported) current_exports.insert(fn.name);
    for (const auto& fn : old_functions) {
        if (!fn.exported || current_exports.contains(fn.name)) continue;
        bool deleted = std::any_of(file.deleted_lines.begin(), file.deleted_lines.end(), [&](auto line) {
            return line >= fn.start_line && line <= fn.end_line;
        });
        if (!deleted) continue;
        const std::size_t dangling =
            count_dangling(git, repo_root, root, fn.name, file.path, dangling_cache);
        findings.push_back({"high", fn.start_line,
                            "Removed exported symbol `" + fn.name + "`" +
                                (dangling ? " with " + std::to_string(dangling) + " referencing file(s)" : "")});
    }
    (void)old_text;
    (void)new_text;
    return findings;
}

bool is_likely_binary(std::string_view text) {
    const std::size_t probe = std::min<std::size_t>(text.size(), 8 * 1024);
    return text.substr(0, probe).find('\0') != std::string_view::npos;
}

bool is_lockfile(const fs::path& path) {
    static const std::set<std::string, std::less<>> names = {
        "package-lock.json", "npm-shrinkwrap.json", "yarn.lock",   "pnpm-lock.yaml",
        "bun.lock",          "bun.lockb",          "cargo.lock",  "poetry.lock",
        "pipfile.lock",      "composer.lock",      "gemfile.lock", "go.sum",
        "packages.lock.json", "flake.lock",        "uv.lock",     "pubspec.lock"};
    return names.contains(lower(platform::path_to_utf8(path.filename())));
}

void require_linter_allowed() {
    if (!settings::instance().audit.allow_linter) {
        throw ToolError(
            "run_linter is disabled by default for security; set audit.allow_linter=true in "
            "config.json to enable");
    }
}

std::string linter_extension(const fs::path& path) {
    return lower(platform::path_to_utf8(path.extension()));
}

#ifdef _WIN32
// Node installed outside PATH (nvm-windows, fnm, Volta, Scoop, standard
// per-machine/per-user installers). Returns a UTF-8 path.
std::string resolve_node_executable() {
    if (auto node = platform::resolve_executable("node"); !node.empty()) return node;
    auto env_path = [](const char* name) -> std::optional<fs::path> {
        const auto value = platform::getenv_utf8(name);
        if (!value || value->empty()) return std::nullopt;
        return platform::path_from_utf8(*value);
    };
    std::vector<fs::path> files;
    std::vector<fs::path> version_dirs;
    if (const auto dir = env_path("ProgramFiles")) files.push_back(*dir / "nodejs/node.exe");
    if (const auto dir = env_path("ProgramFiles(x86)")) files.push_back(*dir / "nodejs/node.exe");
    if (const auto dir = env_path("LOCALAPPDATA")) files.push_back(*dir / "Programs/nodejs/node.exe");
    if (const auto dir = env_path("NVM_SYMLINK")) files.push_back(*dir / "node.exe");
    if (const auto dir = env_path("VOLTA_HOME")) files.push_back(*dir / "bin/node.exe");
    if (const auto dir = env_path("SCOOP")) files.push_back(*dir / "shims/node.exe");
    if (const auto dir = env_path("USERPROFILE")) {
        files.push_back(*dir / ".volta/bin/node.exe");
        files.push_back(*dir / "scoop/shims/node.exe");
        version_dirs.push_back(*dir / ".fnm/node-versions");
    }
    if (const auto dir = env_path("APPDATA")) {
        version_dirs.push_back(*dir / "fnm/node-versions");
        version_dirs.push_back(*dir / "nvm");
    }
    if (const auto dir = env_path("FNM_DIR")) version_dirs.push_back(*dir / "node-versions");
    if (const auto dir = env_path("NVM_HOME")) version_dirs.push_back(*dir);
    std::error_code ec;
    for (const auto& file : files) {
        if (fs::is_regular_file(file, ec)) return platform::path_to_utf8(file);
        ec.clear();
    }
    fs::path best;
    for (const auto& dir : version_dirs) {
        std::error_code dir_ec;
        if (!fs::is_directory(dir, dir_ec)) continue;
        fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, dir_ec);
        for (; !dir_ec && it != fs::directory_iterator(); it.increment(dir_ec)) {
            std::error_code sub_ec;
            if (!it->is_directory(sub_ec)) continue;
            for (const auto& rel : {fs::path("installation/node.exe"), fs::path("node.exe")}) {
                std::error_code file_ec;
                const fs::path candidate = it->path() / rel;
                if (fs::is_regular_file(candidate, file_ec) &&
                    (best.empty() || candidate.wstring() > best.wstring())) {
                    best = candidate;
                }
            }
        }
    }
    return best.empty() ? std::string() : platform::path_to_utf8(best);
}
#else
// POSIX node installations live on PATH: resolve_executable above is the
// whole story, so there is no out-of-PATH fallback to probe.
[[maybe_unused]] std::string resolve_node_executable() { return {}; }
#endif

// Workspace-local ESLint CLI (node_modules/eslint/bin/eslint.js) found by
// walking from the file up to the workspace root. Windows-only: the POSIX
// ESLint path resolves npx on PATH instead.
#ifdef _WIN32
std::optional<fs::path> find_workspace_eslint(const fs::path& root, const fs::path& file) {
    fs::path dir = file.parent_path();
    while (!dir.empty() && path_is_within(root, dir)) {
        std::error_code ec;
        const fs::path cli = dir / "node_modules/eslint/bin/eslint.js";
        if (fs::is_regular_file(cli, ec)) return cli;
        const fs::path parent = dir.parent_path();
        if (parent == dir) break;
        dir = parent;
    }
    return std::nullopt;
}
#endif

std::string run_linter(const fs::path& root, const fs::path& path,
                       std::map<std::string, std::string>* dir_cache = nullptr) {
    require_linter_allowed();
    const std::string ext = linter_extension(path);
    static const std::set<std::string, std::less<>> js_extensions = {
        ".ts", ".tsx", ".js", ".jsx", ".mjs", ".cjs"};
    platform::ProcessSpec spec;
    spec.cwd = platform::path_to_utf8(root);
    spec.timeout_ms = 15000;
    spec.max_output_bytes = 1024 * 1024;
    std::string cache_key;
    if (ext == ".go") {
        const std::string go = platform::resolve_executable("go");
        if (go.empty()) throw ToolError("go vet unavailable: go not found on PATH");
        std::string rel_dir;
        std::error_code rel_ec;
        const fs::path relative = fs::relative(path.parent_path(), root, rel_ec);
        if (!rel_ec) {
            std::string text = platform::path_to_utf8(relative);
            std::replace(text.begin(), text.end(), '\\', '/');
            if (!text.empty() && text != ".") rel_dir = text;
        }
        const std::string package = rel_dir.empty() ? std::string(".") : "./" + rel_dir;
        cache_key = "go:" + package;
        if (dir_cache != nullptr) {
            if (const auto found = dir_cache->find(cache_key); found != dir_cache->end()) {
                return found->second;
            }
        }
        spec.command = go;
        spec.args = {"vet", package};
    } else if (js_extensions.contains(ext)) {
#ifdef _WIN32
        const std::string node = resolve_node_executable();
        if (node.empty()) {
            throw ToolError(
                "ESLint unavailable: node not found on PATH or in nvm/fnm/Volta/Scoop locations");
        }
        spec.command = node;
        if (const auto local = find_workspace_eslint(root, path)) {
            spec.args = {platform::path_to_utf8(*local), "-f", "json", platform::path_to_utf8(path)};
        } else {
            std::vector<fs::path> candidates;
            candidates.push_back(platform::path_from_utf8(node).parent_path() /
                                 "node_modules/npm/bin/npx-cli.js");
            auto push_env = [&candidates](const char* name, const fs::path& suffix) {
                if (const auto value = platform::getenv_utf8(name); value && !value->empty()) {
                    candidates.push_back(platform::path_from_utf8(*value) / suffix);
                }
            };
            push_env("ProgramFiles", fs::path("nodejs/node_modules/npm/bin/npx-cli.js"));
            push_env("APPDATA", fs::path("npm/node_modules/npm/bin/npx-cli.js"));
            std::error_code ec;
            for (const auto& candidate : candidates) {
                if (fs::is_regular_file(candidate, ec)) {
                    spec.args = {platform::path_to_utf8(candidate), "--no-install", "eslint", "-f",
                                 "json", platform::path_to_utf8(path)};
                    break;
                }
                ec.clear();
            }
            if (spec.args.empty()) {
                throw ToolError(
                    "npx --no-install eslint unavailable (npx-cli.js not found next to node or in "
                    "ProgramFiles/APPDATA)");
            }
        }
#else
        const std::string npx = platform::resolve_executable("npx");
        if (npx.empty()) throw ToolError("npx --no-install eslint unavailable (npx not found on PATH)");
        spec.command = npx;
        spec.args = {"--no-install", "eslint", "-f", "json", platform::path_to_utf8(path)};
#endif
    } else {
        return "No linter configured for extension '" + ext + "'";
    }
    const auto result = platform::ProcessRunner::run(spec);
    std::string text;
    if (result.timed_out) {
        text = "Linter timed out after 15s";
    } else if (result.exit_code != 0) {
        // ESLint writes its JSON findings to stdout and exits 1 on lint errors.
        text = "Linter exit " + std::to_string(result.exit_code) + ": ";
        if (!result.stdout_text.empty()) {
            text += result.stdout_text;
            if (!result.stderr_text.empty()) text += "\n" + result.stderr_text;
        } else {
            text += result.stderr_text;
        }
    } else if (!result.stdout_text.empty()) {
        text = result.stdout_text;
    }
    text = truncate_utf8(text, 12000);
    if (dir_cache != nullptr && !cache_key.empty()) (*dir_cache)[cache_key] = text;
    return text;
}

bool git_head_exists(const std::string& git, const fs::path& repo_root) {
    auto spec = git_spec(git, repo_root, {"rev-parse", "--verify", "--quiet", "HEAD"});
    spec.timeout_ms = 10000;
    const auto result = platform::ProcessRunner::run(spec);
    return result.exit_code == 0 && !result.stdout_text.empty();
}

std::vector<fs::path> untracked_files(const std::string& git, const fs::path& repo_root,
                                      const fs::path& root) {
    auto spec = git_spec(
        git, repo_root, {"ls-files", "--others", "--exclude-standard", "-z"});
    spec.max_output_bytes = 4 * 1024 * 1024;
    const auto result = platform::ProcessRunner::run(spec);
    std::vector<fs::path> out;
    if (result.exit_code != 0) return out;
    const std::string& raw = result.stdout_text;
    std::size_t start = 0;
    while (start < raw.size()) {
        const std::size_t end = raw.find('\0', start);
        const std::string entry =
            raw.substr(start, end == std::string::npos ? std::string::npos : end - start);
        start = end == std::string::npos ? raw.size() : end + 1;
        if (entry.empty()) continue;
        const auto confined = confine_repo_path(repo_root, root, entry);
        if (!confined) continue;
        std::error_code ec;
        if (!fs::is_regular_file(*confined, ec)) continue;
        out.push_back(*confined);
    }
    return out;
}

std::set<std::size_t> all_lines(const std::string& text) {
    std::set<std::size_t> lines;
    if (text.empty()) return lines;
    std::size_t count = 1;
    for (char c : text) {
        if (c == '\n') ++count;
    }
    if (text.back() == '\n') --count;
    for (std::size_t line = 1; line <= count; ++line) lines.insert(line);
    return lines;
}

mcp::ToolResult file_action(const mcp::json& args, const fs::path& ws_root) {
    const std::string target_arg = arg_string(args, "target_path");
    const std::string file_arg = arg_string(args, "file_path");
    if (target_arg.empty() && file_arg.empty()) {
        throw ToolError("file action requires file_path or target_path");
    }
    fs::path scope_root = ws_root;
    if (!target_arg.empty()) {
        scope_root = confine_to_directory(ws_root, platform::path_from_utf8(target_arg));
    }
    fs::path path;
    if (file_arg.empty()) {
        path = scope_root;
    } else if (target_arg.empty()) {
        path = confine_to_directory(ws_root, platform::path_from_utf8(file_arg));
    } else {
        const fs::path raw_file = platform::path_from_utf8(file_arg);
        if (raw_file.is_absolute()) {
            path = confine_to_directory(scope_root, raw_file);
        } else {
            const fs::path from_ws = confine_to_directory(ws_root, raw_file);
            if (path_is_within(scope_root, from_ws)) {
                path = from_ws;
            } else {
                path = confine_to_directory(scope_root, raw_file);
            }
        }
    }
    const auto severity = arg_string(args, "severity", "all");
    if (severity != "all" && severity != "high" && severity != "medium") {
        throw ToolError("severity must be all, high, or medium");
    }
    const bool run_linter_flag = arg_bool(args, "run_linter", false);
    if (run_linter_flag) require_linter_allowed();
    constexpr std::size_t kReadLimit = 8 * 1024 * 1024;
    std::error_code dir_ec;
    if (fs::is_directory(path, dir_ec)) {
        // Directory target: walk only that subtree, never the whole workspace.
        ast::WalkOptions walk_options;
        walk_options.max_file_bytes = kReadLimit;
        std::size_t skipped_oversized = 0;
        walk_options.skipped_oversized = &skipped_oversized;
        const auto files = ast::walk_workspace(ws_root, "", false, path, &walk_options);
        std::string body;
        std::size_t audited = 0;
        std::size_t minified_skipped = 0;
        std::map<std::string, std::string> linter_cache;
        for (const auto& file : files) {
            if (is_lockfile(file)) continue;
            const auto text = platform::read_file_text(file, kReadLimit);
            if (!text || is_likely_binary(*text)) continue;
            if (is_minified_source(file)) ++minified_skipped;
            ++audited;
            body += "\n" + format_findings(ws_root, file, audit_text(file, *text), severity);
            if (run_linter_flag) {
                body += "\n### Linter for `" + ast::relative_display(ws_root, file) + "`\n";
                try {
                    body += run_linter(ws_root, file, &linter_cache) + "\n";
                } catch (const std::exception& error) {
                    body += std::string("Warning: linter failed: ") + error.what() + "\n";
                }
            }
        }
        std::string output = "## Audit: " + ast::relative_display(ws_root, path) + "/\n";
        output += truncate_utf8(body, 256 * 1024);
        output += "\nFiles audited: " + std::to_string(audited) + "\n";
        if (skipped_oversized > 0) {
            output += "Skipped oversized files: " + std::to_string(skipped_oversized) + "\n";
        }
        output += minified_skip_note(minified_skipped);
        return {std::move(output), std::nullopt, "image/jpeg", false};
    }
    const auto text = platform::read_file_text(path, kReadLimit);
    if (!text) {
        std::error_code ec;
        if (!fs::exists(path, ec)) throw ToolError("file not found: " + platform::path_to_utf8(path));
        throw ToolError("cannot read file: " + platform::path_to_utf8(path));
    }
    std::string output = "## Audit: " + ast::relative_display(ws_root, path) + "\n";
    output += format_findings(ws_root, path, audit_text(path, *text), severity);
    if (is_minified_source(path)) output += minified_skip_note(1);
    if (run_linter_flag) {
        output += "\n### Linter\n" + run_linter(ws_root, path) + "\n";
    }
    return {std::move(output), std::nullopt, "image/jpeg", false};
}

mcp::ToolResult diff_action(const mcp::json& args, const fs::path& root) {
    const auto base_ref = arg_string(args, "base_ref");
    if (!valid_base_ref(base_ref)) throw ToolError("invalid base_ref");
    const auto severity = arg_string(args, "severity", "all");
    if (severity != "all" && severity != "high" && severity != "medium") {
        throw ToolError("severity must be all, high, or medium");
    }
    const bool run_linter_flag = arg_bool(args, "run_linter", false);
    if (run_linter_flag) require_linter_allowed();
    std::string git;
    if (!git_available(git)) {
        throw ToolError("git unavailable: no git executable found on PATH");
    }
    std::string root_error;
    const fs::path repo_root = git_repo_root(root, root_error);
    if (repo_root.empty()) throw ToolError(root_error.empty() ? std::string("git unavailable") : root_error);
    const bool working_tree = base_ref.empty() || base_ref == "HEAD";
    const bool has_head = working_tree && git_head_exists(git, repo_root);
    constexpr std::size_t kDiffCap = 4 * 1024 * 1024;
    std::vector<std::string> args_git{"diff", "--no-ext-diff", "--no-textconv",
                                      "--src-prefix=a/", "--dst-prefix=b/", "--unified=0"};
    if (working_tree) {
        // One diff against HEAD covers staged+unstaged without duplicates and
        // keeps added-line numbers aligned with the working tree.
        args_git.push_back(has_head ? "HEAD" : "--cached");
    } else {
        args_git.push_back(base_ref + "..HEAD");
    }
    auto spec = git_spec(git, repo_root, std::move(args_git));
    spec.max_output_bytes = kDiffCap;
    auto result = platform::ProcessRunner::run(spec);
    const bool diff_timed_out = result.timed_out;
    if (result.exit_code != 0 && !diff_timed_out) {
        throw ToolError("git diff failed: " + result.stderr_text);
    }
    const bool diff_capped = result.stdout_text.size() >= kDiffCap;
    ParsedDiff parsed = parse_diff(root, repo_root, result.stdout_text);
    std::vector<FileDiff> files = std::move(parsed.files);
    if (working_tree) {
        for (const auto& untracked : untracked_files(git, repo_root, root)) {
            const bool duplicate =
                std::any_of(files.begin(), files.end(),
                            [&](const FileDiff& existing) { return existing.path == untracked; });
            if (duplicate) continue;
            FileDiff added;
            added.path = untracked;
            added.untracked = true;
            files.push_back(std::move(added));
        }
    }
    std::string output = "## Diff audit\n";
    if (diff_timed_out) output += "Warning: git diff timed out; results may be incomplete\n";
    if (diff_capped) {
        output += "Warning: git diff output reached 4 MiB cap; results may be incomplete\n";
    }
    std::size_t total = 0;
    std::size_t audited = 0;
    std::size_t source_files = 0;
    std::size_t minified_skipped = 0;
    constexpr std::size_t kReadLimit = 8 * 1024 * 1024;
    const auto& audit_settings = settings::instance().audit;
    std::map<std::string, std::size_t> dangling_cache;
    std::map<std::string, std::string> linter_cache;
    for (const auto& file : files) {
        if (is_lockfile(file.path)) continue;
        std::string current_text;
        bool have_current = false;
        std::optional<std::string> worktree_old;
        if (file.untracked) {
            if (const auto current = platform::read_file_text(file.path, kReadLimit)) {
                current_text = *current;
                have_current = true;
            }
        } else if (working_tree) {
            std::error_code ec;
            if (!fs::is_regular_file(file.path, ec)) continue;
            if (const auto current = platform::read_file_text(file.path, kReadLimit)) {
                current_text = *current;
                have_current = true;
            }
            if (have_current && has_head) {
                worktree_old = git_file_at(git, repo_root, "HEAD", file.path);
            }
        } else {
            // A committed base ref audits HEAD's body so line numbers match
            // the base..HEAD diff hunks.
            if (const auto current = git_file_at(git, repo_root, "HEAD", file.path)) {
                current_text = *current;
                have_current = true;
            }
        }
        if (!have_current || is_likely_binary(current_text)) continue;
        ++audited;
        const bool supported_source =
            ast::is_supported_source(file.path) && !is_minified_source(file.path);
        if (supported_source) ++source_files;
        if (is_minified_source(file.path)) ++minified_skipped;
        const auto current_normalized = normalize_for_audit(current_text);
        const auto added_lines =
            file.untracked ? all_lines(current_normalized) : file.added_lines;
        std::string old_text;
        bool have_old = false;
        if (!working_tree) {
            if (const auto committed = git_file_at(git, repo_root, base_ref, file.path)) {
                old_text = *committed;
                have_old = true;
            }
        } else if (worktree_old) {
            old_text = *worktree_old;
            have_old = true;
        }
        const auto old_normalized = normalize_for_audit(std::move(old_text));
        auto findings = audit_text(file.path, current_normalized, added_lines, true);
        if (supported_source && have_old) {
            const auto old_metrics =
                function_metrics(file.path, old_normalized, audit_settings.max_nesting_depth);
            const auto new_metrics =
                function_metrics(file.path, current_normalized, audit_settings.max_nesting_depth);
            for (const auto& new_metric : new_metrics) {
                const bool touched =
                    std::any_of(added_lines.begin(), added_lines.end(), [&](auto line) {
                        return line >= new_metric.info.start_line &&
                               line <= new_metric.info.end_line;
                    });
                if (!touched) continue;
                const auto old = std::find_if(
                    old_metrics.begin(), old_metrics.end(), [&](const auto& metric) {
                        return metric.info.name == new_metric.info.name &&
                               metric.scope == new_metric.scope;
                    });
                if (old != old_metrics.end() &&
                    new_metric.complexity >
                        old->complexity + audit_settings.complexity_spike_delta) {
                    findings.push_back(
                        {"medium", new_metric.info.start_line,
                         "Complexity spike in `" + new_metric.info.name + "`: " +
                             std::to_string(old->complexity) + " -> " +
                             std::to_string(new_metric.complexity)});
                }
            }
        }
        if (supported_source && have_old && !file.untracked) {
            auto removed = removed_export_findings(git, repo_root, root, file, old_normalized,
                                                   current_normalized, dangling_cache);
            findings.insert(findings.end(), std::make_move_iterator(removed.begin()),
                            std::make_move_iterator(removed.end()));
        }
        output += "\n" + format_findings(root, file.path, findings, severity);
        total += count_findings(findings, severity);
        if (run_linter_flag) {
            output += "\nLinter for `" + ast::relative_display(root, file.path) + "`:\n";
            try {
                output += run_linter(root, file.path, &linter_cache) + "\n";
            } catch (const std::exception& error) {
                output += std::string("Warning: linter failed: ") + error.what() + "\n";
            }
        }
    }
    output += "\nChanged files audited: " + std::to_string(audited) + ", findings: " +
              std::to_string(total) + "\n";
    // Backwards-compatible tally of changed files that have an AST grammar.
    output += "Changed source files: " + std::to_string(source_files) + "\n";
    output += minified_skip_note(minified_skipped);
    return {std::move(output), std::nullopt, "image/jpeg", false};
}

mcp::ToolResult run(const mcp::json& args, mcp::ServerContext& ctx) {
    const auto started = std::chrono::steady_clock::now();
    const auto action = arg_string(args, "action");
    if (action != "file" && action != "diff") throw ToolError("invalid action '" + action + "' (expected file, diff)");
    const auto target = arg_string(args, "target_path");
    const auto target_opt = target.empty() ? std::nullopt : std::optional<std::string>(target);
    const auto ws_root = resolve_workspace_root(std::nullopt);
    mcp::ToolResult result =
        action == "file" ? file_action(args, ws_root)
                         : diff_action(args, resolve_workspace_root(target_opt));
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count();
    result.text += "\nElapsed: " + std::to_string(ms) + " ms\n";
    (void)ctx;
    return result;
}

}  // namespace

mcp::ToolResult handle_audit(const mcp::json& args, mcp::ServerContext& ctx) {
    return run(args, ctx);
}

static const bool _reg_audit = mcp::ToolRegistry::instance().add("vz_audit", &handle_audit);

}  // namespace vibezoo::tools
