#include "ast/workspace_walker.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <future>
#include <regex>
#include <set>
#include <sstream>
#include <string_view>

#include "ast/ast_engine.hpp"
#include "platform/platform.hpp"
#include "tools/tool_common.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

namespace vibezoo::ast {
namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

// Glob -> ECMAScript regex translation. `**/` becomes `(?:.*/)?` so
// `**/*.ts` matches top-level files too; a bare `*` / `**` stays `.*` (the
// historical behaviour, where `*.ts` also matches nested paths).
std::string glob_regex(std::string_view pattern) {
    std::string out;
    const std::size_t n = pattern.size();
    for (std::size_t i = 0; i < n; ++i) {
        const char c = pattern[i];
        if (c == '*') {
            if (i + 1 < n && pattern[i + 1] == '*') {
                const bool slash_after = i + 2 < n && pattern[i + 2] == '/';
                const bool at_segment_start = i == 0 || pattern[i - 1] == '/';
                if (slash_after && at_segment_start) {
                    out += "(?:.*/)?";
                    i += 2;  // consume "**/"
                } else {
                    out += ".*";
                    ++i;  // consume the second '*'
                }
                continue;
            }
            out += ".*";
        } else if (c == '?') {
            out += '.';
        } else {
            if (std::string_view(".^$|()[]{}").find(c) != std::string_view::npos) out.push_back('\\');
            out.push_back(c);
        }
    }
    return out;
}

std::string glob_regex(std::string pattern) {
    std::replace(pattern.begin(), pattern.end(), '\\', '/');
    return glob_regex(std::string_view(pattern));
}

struct IgnoreRules {
    std::vector<std::regex> positives;
    std::vector<std::regex> negatives;
};

struct ScopedIgnore {
    std::filesystem::path dir;  // directory that owns this rule (relative to root)
    std::regex pattern;
    bool negate = false;
};

bool ignored(const std::filesystem::path& relative, const std::vector<ScopedIgnore>& rules) {
    const std::string rel = relative.generic_string();
    bool result = false;
    for (const ScopedIgnore& rule : rules) {
        // Rules are directory-scoped: a sibling directory's .gitignore must
        // not leak into this subtree, and its patterns are relative to the
        // directory that declared them.
        std::string_view candidate(rel);
        if (!rule.dir.empty()) {
            const std::string prefix = rule.dir.generic_string() + "/";
            if (rel.compare(0, prefix.size(), prefix) != 0) continue;
            candidate = std::string_view(rel).substr(prefix.size());
        }
        if (std::regex_search(candidate.begin(), candidate.end(), rule.pattern)) {
            result = !rule.negate;
        }
    }
    return result;
}

void load_ignore(const std::filesystem::path& file, const std::filesystem::path& owner_dir,
                 std::vector<ScopedIgnore>& rules) {
    auto text = platform::read_file_text(file, 1024 * 1024);
    if (!text) return;
    std::istringstream lines(*text);
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto first = line.find_first_not_of(" \t");
        if (first == std::string::npos || line[first] == '#') continue;
        line.erase(0, first);
        bool negate = line.front() == '!';
        if (negate) line.erase(line.begin());
        const bool anchored = !line.empty() && line.front() == '/';
        if (anchored) line.erase(line.begin());
        while (!line.empty() && line.back() == '/') line.pop_back();
        if (line.empty()) continue;
        std::string pattern = (anchored ? "^" : "(^|/)") + glob_regex(line);
        if (line.find('/') == std::string::npos) pattern += "(/|$)";
        try {
            rules.push_back(ScopedIgnore{owner_dir, std::regex(pattern, std::regex::ECMAScript | std::regex::icase),
                                         negate});
        } catch (const std::regex_error&) {
        }
    }
}

void add_config_excludes(const std::vector<std::string>& patterns,
                         std::vector<ScopedIgnore>& rules) {
    for (std::string line : patterns) {
        const auto first = line.find_first_not_of(" \t");
        if (first == std::string::npos) continue;
        line.erase(0, first);
        while (!line.empty() && (line.back() == '/' || line.back() == ' ' || line.back() == '\t')) {
            line.pop_back();
        }
        if (line.empty()) continue;
        std::string pattern = "(^|/)" + glob_regex(line);
        if (line.find('/') == std::string::npos) pattern += "(/|$)";
        try {
            rules.push_back(ScopedIgnore{std::filesystem::path{}, std::regex(pattern, std::regex::ECMAScript | std::regex::icase), false});
        } catch (const std::regex_error&) {
        }
    }
}

bool skipped_dir(std::string_view name) {
    static const std::set<std::string, std::less<>> skip = {
        ".git", "node_modules", "venv", ".venv", "build", "dist", "out", "target",
        "__pycache__", ".next", "coverage"};
    return skip.contains(name);
}

}  // namespace

bool matches_file_patterns(const std::filesystem::path& root, const std::filesystem::path& path,
                           std::string_view patterns) {
    if (patterns.empty()) return true;
    const std::string rel = lower(relative_display(root, path));
    std::string_view rest(patterns);
    while (!rest.empty()) {
        const auto comma = rest.find(',');
        const auto semi = rest.find(';');
        auto end = std::min(comma, semi);
        std::string token(rest.substr(0, end));
        while (!token.empty() && std::isspace(static_cast<unsigned char>(token.front()))) {
            token.erase(token.begin());
        }
        while (!token.empty() && std::isspace(static_cast<unsigned char>(token.back()))) {
            token.pop_back();
        }
        std::replace(token.begin(), token.end(), '\\', '/');
        token = lower(std::move(token));
        if (!token.empty()) {
            try {
                if (std::regex_match(rel, std::regex(glob_regex(token)))) return true;
            } catch (const std::regex_error&) {
            }
        }
        if (end == std::string_view::npos) break;
        rest.remove_prefix(end + 1);
    }
    return false;
}

