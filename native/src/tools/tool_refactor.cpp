#include "tools/tool_refactor.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <ctime>
#include <functional>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "ast/ast_engine.hpp"
#include "ast/workspace_walker.hpp"
#include "mcp/tool_schemas.hpp"
#include "platform/platform.hpp"
#include "settings.hpp"
#include "tools/tool_common.hpp"

namespace vibezoo::tools {
namespace {

using mcp::ToolError;
namespace fs = std::filesystem;

struct PendingEdit {
    fs::path path;
    std::string before;  // raw bytes (BOM included when present)
    std::string after;   // raw bytes (BOM included when present)
    std::size_t occurrences = 0;
    std::size_t bom_len = 0;  // preserved UTF-8 BOM prefix length
    bool crlf = false;        // original line-ending style
};

// UTF-8 BOM: read_file_text strips it, so the patch pipeline rewrites BOM-less
// text and re-attaches the original BOM prefix for backups, commits and
// rollback (byte-identical rollback for BOM files).
std::optional<std::string> read_raw_bytes(const fs::path& path) {
    auto bytes = platform::read_file_bytes(path, 8 * 1024 * 1024 + 3);
    if (!bytes) return std::nullopt;
    return std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size());
}

std::size_t bom_prefix_length(std::string_view raw) {
    return raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF &&
                   static_cast<unsigned char>(raw[1]) == 0xBB &&
                   static_cast<unsigned char>(raw[2]) == 0xBF
               ? 3
               : 0;
}

std::string normalize_newlines(std::string text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r') {
            out.push_back('\n');
            if (i + 1 < text.size() && text[i + 1] == '\n') ++i;
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
}

std::vector<std::string> split_lines(std::string_view text) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start < text.size()) {
        const auto end = text.find('\n', start);
        if (end == std::string_view::npos) {
            lines.emplace_back(text.substr(start));
            break;
        }
        lines.emplace_back(text.substr(start, end - start));
        start = end + 1;
    }
    return lines;
}

std::string join_lines(const std::vector<std::string>& lines) {
    std::string out;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (i) out.push_back('\n');
        out += lines[i];
    }
    return out;
}

std::string trim_line(std::string s) {
    const auto first = s.find_first_not_of(" \t\r");
    if (first == std::string::npos) return {};
    return s.substr(first, s.find_last_not_of(" \t\r") - first + 1);
}

double line_similarity(std::string_view a, std::string_view b) {
    if (a == b) return 1.0;
    if (a.empty() || b.empty()) return 0.0;
    std::vector<std::size_t> row(b.size() + 1, 0);
    for (std::size_t i = 1; i <= a.size(); ++i) {
        std::size_t diagonal = 0;
        for (std::size_t j = 1; j <= b.size(); ++j) {
            const std::size_t above = row[j];
            if (a[i - 1] == b[j - 1]) row[j] = diagonal + 1;
            else row[j] = std::max(row[j], row[j - 1]);
            diagonal = above;
        }
    }
    return (2.0 * static_cast<double>(row.back())) / static_cast<double>(a.size() + b.size());
}

double line_set_similarity(const std::vector<std::string>& a, const std::vector<std::string>& b) {
    if (a.empty() || b.empty()) return 0.0;
    std::vector<double> row(b.size() + 1, 0.0);
    for (const auto& left : a) {
        std::vector<double> next(b.size() + 1, 0.0);
        for (std::size_t j = 1; j <= b.size(); ++j) {
            const double score = line_similarity(left, b[j - 1]);
            next[j] = std::max({row[j], next[j - 1],
                                row[j - 1] + (score >= 0.50 ? score : 0.0)});
        }
        row = std::move(next);
    }
    return row.back() / static_cast<double>(std::max(a.size(), b.size()));
}

struct Match {
    std::size_t start = 0;
    std::size_t end = 0;
    std::size_t start_line = 0;
    std::size_t end_line = 0;
    double similarity = 0.0;
    std::vector<std::string> matched_lines;
};

