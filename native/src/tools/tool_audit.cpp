#include "tools/tool_audit.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <map>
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

std::vector<Finding> scan_secrets(const std::string& text) {
    static const std::vector<std::pair<std::string, std::regex>> rules = {
        {"AWS access key", std::regex(R"(AKIA[0-9A-Z]{16})")},
        {"GitHub token", std::regex(R"(gh[pousr]_[A-Za-z0-9]{36})")},
        {"Anthropic key", std::regex(R"(\bsk-ant-[A-Za-z0-9_-]{20,})")},
        {"OpenAI key", std::regex(R"(\bsk-[A-Za-z0-9_-]{20,})")},
        {"JWT", std::regex(R"(eyJ[A-Za-z0-9_-]{8,}\.[A-Za-z0-9_-]{8,}\.[A-Za-z0-9_-]{8,})")},
        {"PEM private key", std::regex(R"(-----BEGIN (?:RSA |EC |OPENSSH |DSA )?PRIVATE KEY-----)")},
        {"credential assignment", std::regex(R"((?:api[_-]?key|secret|token|password)\s*[:=]\s*["']?([A-Za-z0-9+/=_-]{8,}))", std::regex::icase)},
    };
    static const std::vector<std::pair<std::string, std::regex>> user_rules = [] {
        std::vector<std::pair<std::string, std::regex>> compiled;
        const auto& patterns = settings::instance().audit.secret_patterns;
        for (std::size_t i = 0; i < patterns.size(); ++i) {
            try {
                compiled.emplace_back("User secret pattern " + std::to_string(i + 1),
                                      std::regex(patterns[i].starts_with("(?i)")
                                                     ? patterns[i].substr(4)
                                                     : patterns[i],
                                                 std::regex::icase));
            } catch (const std::regex_error&) {
            }
        }
        return compiled;
    }();
    std::vector<Finding> findings;
    std::set<std::pair<std::size_t, std::string>> seen;
    const auto lines = [&text] {
        std::vector<std::pair<std::size_t, std::string>> out;
        std::size_t start = 0;
        std::size_t line = 1;
        while (start <= text.size()) {
            const auto end = text.find('\n', start);
            out.emplace_back(line++, text.substr(start, end == std::string::npos ? end : end - start));
            if (end == std::string::npos) break;
            start = end + 1;
        }
        return out;
    }();
    for (const auto& [number, line] : lines) {
        for (const auto& [label, pattern] : rules) {
            if (label == "OpenAI key" && line.find("sk-ant-") != std::string::npos) continue;
            if (std::regex_search(line, pattern) && seen.emplace(number, label).second) {
                findings.push_back({"high", number, "Secret detected: " + label});
            }
        }
        for (const auto& [label, pattern] : user_rules) {
            if (std::regex_search(line, pattern) && seen.emplace(number, label).second) {
                findings.push_back({"high", number, "Secret detected: " + label});
            }
        }
    }
    static const std::regex quoted(R"(["']([A-Za-z0-9+/=_-]{20,128})["'])");
    static const std::regex assigned(R"((?:api[_-]?key|secret|token|password)\s*[:=]\s*([A-Za-z0-9+/=_-]{20,128}))", std::regex::icase);
    static const std::regex uuid(R"(^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$)");
    std::set<std::pair<std::size_t, std::string>> entropy_seen;
    for (const auto& [number, line] : lines) {
        const std::string context = lower(line);
        for (int mode = 0; mode < 2; ++mode) {
            const auto& pattern = mode == 0 ? quoted : assigned;
            for (std::sregex_iterator it(line.begin(), line.end(), pattern), end; it != end; ++it) {
                const std::string token = (*it)[1].str();
                if (std::regex_match(token, uuid) || context.find("sha256") != std::string::npos ||
                    context.find("integrity") != std::string::npos) continue;
                const double score = entropy(token);
                if (score >= settings::instance().audit.entropy_threshold &&
                    entropy_seen.emplace(number, token).second) {
                    findings.push_back({"high", number, "High-entropy secret candidate (H=" +
                                                           std::to_string(score).substr(0, 4) + ")"});
                }
            }
        }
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
};

std::vector<FunctionMetric> function_metrics(const fs::path& path, const std::string& text) {
    auto& engine = ast::AstEngine::instance();
    const auto functions = engine.functions(path, text);
    const auto decisions = engine.node_ranges(path, text, {
        "if_statement", "else_if_clause", "for_statement", "for_in_statement", "while_statement",
        "do_statement", "case_clause", "catch_clause", "binary_expression",
        "conditional_expression", "ternary_expression", "if_expression", "match_arm",
    });
    std::vector<FunctionMetric> metrics;
    for (const auto& fn : functions) {
        if (fn.kind != "function" && fn.kind != "method") continue;
        FunctionMetric metric{fn, 1, 0};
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
            if (node.nesting_depth > 4) metric.cognitive += node.nesting_depth - 4;
            if (node.type == "binary_expression") {
                // Count this node's own direct "&&" / "||" operator token (from
                // the AST children), so `a && b || c` adds exactly 2 across
                // its two binary_expression nodes instead of double-counting
                // every nested operator in the outer node's text.
                if (node.op_text == "&&" || node.op_text == "||") ++metric.complexity;
            } else {
                ++metric.complexity;
            }
        }
        metrics.push_back(std::move(metric));
    }
    return metrics;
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
    static const std::regex marker(R"((TODO|FIXME|HACK|BUG))");
    if (has_changes)
    for (const auto& comment : ast::AstEngine::instance().node_ranges(path, {"comment"})) {
        if (diff_scoped &&
            !std::any_of(changed_lines.begin(), changed_lines.end(), [&](std::size_t line) {
                return line >= comment.start_line && line <= comment.end_line;
            })) continue;
        const auto begin = std::min<std::size_t>(comment.start_byte, text.size());
        const auto end = std::min<std::size_t>(comment.end_byte, text.size());
        if (end > begin && std::regex_search(text.substr(begin, end - begin), marker)) {
            findings.push_back({"medium", comment.start_line, "Maintenance marker TODO/FIXME/HACK/BUG"});
        }
    }
    const auto& audit_settings = settings::instance().audit;
    const auto metrics = function_metrics(path, text);
    for (const auto& metric : metrics) {
        const bool changed = !diff_scoped ||
            std::any_of(changed_lines.begin(), changed_lines.end(), [&](std::size_t line) {
                return line >= metric.info.start_line && line <= metric.info.end_line;
            });
        if (!changed) continue;
        if (metric.complexity >= 10) {
            findings.push_back({metric.complexity >= 15 ? "high" : "medium",
                                metric.info.start_line,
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
                                    std::to_string(metric.cognitive) + " above depth 4"});
        }
        if (metric.info.end_line > metric.info.start_line &&
            metric.info.end_line - metric.info.start_line + 1 >
                audit_settings.oversized_function_lines) {
            findings.push_back({"medium", metric.info.start_line,
                                "Oversized function `" + metric.info.name + "`: " +
                                    std::to_string(metric.info.end_line - metric.info.start_line + 1) + " lines"});
        }
    }
    if (!has_changes) return findings;
    const auto functions = ast::AstEngine::instance().functions(path);
    for (const auto& cls : functions) {
        if (cls.kind != "class") continue;
        std::size_t methods = 0;
        for (const auto& fn : functions) {
            if (fn.kind == "method" && fn.start_line >= cls.start_line && fn.end_line <= cls.end_line) ++methods;
        }
        if (methods > audit_settings.god_class_methods) {
            findings.push_back({"high", cls.start_line, "God class `" + cls.name + "`: " +
                                                           std::to_string(methods) + " methods"});
        }
    }
    return findings;
}

std::string format_findings(const fs::path& root, const fs::path& path,
                            const std::vector<Finding>& findings, const std::string& severity) {
    std::ostringstream out;
    out << "### " << ast::relative_display(root, path) << "\n";
    std::size_t count = 0;
    for (const auto& finding : findings) {
        if (severity == "high" && finding.severity != "high") continue;
        if (severity == "medium" && finding.severity != "high" && finding.severity != "medium") continue;
        out << "- **" << finding.severity << "** L" << finding.line << ": " << finding.message << "\n";
        ++count;
    }
    if (!count) out << "- No findings at severity `" << severity << "`.\n";
    return out.str();
}

bool git_available(std::wstring& git_path) {
    git_path = platform::resolve_executable(L"git");
    return !git_path.empty();
}

platform::ProcessSpec git_spec(const std::wstring& git, const fs::path& root,
                               std::vector<std::wstring> args) {
    platform::ProcessSpec spec;
    spec.command = git;
    spec.args = std::move(args);
    spec.cwd = root.wstring();
    return spec;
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
                case '\\': unescaped.push_back('\\'); break;
                case '"': unescaped.push_back('"'); break;
                default: {
                    if (n >= '0' && n <= '7' && i + 2 < value.size()) {
                        const int oct = (n - '0') * 64 + (value[i + 1] - '0') * 8 + (value[i + 2] - '0');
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
    std::regex hunk_header(R"(@@ -([0-9]+)(?:,([0-9]+))? \+([0-9]+)(?:,([0-9]+))? @@)");
    FileDiff current;
    Hunk* hunk = nullptr;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.starts_with("+++ ")) {
            if (!current.path.empty()) files.push_back(std::move(current));
            current = FileDiff{};
            hunk = nullptr;
            const std::string rel = parse_plus_path(line);
            if (rel == "/dev/null") continue;  // deleted file
            const auto confined = confine_repo_path(repo_root, root, rel);
            if (!confined) {
                ++out.skipped_paths;
                continue;
            }
            current.path = *confined;
        } else if (line.starts_with("--- /dev/null") || line.starts_with("diff --git")) {
            if (line.starts_with("diff --git") && !current.path.empty()) {
                files.push_back(std::move(current));
                current = FileDiff{};
                hunk = nullptr;
            }
        } else if (std::smatch match; std::regex_search(line, match, hunk_header) && !current.path.empty()) {
            Hunk parsed;
            parsed.old_start = std::stoull(match[1].str());
            parsed.new_start = std::stoull(match[3].str());
            parsed.old_count = 0;
            parsed.new_count = 0;
            current.hunks.push_back(std::move(parsed));
            hunk = &current.hunks.back();
        } else if (hunk && !line.empty()) {
            if (line.front() == '+') {
                const std::size_t number = hunk->new_start + hunk->new_count;
                ++hunk->new_count;
                current.added_lines.insert(number);
                hunk->lines.emplace_back(true, line.substr(1));
            } else if (line.front() == '-') {
                const std::size_t number = hunk->old_start + hunk->old_count;
                ++hunk->old_count;
                current.deleted_lines.insert(number);
                hunk->lines.emplace_back(false, line.substr(1));
            } else if (line.front() == ' ') {
                ++hunk->new_count;
                ++hunk->old_count;
            }
        }
    }
    if (!current.path.empty()) files.push_back(std::move(current));
    return out;
}

bool valid_base_ref(const std::string& ref) {
    if (ref.empty()) return true;
    if (ref.starts_with('-') || ref.find("..") != std::string::npos || ref.find("@{") != std::string::npos) return false;
    return std::all_of(ref.begin(), ref.end(), [](unsigned char c) {
        return std::isalnum(c) || c == '/' || c == '.' || c == '_' || c == '-';
    });
}

std::optional<std::string> git_file_at(const std::wstring& git, const fs::path& repo_root,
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
    auto spec = git_spec(git, repo_root,
                         std::vector<std::wstring>{L"show", platform::utf8_to_utf16(ref + ":" + rel)});
    const auto result = platform::ProcessRunner::run(spec);
    if (result.exit_code != 0) return std::nullopt;
    return result.stdout_text;
}

std::size_t count_dangling(const std::wstring& git, const fs::path& repo_root,
                           const fs::path& root, const std::string& symbol,
                           const fs::path& changed, std::map<std::string, std::size_t>& cache) {
    const std::string key = platform::path_to_utf8(root) + "\n" + symbol;
    if (const auto found = cache.find(key); found != cache.end()) return found->second;
    std::vector<std::wstring> grep_args;
    grep_args.push_back(L"grep");
    grep_args.push_back(L"-n");
    grep_args.push_back(L"-w");
    grep_args.push_back(L"-F");
    grep_args.push_back(L"-e");
    grep_args.push_back(platform::utf8_to_utf16(symbol));
    grep_args.push_back(L"--");
    grep_args.push_back(L".");
    auto spec = git_spec(git, repo_root, std::move(grep_args));
    const auto result = platform::ProcessRunner::run(spec);
    std::set<std::string> candidates;
    std::istringstream stream(result.stdout_text);
    std::string line;
    while (std::getline(stream, line)) {
        const auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        const fs::path relative(platform::path_from_utf8(line.substr(0, colon)));
        if (ast::is_supported_source(relative)) candidates.insert(relative.generic_string());
    }
    std::size_t count = 0;
    for (const auto& candidate : candidates) {
        // `git grep` prints paths relative to the cwd it ran in (repo_root).
        std::error_code cec;
        fs::path full = repo_root / platform::path_from_utf8(candidate);
        if (!fs::exists(full, cec)) continue;
        fs::path path = platform::canonical_or_lexical(full);
        if (path == changed) continue;
        if (!ast::AstEngine::instance().find_identifier_nodes(path, symbol).empty()) ++count;
    }
    cache[key] = count;
    return count;
}

std::vector<Finding> removed_export_findings(const std::wstring& git, const fs::path& repo_root,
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

std::string run_linter(const fs::path& root, const fs::path& path) {
    platform::ProcessSpec spec;
    spec.cwd = root.wstring();
    spec.timeout_ms = 15000;
    spec.max_output_bytes = 1024 * 1024;
    if (path.extension() == ".go") {
        const std::wstring go = platform::resolve_executable(L"go");
        if (go.empty()) throw ToolError("go vet unavailable: go not found on PATH");
        spec.command = go;
        spec.args = {L"vet", path.parent_path().wstring()};
    } else {
#ifdef _WIN32
        const std::wstring node = platform::resolve_executable(L"node");
        if (node.empty()) throw ToolError("npx --no-install eslint unavailable (node not found on PATH)");
        spec.command = node;
        std::vector<fs::path> candidates;
        if (const auto program = platform::getenv_utf8("ProgramFiles")) {
            candidates.push_back(platform::path_from_utf8(*program) / "nodejs/node_modules/npm/bin/npx-cli.js");
        }
        if (const auto appdata = platform::getenv_utf8("APPDATA")) {
            candidates.push_back(platform::path_from_utf8(*appdata) / "npm/node_modules/npm/bin/npx-cli.js");
        }
        std::error_code ec;
        for (const auto& candidate : candidates) {
            if (fs::is_regular_file(candidate, ec)) {
                spec.args = {candidate.wstring(), L"--no-install", L"eslint", L"-f", L"json", path.wstring()};
                break;
            }
        }
        if (spec.args.empty()) throw ToolError("npx --no-install eslint unavailable (npx-cli.js not found)");
#else
        const std::wstring npx = platform::resolve_executable(L"npx");
        if (npx.empty()) throw ToolError("npx --no-install eslint unavailable (npx not found on PATH)");
        spec.command = npx;
        spec.args = {L"--no-install", L"eslint", L"-f", L"json", path.wstring()};
#endif
    }
    const auto result = platform::ProcessRunner::run(spec);
    std::string text;
    if (result.timed_out) text = "Linter timed out after 15s";
    else if (result.exit_code != 0) text = "Linter exit " + std::to_string(result.exit_code) + ": " + result.stderr_text;
    else if (!result.stdout_text.empty()) text = result.stdout_text;
    if (text.size() > 12000) text.resize(12000);
    return text;
}

mcp::ToolResult file_action(const mcp::json& args, const fs::path& root) {
    const auto raw = arg_string(args, "file_path");
    if (raw.empty()) throw ToolError("file action requires file_path");
    const auto path = confine_to_directory(root, platform::path_from_utf8(raw));
    std::error_code dir_ec;
    if (fs::is_directory(path, dir_ec)) {
        // Directory target: walk only that subtree, never the whole workspace.
        std::string output = "## Audit: " + ast::relative_display(root, path) + "/\n";
        const auto severity = arg_string(args, "severity", "all");
        if (severity != "all" && severity != "high" && severity != "medium") {
            throw ToolError("severity must be all, high, or medium");
        }
        const auto files = ast::walk_workspace(root, "", true, path);
        for (const auto& file : files) {
            const auto text = platform::read_file_text(file, 8 * 1024 * 1024);
            if (!text) continue;
            output += "\n" + format_findings(root, file, audit_text(file, *text), severity);
        }
        output += "\nFiles audited: " + std::to_string(files.size()) + "\n";
        return {std::move(output), std::nullopt, "image/jpeg", false};
    }
    const auto text = platform::read_file_text(path, 8 * 1024 * 1024);
    if (!text) {
        std::error_code ec;
        if (!fs::exists(path, ec)) throw ToolError("file not found: " + platform::path_to_utf8(path));
        throw ToolError("cannot read file: " + platform::path_to_utf8(path));
    }
    const auto severity = arg_string(args, "severity", "all");
    if (severity != "all" && severity != "high" && severity != "medium") {
        throw ToolError("severity must be all, high, or medium");
    }
    std::string output = "## Audit: " + ast::relative_display(root, path) + "\n";
    output += format_findings(root, path, audit_text(path, *text), severity);
    if (arg_bool(args, "run_linter", false)) {
        output += "\n### Linter\n" + run_linter(root, path) + "\n";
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
    std::wstring git;
    if (!git_available(git)) {
        throw ToolError("git unavailable: no git executable found on PATH");
    }
    std::string root_error;
    const fs::path repo_root = git_repo_root(root, root_error);
    if (repo_root.empty()) throw ToolError(root_error.empty() ? std::string("git unavailable") : root_error);
    std::vector<std::wstring> args_git{L"diff", L"--no-ext-diff", L"--unified=0"};
    if (!base_ref.empty()) args_git.push_back(platform::utf8_to_utf16(base_ref + "..HEAD"));
    else args_git.push_back(L"--cached");
    auto result = platform::ProcessRunner::run(git_spec(git, repo_root, args_git));
    if (result.exit_code != 0) throw ToolError("git diff failed: " + result.stderr_text);
    ParsedDiff parsed = parse_diff(root, repo_root, result.stdout_text);
    std::vector<FileDiff> files = std::move(parsed.files);
    if (base_ref.empty()) {
        args_git = {L"diff", L"--no-ext-diff", L"--unified=0"};
        result = platform::ProcessRunner::run(git_spec(git, repo_root, args_git));
        if (result.exit_code != 0) throw ToolError("git diff failed: " + result.stderr_text);
        ParsedDiff unstaged = parse_diff(root, repo_root, result.stdout_text);
        files.insert(files.end(), std::make_move_iterator(unstaged.files.begin()),
                     std::make_move_iterator(unstaged.files.end()));
    }
    std::string output = "## Diff audit\n";
    std::size_t total = 0;
    std::map<std::string, std::size_t> dangling_cache;
    for (const auto& file : files) {
        if (!ast::is_supported_source(file.path)) continue;
        std::error_code ec;
        if (!fs::is_regular_file(file.path, ec)) continue;
        const auto current = platform::read_file_text(file.path, 8 * 1024 * 1024);
        if (!current) continue;
        const std::string old_ref = base_ref.empty() ? "HEAD" : base_ref;
        const auto old_opt = git_file_at(git, repo_root, old_ref, file.path);
        std::string old_text = old_opt.value_or("");
        const auto old_normalized = normalize_for_audit(std::move(old_text));
        const auto current_normalized = normalize_for_audit(*current);
        auto findings = audit_text(file.path, current_normalized, file.added_lines, true);
        if (old_opt) {
            const auto old_metrics = function_metrics(file.path, old_normalized);
            const auto new_metrics = function_metrics(file.path, current_normalized);
            for (const auto& new_metric : new_metrics) {
                bool touched = std::any_of(file.added_lines.begin(), file.added_lines.end(), [&](auto line) {
                    return line >= new_metric.info.start_line && line <= new_metric.info.end_line;
                });
                if (!touched) continue;
                const auto old = std::find_if(old_metrics.begin(), old_metrics.end(), [&](const auto& metric) {
                    return metric.info.name == new_metric.info.name;
                });
                if (old != old_metrics.end() && new_metric.complexity > old->complexity + 2) {
                    findings.push_back({"medium", new_metric.info.start_line,
                                        "Complexity spike in `" + new_metric.info.name + "`: " +
                                            std::to_string(old->complexity) + " -> " +
                                            std::to_string(new_metric.complexity)});
                }
            }
        }
        if (old_opt) {
            auto removed = removed_export_findings(git, repo_root, root, file, old_normalized,
                                                   current_normalized, dangling_cache);
            findings.insert(findings.end(), std::make_move_iterator(removed.begin()), std::make_move_iterator(removed.end()));
        }
        output += "\n" + format_findings(root, file.path, findings, severity);
        total += findings.size();
        if (arg_bool(args, "run_linter", false)) {
            output += "\nLinter for `" + ast::relative_display(root, file.path) + "`:\n" + run_linter(root, file.path) + "\n";
        }
    }
    output += "\nChanged source files: " + std::to_string(files.size()) + ", findings: " + std::to_string(total) + "\n";
    return {std::move(output), std::nullopt, "image/jpeg", false};
}

mcp::ToolResult run(const mcp::json& args, mcp::ServerContext& ctx) {
    const auto started = std::chrono::steady_clock::now();
    const auto action = arg_string(args, "action");
    if (action != "file" && action != "diff") throw ToolError("invalid action '" + action + "' (expected file, diff)");
    const auto target = arg_string(args, "target_path");
    const auto target_opt = target.empty() ? std::nullopt : std::optional<std::string>(target);
    const auto root = resolve_workspace_root(target_opt);
    // A directory target_path means "this subtree" for the file action.
    mcp::ToolResult result = action == "file" ? file_action(args, root) : diff_action(args, root);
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