std::vector<std::filesystem::path> walk_workspace(const std::filesystem::path& root,
                                                  std::string_view file_patterns,
                                                  bool sources_only,
                                                  const std::filesystem::path& only_dir,
                                                  const WalkOptions* options) {
    namespace fs = std::filesystem;
    if (options != nullptr && options->skipped_oversized != nullptr) {
        *options->skipped_oversized = 0;
    }
    const std::uint64_t max_file_bytes =
        options == nullptr || options->max_file_bytes == 0 ? 8u * 1024u * 1024u
                                                           : options->max_file_bytes;
    std::atomic_size_t skipped_oversized{0};
    std::vector<fs::path> files;
    std::vector<ScopedIgnore> rules;
    for (const char* name : {".gitignore", ".rooignore", ".yoloignore"}) {
        load_ignore(root / name, fs::path{}, rules);
    }
    if (options != nullptr) add_config_excludes(options->exclude, rules);

    // Compile the comma/semicolon-separated file patterns ONCE (not per file).
    std::vector<std::regex> compiled_patterns;
    {
        std::string_view rest(file_patterns);
        while (!rest.empty()) {
            const auto comma = rest.find(',');
            const auto semi = rest.find(';');
            const auto end = std::min(comma, semi);
            std::string token(rest.substr(0, end));
            while (!token.empty() && std::isspace(static_cast<unsigned char>(token.front()))) {
                token.erase(token.begin());
            }
            while (!token.empty() && std::isspace(static_cast<unsigned char>(token.back()))) {
                token.pop_back();
            }
            std::replace(token.begin(), token.end(), '\\', '/');
            token = lower(std::move(token));
            if (!token.empty()) {
                try {
                    compiled_patterns.emplace_back(glob_regex(token));
                } catch (const std::regex_error&) {
                }
            }
            if (end == std::string_view::npos) break;
            rest.remove_prefix(end + 1);
        }
    }
    auto matches_patterns = [&](const fs::path& path) {
        if (compiled_patterns.empty()) return true;
        const std::string rel = lower(relative_display(root, path));
        for (const auto& re : compiled_patterns) {
            if (std::regex_match(rel, re)) return true;
        }
        return false;
    };

    // Ignore files inside the walk start directory also apply (e.g. only_dir
    // subtree when its .gitignore wasn't loaded from root).
    if (!only_dir.empty()) {
        std::error_code rel_ec;
        const fs::path rel_dir = fs::relative(only_dir, root, rel_ec);
        for (const char* name : {".gitignore", ".rooignore", ".yoloignore"}) {
            load_ignore(only_dir / name, rel_ec ? fs::path{} : rel_dir, rules);
        }
    }
    std::vector<fs::path> pending;
    pending.push_back(only_dir.empty() ? root : only_dir);
    while (!pending.empty()) {
        const fs::path dir = pending.back();
        pending.pop_back();
        std::error_code ec;
        fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
        fs::directory_iterator end;
        while (!ec && it != end) {
            const fs::directory_entry entry = *it;
            ec.clear();
            it.increment(ec);
            const fs::path rel = fs::relative(entry.path(), root, ec);
            if (ec) continue;
#ifdef _WIN32
            const DWORD attrs = ::GetFileAttributesW(platform::path_for_io(entry.path()).c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES &&
                (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                continue;
            }
#endif
            if (entry.is_symlink(ec)) continue;
            ec.clear();
            if (entry.is_directory(ec)) {
                if (skipped_dir(platform::path_to_utf8(entry.path().filename())) || ignored(rel, rules)) {
                    continue;
                }
                for (const char* name : {".gitignore", ".rooignore", ".yoloignore"}) {
                    load_ignore(entry.path() / name, rel, rules);
                }
                pending.push_back(entry.path());
            } else if (entry.is_regular_file(ec) && !ignored(rel, rules)) {
                if (sources_only && !is_supported_source(entry.path())) continue;
                if (!matches_patterns(entry.path())) continue;
                files.push_back(entry.path());
            }
        }
    }
    std::sort(files.begin(), files.end());
    std::vector<std::future<std::vector<fs::path>>> batches;
    constexpr std::size_t chunk = 32;
    for (std::size_t i = 0; i < files.size(); i += chunk) {
        batches.push_back(std::async(std::launch::async, [&files, &root, &max_file_bytes,
                                                         &skipped_oversized, i, chunk] {
            std::vector<fs::path> valid;
            const auto end = std::min(files.size(), i + chunk);
            for (std::size_t j = i; j < end; ++j) {
                std::error_code ec;
                const auto size = fs::file_size(files[j], ec);
                if (!ec && size > max_file_bytes) {
                    ++skipped_oversized;
                } else if (!ec) {
                    try {
                        valid.push_back(tools::confine_to_directory(root, files[j]));
                    } catch (const mcp::ToolError&) {
                    }
                }
            }
            return valid;
        }));
    }
    std::vector<fs::path> valid_files;
    for (auto& batch : batches) {
        auto valid = batch.get();
        valid_files.insert(valid_files.end(), valid.begin(), valid.end());
    }
    std::sort(valid_files.begin(), valid_files.end());
    if (options != nullptr && options->skipped_oversized != nullptr) {
        *options->skipped_oversized = skipped_oversized.load();
    }
    return valid_files;
}

std::string relative_display(const std::filesystem::path& root, const std::filesystem::path& path) {
    std::error_code ec;
    auto rel = std::filesystem::relative(path, root, ec);
    if (!ec && !rel.empty()) return platform::path_to_utf8(rel);
    return platform::path_to_utf8(path);
}

}  // namespace vibezoo::ast