// Line-anchored exact search: `needle` must match one or more WHOLE lines
// (the caller passes join_lines of the search lines). Matching mid-line would
// let a header like `return 1` splice into `return 123`. The first try
// requires the anchor (start of text or '\n') AND a line end ('\n' or EOF);
// if none exists the call falls back to the raw substring offset so callers
// that relied on inline matching keep working.
Match exact_match(const std::string& text, const std::string& needle, std::size_t cursor) {
    if (needle.empty() || cursor > text.size()) return {};
    // Pass 1: line-anchored.
    for (std::size_t pos = cursor; pos + needle.size() <= text.size();) {
        const std::size_t offset = text.find(needle, pos);
        if (offset == std::string::npos) break;
        const bool start_ok = offset == 0 || text[offset - 1] == '\n';
        const std::size_t after = offset + needle.size();
        const bool end_ok = after == text.size() || text[after] == '\n';
        if (start_ok && end_ok) {
            Match match;
            match.start = offset;
            match.end = after;
            match.similarity = 1.0;
            match.start_line =
                static_cast<std::size_t>(std::count(text.begin(), text.begin() + offset, '\n')) + 1;
            match.end_line =
                match.start_line + static_cast<std::size_t>(std::count(needle.begin(), needle.end(), '\n'));
            return match;
        }
        pos = offset + 1;
    }
    // Pass 2: raw substring (legacy behaviour for partial-line callers).
    const auto offset = text.find(needle, cursor);
    if (offset == std::string::npos) return {};
    Match match;
    match.start = offset;
    match.end = offset + needle.size();
    match.similarity = 1.0;
    match.start_line =
        static_cast<std::size_t>(std::count(text.begin(), text.begin() + offset, '\n')) + 1;
    match.end_line =
        match.start_line + static_cast<std::size_t>(std::count(needle.begin(), needle.end(), '\n'));
    return match;
}

// Work budget for the O(n^2) fuzzy matcher: caps DP cells and candidate
// windows so a pathological search never hangs for minutes; exhaustion returns
// the best match found so far (or none) cleanly.
struct FuzzyBudget {
    std::size_t cells_left = 2000000;   // 2M DP cells
    std::size_t windows_left = 2000;    // candidate windows per block
    bool exhausted() const { return cells_left == 0 || windows_left == 0; }
};

Match fuzzy_match(const std::string& text, const std::vector<std::string>& search,
                  std::size_t cursor, double threshold) {
    const auto lines = split_lines(text);
    if (search.empty() || lines.empty()) return {};
    const std::size_t margin = std::max<std::size_t>(2, search.size() / 3);
    const std::size_t low = search.size() > margin ? search.size() - margin : 1;
    const std::size_t high = search.size() + margin;
    Match best;
    double best_distance = 1e100;
    FuzzyBudget budget;
    for (std::size_t start = 0; start < lines.size() && !budget.exhausted(); ++start) {
        if (line_similarity(trim_line(lines[start]), trim_line(search.front())) < 0.70) continue;
        for (std::size_t count = low; count <= high && start + count <= lines.size(); ++count) {
            if (budget.windows_left == 0 || budget.cells_left == 0) break;
            --budget.windows_left;
            // Charge the DP cost of this candidate window (search x candidate
            // lines, each line_similarity is O(len_a * len_b)).
            std::size_t window_cells = 0;
            for (std::size_t i = start; i < start + count && i < lines.size(); ++i) {
                window_cells += search.size() * (lines[i].size() + 1);
            }
            if (window_cells > budget.cells_left) {
                budget.cells_left = 0;
                break;
            }
            budget.cells_left -= window_cells;
            std::vector<std::string> candidate(lines.begin() + static_cast<std::ptrdiff_t>(start),
                                               lines.begin() + static_cast<std::ptrdiff_t>(start + count));
            const double score = line_set_similarity(search, candidate);
            if (score < threshold) continue;
            std::size_t begin = 0;
            for (std::size_t i = 0; i < start; ++i) begin += lines[i].size() + 1;
            if (begin < cursor) continue;
            const std::size_t prefix_lines = static_cast<std::size_t>(std::count(text.begin(), text.begin() + begin, '\n'));
            const double distance = begin < cursor ? static_cast<double>(cursor - begin)
                                                   : static_cast<double>(begin - cursor);
            if (score > best.similarity + 1e-9 ||
                (std::abs(score - best.similarity) < 1e-9 && distance < best_distance)) {
                best.start = begin;
                best.end = begin + join_lines(candidate).size();
                best.start_line = prefix_lines + 1;
                best.end_line = prefix_lines + candidate.size();
                best.similarity = score;
                best.matched_lines = std::move(candidate);
                best_distance = distance;
            }
        }
    }
    return best;
}

bool ellipsis_line(const std::string& line) {
    static const std::regex pattern(R"(^\s*(#|//|/\*)\s*\.{2,}.*?(?:\*/)?\s*$)");
    return std::regex_match(line, pattern);
}

// Finds `needle` as a WHOLE line starting at/after `cursor`. Returns the byte
// offset of the line start or npos. A header like `return 1` must never match
// inside `return 123`.
std::size_t find_line_anchored(const std::string& text, const std::string& needle,
                               std::size_t cursor) {
    if (needle.empty()) return std::string::npos;
    for (std::size_t line_start = cursor; line_start <= text.size();) {
        const std::size_t line_end = text.find('\n', line_start);
        const std::size_t len = (line_end == std::string::npos ? text.size() : line_end) - line_start;
        if (len == needle.size() && text.compare(line_start, len, needle) == 0) return line_start;
        if (line_end == std::string::npos) break;
        line_start = line_end + 1;
    }
    return std::string::npos;
}

Match apply_block(const fs::path& path, const std::string& text,
                  const std::vector<std::string>& search,
                  const std::vector<std::string>& replacement, std::size_t cursor,
                  double fuzzy_threshold) {
    (void)replacement;
    const std::string needle = join_lines(search);
    const bool smart = std::any_of(search.begin(), search.end(), &ellipsis_line);
    Match match;
    if (!smart) {
        match = exact_match(text, needle, cursor);
        if (match.similarity == 0.0) match = fuzzy_match(text, search, cursor, fuzzy_threshold);
        return match;
    }
    const auto marker = std::find_if(search.begin(), search.end(), &ellipsis_line);
    const auto header = std::find_if_not(search.begin(), marker, [](const auto& s) { return s.empty(); });
    auto footer = marker;
    while (footer != search.end() && (footer->empty() || ellipsis_line(*footer))) ++footer;
    if (header == search.end() || header == marker || footer == search.end()) {
        match.similarity = 0.0;
        return match;
    }
    // Header: line-anchored exact first, then fuzzy over whole lines.
    Match header_match;
    if (const std::size_t at = find_line_anchored(text, *header, cursor);
        at != std::string::npos) {
        header_match.start = at;
        header_match.end = at + header->size();
        header_match.similarity = 1.0;
        header_match.start_line = header_match.end_line =
            static_cast<std::size_t>(std::count(text.begin(), text.begin() + at, '\n')) + 1;
    } else {
        for (std::size_t pos = cursor; pos < text.size();) {
            const auto end = text.find('\n', pos);
            const auto line = text.substr(pos, end == std::string::npos ? end : end - pos);
            const double score = line_similarity(line, *header);
            if (score >= 0.70) {
                header_match.start = pos;
                header_match.end = pos + line.size();
                header_match.similarity = score;
                header_match.start_line = header_match.end_line =
                    static_cast<std::size_t>(std::count(text.begin(), text.begin() + pos, '\n')) + 1;
                break;
            }
            if (end == std::string::npos) break;
            pos = end + 1;
        }
    }
    Match footer_match;
    if (header_match.similarity >= 0.70) {
        // Footer must be a whole line AFTER the header line (start at the
        // first byte of the next line, never mid-line inside the header).
        const std::size_t next_line = text.find('\n', header_match.end);
        const std::size_t search_from =
            next_line == std::string::npos ? text.size() : next_line + 1;
        if (const std::size_t at = find_line_anchored(text, *footer, search_from);
            at != std::string::npos) {
            footer_match.start = at;
            footer_match.end = at + footer->size();
            footer_match.similarity = 1.0;
            footer_match.start_line = footer_match.end_line =
                static_cast<std::size_t>(std::count(text.begin(), text.begin() + at, '\n')) + 1;
        } else {
            for (std::size_t pos = search_from; pos < text.size();) {
                const auto end = text.find('\n', pos);
                const auto line = text.substr(pos, end == std::string::npos ? end : end - pos);
                const double score = line_similarity(line, *footer);
                if (score >= 0.70) {
                    footer_match.start = pos;
                    footer_match.end = pos + line.size();
                    footer_match.similarity = score;
                    footer_match.start_line = footer_match.end_line =
                        static_cast<std::size_t>(std::count(text.begin(), text.begin() + pos, '\n')) + 1;
                    break;
                }
                if (end == std::string::npos) break;
                pos = end + 1;
            }
        }
    }
    if (header_match.similarity < 0.70 || footer_match.similarity < 0.70 ||
        footer_match.start < header_match.end) {
        match.similarity = 0.0;
        return match;
    }
    // Scope check against the IN-MEMORY buffer (earlier blocks may have
    // changed line counts; the on-disk file is stale at this point).
    auto& engine = ast::AstEngine::instance();
    const std::string header_scope = engine.enclosing_scope(path, text, header_match.end_line);
    const std::string footer_scope = engine.enclosing_scope(path, text, footer_match.start_line);
    if (!header_scope.empty() && header_scope != footer_scope) {
        throw ToolError("ellipsis crosses AST scope boundary in " + platform::path_to_utf8(path) + " at lines " +
                        std::to_string(header_match.end_line) + " and " +
                        std::to_string(footer_match.start_line));
    }
    match.start = header_match.start;
    match.end = footer_match.end;
    match.start_line = header_match.start_line;
    match.end_line = footer_match.end_line;
    match.similarity = 1.0;  // header + footer both matched by design
    // Body between the header line and the footer line, clamped to the text
    // bounds (footer immediately after header -> empty).
    const std::size_t body_begin = std::min(text.size(), header_match.end + 1);
    const std::size_t body_end = std::max(body_begin, footer_match.start);
    match.matched_lines = split_lines(text.substr(body_begin, body_end - body_begin));
    return match;
}

struct Block {
    std::vector<std::string> search;
    std::vector<std::string> replacement;
};

// A Roo-style header separator: three or more '-' and nothing else.
bool is_dash_separator(const std::string& line) {
    if (line.size() < 3) return false;
    for (const char c : line) {
        if (c != '-') return false;
    }
    return true;
}

std::string prepare_diff(std::string diff) {
    diff = normalize_newlines(std::move(diff));
    if (diff.find('\n') == std::string::npos) {
        std::string out;
        for (std::size_t i = 0; i < diff.size(); ++i) {
            if (diff[i] == '\\' && i + 1 < diff.size() && diff[i + 1] == 'n') {
                out.push_back('\n');
                ++i;
            } else {
                out.push_back(diff[i]);
            }
        }
        return out;
    }
    return diff;
}

std::vector<Block> parse_blocks(const std::string& diff) {
    const auto lines = split_lines(diff);
    std::vector<Block> blocks;
    std::size_t i = 0;
    while (i < lines.size()) {
        if (lines[i].find("<<<<<<<") != std::string::npos &&
            lines[i].find("SEARCH") != std::string::npos) {
            Block block;
            ++i;
            // Roo Code-style location header: optional :start_line:N /
            // :end_line:N lines followed by a ------- separator. The header
            // locates the block but is not part of the search text; without
            // stripping it the match scores 0.000000 against the real file.
            std::size_t probe = i;
            while (probe < lines.size() &&
                   (lines[probe].rfind(":start_line:", 0) == 0 ||
                    lines[probe].rfind(":end_line:", 0) == 0)) {
                ++probe;
            }
            if (probe > i && probe < lines.size() && is_dash_separator(lines[probe])) {
                i = probe + 1;
            }
            while (i < lines.size() && lines[i].find("=======") == std::string::npos) {
                block.search.push_back(lines[i++]);
            }
            if (i == lines.size()) throw ToolError("patch block missing =======");
            ++i;
            while (i < lines.size() && lines[i].find(">>>>>>>") == std::string::npos) {
                block.replacement.push_back(lines[i++]);
            }
            if (i == lines.size() || lines[i].find("REPLACE") == std::string::npos) {
                throw ToolError("patch block missing >>>>>>> REPLACE");
            }
            ++i;
            blocks.push_back(std::move(block));
        } else if (lines[i].rfind("*** Update File:", 0) == 0) {
            ++i;
            while (i < lines.size() && lines[i].rfind("*** ", 0) != 0) {
                if (!lines[i].starts_with("@@")) {
                    ++i;
                    continue;
                }
                Block block;
                ++i;
                while (i < lines.size() && !lines[i].starts_with("@@") &&
                       lines[i].rfind("*** ", 0) != 0) {
                    const char prefix = lines[i].empty() ? ' ' : lines[i].front();
                    if (prefix == ' ' || prefix == '-') block.search.push_back(lines[i].substr(1));
                    if (prefix == ' ' || prefix == '+') block.replacement.push_back(lines[i].substr(1));
                    ++i;
                }
                blocks.push_back(std::move(block));
            }
        } else {
            ++i;
        }
    }
    if (blocks.empty()) throw ToolError("patch diff contains no SEARCH/REPLACE blocks");
    for (const auto& block : blocks) {
        if (block.search.empty() || join_lines(block.search).empty()) {
            throw ToolError("patch SEARCH block must not be empty");
        }
    }
    return blocks;
}

std::string replace_range(std::string text, std::size_t start, std::size_t end,
                          const std::vector<std::string>& replacement,
                          const std::optional<Match>& ellipsis = std::nullopt) {
    if (ellipsis) {
        std::vector<std::string> rebuilt;
        bool inserted = false;
        for (const auto& line : replacement) {
            if (ellipsis_line(line)) {
                rebuilt.insert(rebuilt.end(), ellipsis->matched_lines.begin(),
                               ellipsis->matched_lines.end());
                inserted = true;  // marker expands to the kept body, never emitted itself
            } else {
                rebuilt.push_back(line);
            }
        }
        if (!inserted) {
            rebuilt.insert(rebuilt.end(), ellipsis->matched_lines.begin(), ellipsis->matched_lines.end());
        }
        return text.replace(start, end - start, join_lines(rebuilt));
    }
    return text.replace(start, end - start, join_lines(replacement));
}

std::string restore_newlines(std::string text, bool crlf) {
    if (!crlf) return text;
    std::string out;
    out.reserve(text.size() + text.size() / 2);
    for (char c : text) {
        if (c == '\n') out += "\r\n";
        else if (c != '\r') out.push_back(c);
    }
    return out;
}

std::string unified_diff(const fs::path& root, const fs::path& path,
                         const std::string& before, const std::string& after) {
    const auto old_lines = split_lines(before);
    const auto new_lines = split_lines(after);
    struct DiffLine {
        char kind;
        std::string text;
    };
    std::vector<DiffLine> lines;
    if (old_lines.size() <= 2000 && new_lines.size() <= 2000) {
        const std::size_t rows = old_lines.size() + 1;
        const std::size_t cols = new_lines.size() + 1;
        std::vector<std::uint32_t> lcs(rows * cols, 0);
        for (std::size_t i = old_lines.size(); i-- > 0;) {
            for (std::size_t j = new_lines.size(); j-- > 0;) {
                lcs[i * cols + j] = old_lines[i] == new_lines[j]
                    ? lcs[(i + 1) * cols + j + 1] + 1
                    : std::max(lcs[(i + 1) * cols + j], lcs[i * cols + j + 1]);
            }
        }
        std::size_t i = 0;
        std::size_t j = 0;
        while (i < old_lines.size() || j < new_lines.size()) {
            if (i < old_lines.size() && j < new_lines.size() && old_lines[i] == new_lines[j]) {
                lines.push_back({' ', old_lines[i++]});
                ++j;
            } else if (j < new_lines.size() &&
                       (i == old_lines.size() || lcs[i * cols + j + 1] >= lcs[(i + 1) * cols + j])) {
                lines.push_back({'+', new_lines[j++]});
            } else {
                lines.push_back({'-', old_lines[i++]});
            }
        }
    } else {
        for (const auto& line : old_lines) lines.push_back({'-', line});
        for (const auto& line : new_lines) lines.push_back({'+', line});
    }
    std::vector<bool> changed(lines.size(), false);
    for (std::size_t i = 0; i < lines.size(); ++i) changed[i] = lines[i].kind != ' ';
    std::vector<std::pair<std::size_t, std::size_t>> ranges;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (!changed[i]) continue;
        const std::size_t begin = i > 2 ? i - 2 : 0;
        std::size_t end = i + 1;
        while (end < lines.size() && end < i + 3) {
            if (changed[end]) end += 3;
            else ++end;
        }
        if (!ranges.empty() && begin <= ranges.back().second) ranges.back().second = end;
        else ranges.emplace_back(begin, end);
    }
    std::ostringstream out;
    const std::string display = ast::relative_display(root, path);
    out << "--- a/" << display << "\n+++ b/" << display << "\n";
    for (const auto& [begin, end] : ranges) {
        std::size_t old_start = 1;
        std::size_t new_start = 1;
        std::size_t old_count = 0;
        std::size_t new_count = 0;
        for (std::size_t i = 0; i < begin; ++i) {
            if (lines[i].kind != '+') ++old_start;
            if (lines[i].kind != '-') ++new_start;
        }
        for (std::size_t i = begin; i < end; ++i) {
            if (lines[i].kind != '+') ++old_count;
            if (lines[i].kind != '-') ++new_count;
        }
        out << "@@ -" << old_start << ',' << old_count << " +" << new_start << ',' << new_count << " @@\n";
        for (std::size_t i = begin; i < end; ++i) out << lines[i].kind << lines[i].text << '\n';
    }
    return out.str();
}

struct Backup {
    fs::path path;
    std::string before;
};

std::string timestamp(const char* format) {
    const auto now = std::chrono::system_clock::now();
    const std::time_t time = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &time);
#else
    localtime_r(&time, &tm);
#endif
    char buffer[32]{};
    std::strftime(buffer, sizeof(buffer), format, &tm);
    return buffer;
}

void cleanup_old_backups(std::int64_t keep_days) {
    if (keep_days <= 0 || keep_days > 36500) return;
    const auto root = platform::home_dir() / ".vibezoo-backup";
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return;
    const auto age = std::chrono::duration_cast<std::filesystem::file_time_type::duration>(
        std::chrono::duration<double>(static_cast<double>(keep_days) * 86400.0));
    const auto cutoff = std::filesystem::file_time_type::clock::now() - age;
    fs::directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    const fs::directory_iterator end;
    while (!ec && it != end) {
        const fs::directory_entry entry = *it;
        it.increment(ec);
        std::error_code entry_ec;
        if (entry.is_symlink(entry_ec) || !entry.is_directory(entry_ec)) continue;
        const auto modified = entry.last_write_time(entry_ec);
        if (!entry_ec && modified < cutoff) {
            (void)platform::move_to_recycle_bin(entry.path());
        }
    }
}

std::vector<Backup> commit_all(const std::vector<PendingEdit>& edits) {
    const auto home = platform::home_dir();
    const auto day = home / ".vibezoo-backup" / timestamp("%Y-%m-%d");
    const auto stamp = timestamp("%H-%M-%S");
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count();
    std::error_code ec;
    fs::create_directories(day, ec);
    if (ec) throw ToolError("cannot create backup directory: " + ec.message());
    std::vector<Backup> backups;
    for (std::size_t i = 0; i < edits.size(); ++i) {
        Backup backup;
        backup.path = day / platform::path_from_utf8(stamp + "_" +
                             platform::path_to_utf8(edits[i].path.stem()) + "_" +
                             std::to_string(edits[i].before.size()) + "_" +
                             std::to_string(ns + static_cast<long long>(i)) + ".bak");
        backup.before = edits[i].before;
        if (!platform::atomic_write_text(backup.path, backup.before)) {
            throw ToolError("backup failed for " + platform::path_to_utf8(edits[i].path));
        }
        backups.push_back(std::move(backup));
    }
    std::vector<std::size_t> written;
    for (std::size_t i = 0; i < edits.size(); ++i) {
        if (!platform::atomic_write_text(edits[i].path, edits[i].after)) {
            const std::string os_error = platform::last_os_error_text();
            std::string failure;
            for (std::size_t index : written) {
                if (!platform::atomic_write_text(edits[index].path, edits[index].before)) {
                    failure += "\nrollback failed: " + platform::path_to_utf8(edits[index].path);
                }
            }
            throw ToolError("atomic commit failed for " + platform::path_to_utf8(edits[i].path) +
                            ": " + os_error +
                            (failure.empty() ? "; originals restored" : "; rollback failed" + failure));
        }
        written.push_back(i);
    }
    cleanup_old_backups(settings::instance().refactor.backup_keep_days);
    return backups;
}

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

mcp::ToolResult patch_action(const mcp::json& args, const fs::path& root, bool dry_run) {
    const double fuzzy_threshold = settings::instance().refactor.fuzzy_threshold;
    std::vector<std::pair<fs::path, std::string>> raw;
    const auto edits_it = args.find("edits");
    if (edits_it != args.end() && !edits_it->is_null()) {
        if (!edits_it->is_array() || edits_it->empty()) throw ToolError("edits must be a non-empty array");
        for (const auto& edit : *edits_it) {
            if (!edit.is_object() || !edit.contains("path") || !edit.contains("diff") ||
                !edit["path"].is_string() || !edit["diff"].is_string()) {
                throw ToolError("each edit requires string path and diff");
            }
            raw.emplace_back(platform::path_from_utf8(edit["path"].get<std::string>()),
                             edit["diff"].get<std::string>());
        }
    } else {
        const auto path = arg_string(args, "path");
        const auto diff = arg_string(args, "diff");
        if (path.empty() || diff.empty()) throw ToolError("patch requires path+diff or edits[]");
        raw.emplace_back(path, diff);
    }
    // Keyed by the canonical WIDE path string (native()): narrow string()
    // would fold case and lose non-ASCII characters on Windows.
    std::map<std::wstring, PendingEdit> merged;
    std::string preview = "## Patch preview\n";
    for (const auto& [raw_path, raw_diff] : raw) {
        const fs::path path = confine_to_directory(root, raw_path);
        auto raw_opt = read_raw_bytes(path);
        if (!raw_opt) {
            std::error_code ec;
            if (!fs::exists(path, ec)) throw ToolError("file not found: " + platform::path_to_utf8(path));
            throw ToolError("cannot read patch target: " + platform::path_to_utf8(path));
        }
        // Raw original bytes including a UTF-8 BOM prefix, so backup/commit/
        // rollback stay byte-identical for BOM files.
        const std::string original = *raw_opt;
        const std::size_t bom_len = bom_prefix_length(original);
        const std::string original_body = original.substr(bom_len);
        const bool crlf = original_body.find("\r\n") != std::string::npos;
        auto& pending = merged[path.native()];
        pending.path = path;
        if (!pending.occurrences && pending.before.empty()) {
            pending.before = original;
            pending.after = original;
            pending.bom_len = bom_len;
            pending.crlf = crlf;
        }
        // Work on BOM-less text so line numbers / byte offsets and the AST
        // parse agree with the file content the user sees. Repeated edits to
        // the same path continue from the previous edit's body.
        const std::string pending_body = pending.after.substr(pending.bom_len);
        std::string current = normalize_newlines(pending_body);
        const auto blocks = parse_blocks(prepare_diff(raw_diff));
        std::size_t cursor = 0;
        for (std::size_t i = 0; i < blocks.size(); ++i) {
            std::string diagnostic;
            Match match;
            try {
                match = apply_block(path, current, blocks[i].search, blocks[i].replacement, cursor,
                                    fuzzy_threshold);
            } catch (const std::exception& e) {
                diagnostic = e.what();
            }
            if (match.similarity < fuzzy_threshold) {
                const double score = match.similarity;
                throw ToolError("patch block " + std::to_string(i + 1) + " failed for " + platform::path_to_utf8(path) +
                                " (similarity " + std::to_string(score) +
                                ", minimum " + std::to_string(fuzzy_threshold) + ")" + (diagnostic.empty() ? "" : ": " + diagnostic) +
                                "; no files written");
            }
            if (blocks[i].replacement.empty() && match.end < current.size() &&
                current[match.end] == '\n') {
                ++match.end;
            }
            const bool smart = std::any_of(blocks[i].search.begin(), blocks[i].search.end(), &ellipsis_line);
            const std::string replaced =
                replace_range(current, match.start, match.end, blocks[i].replacement,
                              smart ? std::optional<Match>(match) : std::nullopt);
            // Advance the cursor PAST the inserted text so later blocks cannot
            // match inside what this block just wrote.
            const std::size_t inserted = replaced.size() - (current.size() - (match.end - match.start));
            cursor = std::min(replaced.size(), match.start + inserted);
            current = std::move(replaced);
            ++pending.occurrences;
        }
        std::string after_body = restore_newlines(current, pending.crlf);
        pending.after = original.substr(0, pending.bom_len) + after_body;
        preview += "\n" + unified_diff(root, path, original, pending.after);
    }
    std::vector<PendingEdit> validated;
    std::size_t occurrences = 0;
    for (auto& [unused, edit] : merged) {
        (void)unused;
        if (edit.before == edit.after) continue;
        occurrences += edit.occurrences;
        validated.push_back(std::move(edit));
    }
    if (validated.empty()) return {"Patch matched; no content changes.\n", std::nullopt, "image/jpeg", false};
    if (!dry_run) {
        const auto backups = commit_all(validated);
        std::string text = "Patch committed atomically: " + std::to_string(validated.size()) +
                           " file(s), " + std::to_string(occurrences) + " block(s).\n";
        for (const auto& backup : backups) text += "- Backup: `" + platform::path_to_utf8(backup.path) + "`\n";
        return {std::move(text), std::nullopt, "image/jpeg", false};
    }
    preview += "\nValidated " + std::to_string(validated.size()) + " file(s), " +
               std::to_string(occurrences) + " block(s); dry run, no files written.\n";
    return {truncate_utf8(preview, 512 * 1024), std::nullopt, "image/jpeg", false};
}

bool valid_new_name(std::string_view name) {
    if (name.empty()) return false;
    const auto first = [](char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_' || c == '$'; };
    if (!first(name.front())) return false;
    return std::all_of(name.begin(), name.end(), [&](char c) {
        return first(c) || std::isdigit(static_cast<unsigned char>(c));
    });
}

mcp::ToolResult rename_action(const mcp::json& args, const fs::path& root, bool dry_run) {
    const auto symbol = arg_string(args, "symbol");
    const auto new_name = arg_string(args, "new_name");
    if (symbol.empty() || !valid_new_name(new_name)) throw ToolError("rename_symbol requires symbol and a valid new_name");
    const auto patterns = arg_string(args, "file_patterns");
    const auto files = ast::walk_workspace(root, patterns);
    auto& engine = ast::AstEngine::instance();
    std::vector<PendingEdit> edits;
    std::string preview = "## Rename preview\n";
    std::size_t total = 0;
    for (const auto& path : files) {
        const fs::path confined = confine_to_directory(root, path);
        auto hits = engine.find_identifier_nodes(confined, symbol);
        if (hits.empty()) continue;
        const auto before_opt = platform::read_file_text(confined, 8 * 1024 * 1024);
        if (!before_opt) continue;
        const auto raw_opt = read_raw_bytes(confined);
        if (!raw_opt) continue;
        const std::size_t bom_len = bom_prefix_length(*raw_opt);
        const std::string before_raw = *raw_opt;
        std::string after = *before_opt;
        std::sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) {
            return a.start_byte > b.start_byte;
        });
        std::uint32_t previous = static_cast<std::uint32_t>(after.size());
        for (const auto& hit : hits) {
            if (hit.end_byte > previous || hit.end_byte > after.size()) continue;
            after.replace(hit.start_byte, hit.end_byte - hit.start_byte, new_name);
            previous = hit.start_byte;
            ++total;
        }
        std::string after_raw = before_raw.substr(0, bom_len) + after;
        if (after_raw == before_raw) continue;
        edits.push_back({confined, before_raw, std::move(after_raw), hits.size()});
        preview += "\n" + unified_diff(root, confined, before_raw, edits.back().after);
    }
    if (edits.empty()) return {"Rename found 0 identifier occurrences.\n", std::nullopt, "image/jpeg", false};
    if (!dry_run) {
        const auto backups = commit_all(edits);
        std::string text = "Renamed `" + symbol + "` to `" + new_name + "`: " +
                           std::to_string(total) + " occurrence(s) in " +
                           std::to_string(edits.size()) + " file(s).\n";
        for (const auto& backup : backups) text += "- Backup: `" + platform::path_to_utf8(backup.path) + "`\n";
        return {std::move(text), std::nullopt, "image/jpeg", false};
    }
    preview += "\nRename `" + symbol + "` -> `" + new_name + "`: " + std::to_string(total) +
               " occurrence(s) in " + std::to_string(edits.size()) +
               " file(s); dry run, no files written.\n";
    return {truncate_utf8(preview, 512 * 1024), std::nullopt, "image/jpeg", false};
}

mcp::ToolResult run(const mcp::json& args, mcp::ServerContext& ctx) {
    const auto action = arg_string(args, "action");
    if (action != "patch" && action != "rename_symbol") {
        throw ToolError("invalid action '" + action + "' (expected patch, rename_symbol)");
    }
    const auto target = arg_string(args, "target_path");
    const auto root = resolve_workspace_root(target.empty() ? std::nullopt
                                                             : std::optional<std::string>(target));
    const bool dry_run = arg_bool(args, "dry_run", true);
    (void)ctx;
    return action == "patch" ? patch_action(args, root, dry_run) : rename_action(args, root, dry_run);
}

}  // namespace

mcp::ToolResult handle_refactor(const mcp::json& args, mcp::ServerContext& ctx) {
    return run(args, ctx);
}

static const bool _reg_refactor = mcp::ToolRegistry::instance().add("vz_refactor", &handle_refactor);

}  // namespace vibezoo::tools
