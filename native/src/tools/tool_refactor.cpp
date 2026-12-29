#include "tools/tool_refactor.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <ctime>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "ast/ast_engine.hpp"
#include "ast/workspace_walker.hpp"
#include "mcp/tool_schemas.hpp"
#include "platform/crypto_hash.hpp"
#include "platform/platform.hpp"
#include "settings.hpp"
#include "tools/tool_common.hpp"

namespace vibezoo::tools {
namespace {

using mcp::ToolError;
namespace fs = std::filesystem;

// Single VIBEZOO_HOME path rule (FUP-020): backups always live under
// platform::vibezoo_home() / ".vibezoo-backup".
fs::path backup_root_dir() {
    return platform::vibezoo_home() / ".vibezoo-backup";
}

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

void validate_text_bytes(std::string_view raw, const fs::path& path) {
    const bool utf16 = raw.size() >= 2 &&
        ((static_cast<unsigned char>(raw[0]) == 0xFF && static_cast<unsigned char>(raw[1]) == 0xFE) ||
         (static_cast<unsigned char>(raw[0]) == 0xFE && static_cast<unsigned char>(raw[1]) == 0xFF));
    if (utf16 || raw.find('\0') != std::string_view::npos) {
        throw ToolError("binary or UTF-16 files are not supported by vz_refactor: " +
                        platform::path_to_utf8(path));
    }
}

bool majority_crlf(std::string_view text) {
    std::size_t crlf = 0;
    std::size_t lf = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '\n') continue;
        if (i > 0 && text[i - 1] == '\r') ++crlf;
        else ++lf;
    }
    return crlf > lf;
}

std::string normalize_newlines(std::string_view text) {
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
    constexpr std::size_t kDpLineLimit = 4096;
    if (a.size() > kDpLineLimit || b.size() > kDpLineLimit) {
        std::size_t prefix = 0;
        const std::size_t limit = std::min({a.size(), b.size(), kDpLineLimit});
        while (prefix < limit && a[prefix] == b[prefix]) ++prefix;
        std::size_t suffix = 0;
        const std::size_t suffix_limit = std::min({a.size(), b.size(), kDpLineLimit});
        while (suffix < suffix_limit && suffix + prefix < a.size() && suffix + prefix < b.size() &&
               a[a.size() - 1 - suffix] == b[b.size() - 1 - suffix]) {
            ++suffix;
        }
        return std::min(1.0, (2.0 * static_cast<double>(prefix + suffix)) /
                         static_cast<double>(std::max(a.size(), b.size())));
    }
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
    bool ellipsis = false;
    std::vector<std::string> matched_lines;
};

struct Block {
    std::vector<std::string> search;
    std::vector<std::string> replacement;
    std::optional<std::size_t> start_line;
    std::optional<std::size_t> end_line;
};

using ModifiedSpan = std::pair<std::size_t, std::size_t>;

struct LineIndex {
    std::vector<std::string> lines;
    std::vector<std::size_t> offsets;
};

LineIndex index_lines(std::string_view text) {
    LineIndex index;
    std::size_t start = 0;
    while (start < text.size()) {
        index.offsets.push_back(start);
        const auto end = text.find('\n', start);
        if (end == std::string_view::npos) {
            index.lines.emplace_back(text.substr(start));
            break;
        }
        index.lines.emplace_back(text.substr(start, end - start));
        start = end + 1;
    }
    return index;
}

bool overlaps_modified(std::size_t start, std::size_t end,
                       const std::vector<ModifiedSpan>& modified) {
    for (const auto& [left, right] : modified) {
        if (start < right && end > left) return true;
    }
    return false;
}

std::size_t line_number_at(const LineIndex& index, std::size_t offset) {
    const auto it = std::upper_bound(index.offsets.begin(), index.offsets.end(), offset);
    return static_cast<std::size_t>(std::distance(index.offsets.begin(), it));
}

Match exact_match(const std::string& text, const std::string& needle, std::size_t cursor,
                  const std::optional<std::size_t>& start_line,
                  const std::optional<std::size_t>& end_line,
                  const std::vector<ModifiedSpan>& modified) {
    if (needle.empty() || cursor > text.size()) return {};
    const auto index = index_lines(text);
    if (index.offsets.empty()) return {};
    std::vector<std::pair<std::size_t, std::size_t>> ranges;
    if (start_line) {
        const std::size_t last = end_line.value_or(*start_line);
        const std::size_t low_line = std::min(index.lines.size(),
                                               *start_line > 21 ? *start_line - 21 : 1);
        const std::size_t anchor_end = std::max(*start_line, last);
        const std::size_t high_line = anchor_end >= index.lines.size() ? index.lines.size()
            : std::min(index.lines.size(), anchor_end + 20);
        ranges.emplace_back(index.offsets[low_line - 1], index.offsets[high_line - 1]);
    }
    ranges.emplace_back(cursor, text.size());
    ranges.emplace_back(0, text.size());
    std::set<std::pair<std::size_t, std::size_t>> seen;
    for (const auto& [range_begin, range_end] : ranges) {
        if (!seen.insert({range_begin, range_end}).second) continue;
        Match best;
        std::size_t best_distance = std::numeric_limits<std::size_t>::max();
        for (std::size_t pos = range_begin; pos <= range_end && pos + needle.size() <= text.size();) {
            const std::size_t offset = text.find(needle, pos);
            if (offset == std::string::npos || offset > range_end) break;
            const bool start_ok = offset == 0 || text[offset - 1] == '\n';
            const std::size_t after = offset + needle.size();
            const bool end_ok = after == text.size() || text[after] == '\n';
            if (start_ok && end_ok && !overlaps_modified(offset, after, modified)) {
                Match match;
                match.start = offset;
                match.end = after;
                match.similarity = 1.0;
                match.start_line = line_number_at(index, offset);
                match.end_line = match.start_line +
                    static_cast<std::size_t>(std::count(needle.begin(), needle.end(), '\n'));
                if (!start_line) return match;
                const std::size_t anchor_line = std::min(index.lines.size(), *start_line);
                const std::size_t distance = match.start_line > anchor_line
                    ? match.start_line - anchor_line : anchor_line - match.start_line;
                if (distance < best_distance) {
                    best = std::move(match);
                    best_distance = distance;
                }
            }
            pos = offset + 1;
        }
        if (best.similarity > 0.0) return best;
    }
    return {};
}

struct FuzzyBudget {
    std::size_t cells_left = 2000000;
    std::size_t windows_left = 2000;
    bool exhausted() const { return cells_left == 0 || windows_left == 0; }
    bool charge(std::size_t cells) {
        if (cells > cells_left) {
            cells_left = 0;
            return false;
        }
        cells_left -= cells;
        return true;
    }
};

Match fuzzy_match(const std::string& text, const std::vector<std::string>& search,
                  std::size_t cursor, double threshold,
                  const std::optional<std::size_t>& start_line,
                  const std::optional<std::size_t>& end_line,
                  const std::vector<ModifiedSpan>& modified) {
    if (search.empty() || cursor > text.size()) return {};
    const auto index = index_lines(text);
    if (index.lines.empty()) return {};
    const std::size_t margin = search.size() > 1 ? std::max<std::size_t>(2, search.size() / 3) : 0;
    const std::size_t low = search.size() > margin ? search.size() - margin : 1;
    const std::size_t high = search.size() + margin;
    std::vector<std::size_t> starts;
    if (start_line) {
        const std::size_t center = std::min(index.lines.size(), *start_line) - 1;
        const std::size_t radius = end_line
            ? std::max<std::size_t>(20, *end_line >= *start_line ? *end_line - *start_line + 20 : 20) : 20;
        starts.push_back(center > radius ? center - radius : 0);
    }
    const std::size_t cursor_line = line_number_at(index, cursor) - 1;
    starts.push_back(std::min(cursor_line, index.lines.size() - 1));
    starts.push_back(0);
    std::vector<std::size_t> ordered;
    for (const std::size_t start : starts) {
        if (ordered.empty() || ordered.back() != start) ordered.push_back(start);
    }
    std::size_t anchor = 0;
    for (std::size_t i = 1; i < search.size(); ++i) {
        if (trim_line(search[i]).size() > trim_line(search[anchor]).size()) anchor = i;
    }
    Match best;
    double best_distance = 1e100;
    FuzzyBudget budget;
    for (const std::size_t phase_start : ordered) {
        for (std::size_t start = phase_start; start < index.lines.size() && !budget.exhausted(); ++start) {
            const std::size_t filter_cells = std::min<std::size_t>(search[anchor].size(), 4096) *
                                             std::min<std::size_t>(index.lines[start].size(), 4096);
            if (!budget.charge(filter_cells)) return best;
            if (line_similarity(trim_line(index.lines[start]), trim_line(search[anchor])) < 0.70) continue;
            for (std::size_t count = low; count <= high && start + count <= index.lines.size(); ++count) {
                if (budget.exhausted()) break;
                std::size_t window_cells = 0;
                for (std::size_t k = 0; k < count && k < search.size(); ++k) {
                    const std::size_t candidate_size = index.lines[start + k].size();
                    const std::size_t charged_size = std::min<std::size_t>(candidate_size, 4096);
                    const std::size_t cells = std::min<std::size_t>(search[k].size(), 4096) * charged_size;
                    if (cells > std::numeric_limits<std::size_t>::max() - window_cells) {
                        window_cells = std::numeric_limits<std::size_t>::max();
                        break;
                    }
                    window_cells += cells;
                }
                if (!budget.charge(window_cells)) return best;
                --budget.windows_left;
                std::vector<std::string> candidate(index.lines.begin() + static_cast<std::ptrdiff_t>(start),
                                                   index.lines.begin() + static_cast<std::ptrdiff_t>(start + count));
                const double score = line_set_similarity(search, candidate);
                if (score < threshold) continue;
                // Reject prefix collisions: if every non-empty compared line is
                // either exact or a strict prefix of the candidate line with
                // extra non-whitespace content (e.g. "return 1" vs
                // "    return 123;"), this is a different statement, not a
                // fuzzy match.
                {
                    auto trim_ws = [](std::string_view sv) {
                        while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
                            sv.remove_prefix(1);
                        }
                        while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t')) {
                            sv.remove_suffix(1);
                        }
                        return sv;
                    };
                    std::size_t non_empty_compared = 0;
                    std::size_t prefix_mismatches = 0;
                    std::size_t exact_matches = 0;
                    for (std::size_t k = 0; k < search.size() && k < candidate.size(); ++k) {
                        const std::string_view s = trim_ws(search[k]);
                        if (s.empty()) continue;
                        ++non_empty_compared;
                        const std::string_view c = trim_ws(candidate[k]);
                        if (c == s) {
                            ++exact_matches;
                            continue;
                        }
                        if (c.size() > s.size() && c.compare(0, s.size(), s) == 0) {
                            const std::string_view extra = trim_ws(c.substr(s.size()));
                            const bool numeric_extension =
                                !s.empty() && !extra.empty() &&
                                std::isdigit(static_cast<unsigned char>(s.back())) &&
                                std::isdigit(static_cast<unsigned char>(extra.front()));
                            if (!extra.empty() && extra != ";" &&
                                (numeric_extension || extra.size() > 1)) {
                                ++prefix_mismatches;
                            }
                        }
                    }
                    if (non_empty_compared > 0 && prefix_mismatches > 0 &&
                        exact_matches + prefix_mismatches == non_empty_compared) {
                        continue;
                    }
                }
                const std::size_t begin = index.offsets[start];
                const std::size_t end = begin + join_lines(candidate).size();
                if (overlaps_modified(begin, end, modified)) continue;
                const std::size_t target = start_line
                    ? index.offsets[std::min(index.lines.size(), *start_line) - 1] : cursor;
                const double distance = static_cast<double>(begin < target ? target - begin : begin - target);
                if (score > best.similarity + 1e-9 ||
                    (std::abs(score - best.similarity) < 1e-9 && distance < best_distance)) {
                    best.start = begin;
                    best.end = end;
                    best.start_line = start + 1;
                    best.end_line = start + candidate.size();
                    best.similarity = score;
                    best.matched_lines = std::move(candidate);
                    best_distance = distance;
                }
            }
        }
    }
    return best;
}

Match find_match(const std::string& text, const std::vector<std::string>& search,
                 std::size_t cursor, double threshold,
                 const std::optional<std::size_t>& start_line,
                 const std::optional<std::size_t>& end_line,
                 const std::vector<ModifiedSpan>& modified) {
    Match match = exact_match(text, join_lines(search), cursor, start_line, end_line, modified);
    if (match.similarity > 0.0) return match;
    match = fuzzy_match(text, search, cursor, threshold, start_line, end_line, modified);
    if (match.similarity >= threshold) return match;
    if (cursor != 0) {
        Match from_start = fuzzy_match(text, search, 0, threshold, start_line, end_line, modified);
        if (from_start.similarity > match.similarity) return from_start;
    }
    return match;
}

bool ellipsis_line(const std::string& line) {
    static const std::regex pattern(
        R"(^\s*(?:(?://|#)\s*\.{3}(?:\s+[^/\\].*)?|/\*\s*\.{3}(?:\s+[^/\\].*)?\*/)\s*$)");
    return std::regex_match(line, pattern);
}

struct ScopeIdentity {
    std::uint32_t start = 0;
    std::uint32_t end = 0;
    std::string name;
    bool found = false;
};

bool is_scope_node(TSNode node) {
    const std::string_view type = ts_node_type(node);
    static const std::set<std::string_view> types = {
        "function_declaration", "function_definition", "function_item", "method_definition",
        "method_declaration", "method_invocation", "arrow_function", "function_expression",
        "function", "generator_function", "generator_function_declaration",
        "class_declaration", "class_definition", "class_specifier", "interface_declaration",
        "trait_item", "impl_item", "namespace_definition", "module"
    };
    return types.contains(type);
}

std::string scope_name(TSNode node, std::string_view source) {
    TSNode name = ts_node_child_by_field_name(node, "name", 4);
    if (ts_node_is_null(name)) {
        const std::uint32_t count = ts_node_named_child_count(node);
        for (std::uint32_t i = 0; i < count; ++i) {
            TSNode child = ts_node_named_child(node, i);
            const std::string_view type = ts_node_type(child);
            if (type == "identifier" || type == "property_identifier" ||
                type == "field_identifier" || type == "type_identifier") {
                name = child;
                break;
            }
        }
    }
    if (ts_node_is_null(name)) return {};
    const auto start = ts_node_start_byte(name);
    const auto end = ts_node_end_byte(name);
    if (end < start || end > source.size()) return {};
    return std::string(source.substr(start, end - start));
}

TSNode unwrap_declaration_scope(TSNode decl, std::size_t probe_offset) {
    TSNode found{};
    std::size_t count_found = 0;
    std::size_t declarator_count = 0;
    const std::uint32_t count = ts_node_named_child_count(decl);
    for (std::uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_named_child(decl, i);
        if (std::string_view(ts_node_type(child)) != "variable_declarator") continue;
        ++declarator_count;
        const TSNode value = ts_node_child_by_field_name(child, "value", 5);
        if (ts_node_is_null(value)) continue;
        const std::string_view vt = ts_node_type(value);
        if (vt == "arrow_function" || vt == "function_expression" ||
            vt == "function" || vt == "generator_function") {
            found = value;
            ++count_found;
        }
    }
    if (count_found != 1) return {};
    const auto start = ts_node_start_byte(found);
    const auto end = ts_node_end_byte(found);
    return declarator_count == 1 || (probe_offset >= start && probe_offset <= end) ? found
                                                                                  : TSNode{};
}

TSNode wrapped_scope_declaration(TSNode wrapper, std::size_t probe_offset) {
    const std::uint32_t count = ts_node_named_child_count(wrapper);
    for (std::uint32_t i = 0; i < count; ++i) {
        TSNode child = ts_node_named_child(wrapper, i);
        if (is_scope_node(child)) return child;
        const std::string_view ct = ts_node_type(child);
        if (ct == "lexical_declaration" || ct == "variable_declaration") {
            TSNode unwrapped = unwrap_declaration_scope(child, probe_offset);
            if (!ts_node_is_null(unwrapped)) return unwrapped;
        }
    }
    return {};
}

ScopeIdentity enclosing_scope_identity(const fs::path& path, const std::string& text,
                                      std::size_t line_1based) {
    auto& engine = ast::AstEngine::instance();
    const auto snap = engine.snapshot(path, text);
    if (!snap) throw ToolError("cannot verify ellipsis AST scope for " + platform::path_to_utf8(path));
    const auto index = index_lines(text);
    if (line_1based == 0 || line_1based > index.lines.size()) {
        throw ToolError("cannot verify ellipsis AST scope line " + std::to_string(line_1based));
    }
    const std::size_t line_index = line_1based - 1;
    std::size_t column = 0;
    while (column < index.lines[line_index].size() &&
           (index.lines[line_index][column] == ' ' || index.lines[line_index][column] == '\t')) {
        ++column;
    }
    const std::size_t probe_offset = index.offsets[line_index] + column;
    TSPoint point{static_cast<std::uint32_t>(line_index), static_cast<std::uint32_t>(column)};
    TSPoint point_end = point;
    if (column < index.lines[line_index].size()) ++point_end.column;
    TSNode node = ts_node_descendant_for_point_range(snap.root(), point, point_end);
    while (!ts_node_is_null(node)) {
        const std::string_view type = ts_node_type(node);
        if (type == "export_statement" || type == "decorated_definition") {
            TSNode declaration = wrapped_scope_declaration(node, probe_offset);
            if (!ts_node_is_null(declaration)) {
                return {ts_node_start_byte(declaration), ts_node_end_byte(declaration),
                        scope_name(declaration, *snap.text), true};
            }
        }
        if (type == "lexical_declaration" || type == "variable_declaration") {
            TSNode unwrapped = unwrap_declaration_scope(node, probe_offset);
            if (!ts_node_is_null(unwrapped)) {
                return {ts_node_start_byte(unwrapped), ts_node_end_byte(unwrapped),
                        scope_name(unwrapped, *snap.text), true};
            }
        }
        if (is_scope_node(node)) {
            return {ts_node_start_byte(node), ts_node_end_byte(node),
                    scope_name(node, *snap.text), true};
        }
        node = ts_node_parent(node);
    }
    return {};
}

Match apply_block(const fs::path& path, const std::string& text, const Block& block,
                  std::size_t cursor, double fuzzy_threshold,
                  const std::vector<ModifiedSpan>& modified) {
    const std::string needle = join_lines(block.search);
    Match match = exact_match(text, needle, cursor, block.start_line, block.end_line, modified);
    if (match.similarity > 0.0) return match;
    const auto marker_count = static_cast<std::size_t>(
        std::count_if(block.search.begin(), block.search.end(), &ellipsis_line));
    if (marker_count == 0) {
        return find_match(text, block.search, cursor, fuzzy_threshold,
                          block.start_line, block.end_line, modified);
    }
    if (marker_count != 1) {
        throw ToolError("multiple ellipsis markers in one SEARCH block are not supported");
    }
    const auto replacement_markers = static_cast<std::size_t>(
        std::count_if(block.replacement.begin(), block.replacement.end(), &ellipsis_line));
    if (replacement_markers != 1) {
        throw ToolError("ellipsis SEARCH block requires a matching ellipsis placeholder in REPLACE");
    }
    const auto marker = std::find_if(block.search.begin(), block.search.end(), &ellipsis_line);
    const std::vector<std::string> prefix(block.search.begin(), marker);
    const std::vector<std::string> suffix(std::next(marker), block.search.end());
    if (prefix.empty() || suffix.empty()) return {};
    const Match prefix_match = find_match(text, prefix, cursor, 0.70,
                                          block.start_line, block.end_line, modified);
    if (prefix_match.similarity < 0.70) return prefix_match;
    std::size_t suffix_cursor = prefix_match.end;
    if (suffix_cursor < text.size() && text[suffix_cursor] == '\n') ++suffix_cursor;
    const auto suffix_anchor = block.start_line
        ? std::optional<std::size_t>(*block.start_line + prefix.size()) : std::nullopt;
    const Match suffix_match = find_match(text, suffix, suffix_cursor, fuzzy_threshold,
                                          suffix_anchor, block.end_line, modified);
    if (suffix_match.similarity < fuzzy_threshold || suffix_match.start < prefix_match.end) {
        return suffix_match.similarity >= fuzzy_threshold ? Match{} : suffix_match;
    }
    const ScopeIdentity header_scope = enclosing_scope_identity(path, text, prefix_match.end_line);
    const ScopeIdentity footer_scope = enclosing_scope_identity(path, text, suffix_match.start_line);
    if (header_scope.found != footer_scope.found ||
        (header_scope.found && (header_scope.start != footer_scope.start ||
                                header_scope.end != footer_scope.end ||
                                header_scope.name != footer_scope.name))) {
        throw ToolError("ellipsis crosses AST scope boundary in " + platform::path_to_utf8(path) +
                        " at lines " + std::to_string(prefix_match.end_line) + " and " +
                        std::to_string(suffix_match.start_line) + " (" +
                        std::to_string(header_scope.start) + ":" + std::to_string(header_scope.end) + " " +
                        header_scope.name + " vs " + std::to_string(footer_scope.start) + ":" +
                        std::to_string(footer_scope.end) + " " + footer_scope.name + ")");
    }
    match.start = prefix_match.start;
    match.end = suffix_match.end;
    match.start_line = prefix_match.start_line;
    match.end_line = suffix_match.end_line;
    match.similarity = 1.0;
    match.ellipsis = true;
    std::size_t body_begin = prefix_match.end;
    if (body_begin < text.size() && text[body_begin] == '\n') ++body_begin;
    const std::size_t body_end = std::max(body_begin, suffix_match.start);
    match.matched_lines = split_lines(text.substr(body_begin, body_end - body_begin));
    return match;
}

// A Roo-style header separator: three or more '-' and nothing else.
bool is_dash_separator(const std::string& line) {
    if (line.size() < 3) return false;
    for (const char c : line) {
        if (c != '-') return false;
    }
    return true;
}

std::optional<std::size_t> parse_line_number(std::string_view line) {
    std::size_t value = 0;
    const char* begin = line.data();
    const char* end = begin + line.size();
    const auto result = std::from_chars(begin, end, value);
    if (result.ec != std::errc{} || result.ptr != end || value == 0) return std::nullopt;
    return value;
}

std::string prepare_diff(std::string diff) {
    diff = normalize_newlines(diff);
    if (!diff.starts_with("<<<<<<< SEARCH\\n")) return diff;
    std::string out;
    for (std::size_t i = 0; i < diff.size(); ++i) {
        if (diff[i] != '\\') {
            out.push_back(diff[i]);
            continue;
        }
        std::size_t run = 0;
        while (i + run < diff.size() && diff[i + run] == '\\') ++run;
        if (run % 2 == 1 && i + run < diff.size() && diff[i + run] == 'n') {
            out.append(run - 1, '\\');
            out.push_back('\n');
            i += run;
        } else {
            out.append(run, '\\');
            i += run - 1;
        }
    }
    return out;
}

std::vector<Block> parse_blocks(const std::string& diff) {
    const auto lines = split_lines(diff);
    std::vector<Block> blocks;
    std::size_t update_headers = 0;
    for (const auto& line : lines) {
        if (trim_line(line).starts_with("*** Update File:")) ++update_headers;
    }
    if (update_headers > 1) {
        throw ToolError("multi-file '*** Update File:' diff must be passed via edits[]");
    }
    std::size_t i = 0;
    while (i < lines.size()) {
        const std::string trimmed = trim_line(lines[i]);
        if (trimmed == "<<<<<<< SEARCH") {
            Block block;
            ++i;
            std::size_t probe = i;
            while (probe < lines.size()) {
                const std::string header = trim_line(lines[probe]);
                if (header.starts_with(":start_line:")) {
                    block.start_line = parse_line_number(std::string_view(header).substr(12));
                } else if (header.starts_with(":end_line:")) {
                    block.end_line = parse_line_number(std::string_view(header).substr(10));
                } else {
                    break;
                }
                ++probe;
            }
            if (probe > i && probe < lines.size() && is_dash_separator(trim_line(lines[probe]))) {
                i = probe + 1;
            }
            while (i < lines.size() && trim_line(lines[i]) != "=======") {
                if (trim_line(lines[i]) == ">>>>>>> REPLACE") {
                    throw ToolError("patch block missing =======");
                }
                block.search.push_back(lines[i++]);
            }
            if (i == lines.size()) throw ToolError("patch block missing =======");
            ++i;
            while (i < lines.size() && trim_line(lines[i]) != ">>>>>>> REPLACE") {
                block.replacement.push_back(lines[i++]);
            }
            if (i == lines.size()) throw ToolError("patch block missing >>>>>>> REPLACE");
            ++i;
            blocks.push_back(std::move(block));
        } else if (trimmed.starts_with("*** Update File:")) {
            ++i;
            while (i < lines.size()) {
                const std::string line = trim_line(lines[i]);
                if (line.starts_with("*** ") || line == "<<<<<<< SEARCH") break;
                if (lines[i].starts_with("@@") || lines[i] == "\\ No newline at end of file") {
                    ++i;
                    continue;
                }
                if (lines[i].empty() ||
                    (lines[i].front() != ' ' && lines[i].front() != '+' &&
                     lines[i].front() != '-')) {
                    ++i;
                    continue;
                }
                Block block;
                std::size_t trailing_empty = 0;
                while (i < lines.size()) {
                    const std::string hunk_line = trim_line(lines[i]);
                    if (hunk_line.starts_with("*** ") || hunk_line == "<<<<<<< SEARCH" ||
                        lines[i].starts_with("@@")) {
                        break;
                    }
                    if (lines[i] == "\\ No newline at end of file") {
                        ++i;
                        continue;
                    }
                    if (lines[i].empty()) {
                        block.search.emplace_back();
                        block.replacement.emplace_back();
                        ++trailing_empty;
                    } else {
                        const char prefix = lines[i].front();
                        if (prefix != ' ' && prefix != '+' && prefix != '-') break;
                        const std::string body = lines[i].substr(1);
                        if (prefix == ' ' || prefix == '-') block.search.push_back(body);
                        if (prefix == ' ' || prefix == '+') block.replacement.push_back(body);
                        trailing_empty = 0;
                    }
                    ++i;
                }
                while (trailing_empty > 0 && !block.search.empty() && !block.replacement.empty() &&
                       block.search.back().empty() && block.replacement.back().empty()) {
                    block.search.pop_back();
                    block.replacement.pop_back();
                    --trailing_empty;
                }
                if (!block.search.empty() || !block.replacement.empty()) blocks.push_back(std::move(block));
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
        const auto markers = static_cast<std::size_t>(
            std::count_if(replacement.begin(), replacement.end(), &ellipsis_line));
        if (markers != 1) {
            throw ToolError("ellipsis SEARCH block requires a matching ellipsis placeholder in REPLACE");
        }
        std::vector<std::string> rebuilt;
        for (const auto& line : replacement) {
            if (ellipsis_line(line)) {
                rebuilt.insert(rebuilt.end(), ellipsis->matched_lines.begin(),
                               ellipsis->matched_lines.end());
            } else {
                rebuilt.push_back(line);
            }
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
    const auto root = backup_root_dir();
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

fs::path refactor_lock_path(const fs::path& root) {
    const auto digest = crypto::sha256(platform::path_to_utf8(root));
    const std::string key = crypto::hex_encode(digest.data(), digest.size()).substr(0, 12);
    return platform::vibezoo_home() / ("refactor_" + key + ".lock");
}

std::vector<Backup> commit_all(const std::vector<PendingEdit>& edits, const fs::path& root) {
    const auto lock_dir = platform::vibezoo_home();
    std::error_code ec;
    fs::create_directories(lock_dir, ec);
    if (ec) throw ToolError("cannot create refactor lock directory: " + ec.message());
    platform::FileLock lock(refactor_lock_path(root), 500);
    if (!lock.acquired()) throw ToolError("cannot acquire workspace refactor lock");
    for (const auto& edit : edits) {
        const auto current = read_raw_bytes(edit.path);
        if (!current || *current != edit.before) {
            throw ToolError("file modified concurrently during refactor; aborting: " +
                            platform::path_to_utf8(edit.path));
        }
    }
    const auto day = backup_root_dir() / timestamp("%Y-%m-%d");
    const auto stamp = timestamp("%H-%M-%S");
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count();
    fs::create_directories(day, ec);
    if (ec) throw ToolError("cannot create backup directory: " + ec.message());
    std::vector<Backup> backups;
    for (std::size_t i = 0; i < edits.size(); ++i) {
        Backup backup;
        const auto digest = crypto::sha256(ast::relative_display(root, edits[i].path));
        const std::string path_hash = crypto::hex_encode(digest.data(), digest.size()).substr(0, 12);
        backup.path = day / platform::path_from_utf8(stamp + "_" +
                             platform::path_to_utf8(edits[i].path.stem()) + "_" + path_hash +
                             platform::path_to_utf8(edits[i].path.extension()) + "_" +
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
        raw.emplace_back(platform::path_from_utf8(path), diff);
    }
    // Keyed by fs::path::string_type (wide on Windows, UTF-8 string on POSIX)
    // to preserve case and non-ASCII characters without platform-specific types.
    std::map<fs::path::string_type, PendingEdit> merged;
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
        validate_text_bytes(original, path);
        const std::size_t bom_len = bom_prefix_length(original);
        const std::string original_body = original.substr(bom_len);
        const bool crlf = majority_crlf(original_body);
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
        std::vector<ModifiedSpan> modified;
        for (std::size_t i = 0; i < blocks.size(); ++i) {
            std::string diagnostic;
            Match match;
            try {
                match = apply_block(path, current, blocks[i], cursor, fuzzy_threshold, modified);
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
            const bool start_ok = match.start == 0 || current[match.start - 1] == '\n';
            const bool end_ok = match.end == current.size() || current[match.end] == '\n';
            if (blocks[i].replacement.empty() && start_ok && end_ok &&
                match.end < current.size() && current[match.end] == '\n') {
                ++match.end;
            }
            const std::size_t old_match_end = match.end;
            const std::string replaced =
                replace_range(current, match.start, match.end, blocks[i].replacement,
                              match.ellipsis ? std::optional<Match>(match) : std::nullopt);
            const std::ptrdiff_t delta =
                static_cast<std::ptrdiff_t>(replaced.size()) -
                static_cast<std::ptrdiff_t>(current.size());
            if (delta != 0) {
                for (auto& span : modified) {
                    if (span.first >= old_match_end) {
                        span.first = static_cast<std::size_t>(
                            static_cast<std::ptrdiff_t>(span.first) + delta);
                        span.second = static_cast<std::size_t>(
                            static_cast<std::ptrdiff_t>(span.second) + delta);
                    }
                }
            }
            const std::size_t inserted =
                replaced.size() - (current.size() - (old_match_end - match.start));
            const std::size_t new_end = std::min(replaced.size(), match.start + inserted);
            modified.emplace_back(match.start, std::max(new_end, match.start + 1));
            cursor = new_end;
            current = std::move(replaced);
            ++pending.occurrences;
        }
        std::string after_body = restore_newlines(current, pending.crlf);
        pending.after = original.substr(0, pending.bom_len) + after_body;
    }
    std::vector<PendingEdit> validated;
    std::size_t occurrences = 0;
    for (auto& [unused, edit] : merged) {
        (void)unused;
        if (edit.before == edit.after) continue;
        occurrences += edit.occurrences;
        preview += "\n" + unified_diff(root, edit.path,
                                       normalize_newlines(edit.before.substr(edit.bom_len)),
                                       normalize_newlines(edit.after.substr(edit.bom_len)));
        validated.push_back(std::move(edit));
    }
    if (validated.empty()) return {"Patch matched; no content changes.\n", std::nullopt, "", false};
    if (!dry_run) {
        const auto backups = commit_all(validated, root);
        std::string text = "Patch committed atomically: " + std::to_string(validated.size()) +
                           " file(s), " + std::to_string(occurrences) + " block(s).\n";
        for (const auto& backup : backups) text += "- Backup: `" + platform::path_to_utf8(backup.path) + "`\n";
        return {std::move(text), std::nullopt, "", false};
    }
    preview += "\nValidated " + std::to_string(validated.size()) + " file(s), " +
               std::to_string(occurrences) + " block(s); dry run, no files written.\n";
    return {truncate_utf8(preview, 512 * 1024), std::nullopt, "", false};
}

bool valid_new_name(std::string_view name, ast::Grammar grammar) {
    if (name.empty()) return false;
    const bool allow_dollar = grammar == ast::Grammar::kTypescript ||
                              grammar == ast::Grammar::kTsx ||
                              grammar == ast::Grammar::kJavascript;
    const auto identifier_start = [allow_dollar](char c) {
        return std::isalpha(static_cast<unsigned char>(c)) || c == '_' ||
               (c == '$' && allow_dollar);
    };
    if (!identifier_start(name.front())) return false;
    if (!std::all_of(name.begin(), name.end(), [&](char c) {
            return identifier_start(c) || std::isdigit(static_cast<unsigned char>(c));
        })) {
        return false;
    }
    static const std::set<std::string_view> common = {
        "return", "if", "else", "for", "while", "class", "struct", "enum", "import",
        "export", "default", "null", "true", "false"
    };
    static const std::map<ast::Grammar, std::set<std::string_view>> language_keywords = {
        {ast::Grammar::kPython, {"def", "lambda", "None", "True", "False", "and", "or", "not",
                                 "in", "is", "async", "await", "yield", "pass", "with", "from"}},
        {ast::Grammar::kGo, {"func", "package", "defer", "go", "map", "chan", "select", "range",
                             "type", "interface", "fallthrough"}},
        {ast::Grammar::kRust, {"fn", "impl", "match", "trait", "mod", "pub", "mut", "ref", "move",
                               "self", "Self", "loop", "where", "use", "crate", "as", "const"}},
        {ast::Grammar::kCpp, {"namespace", "template", "virtual", "operator", "using", "typedef",
                              "friend", "inline", "constexpr", "auto", "void", "int", "double",
                              "char", "bool", "new", "delete", "this", "try", "catch", "throw"}},
        {ast::Grammar::kTypescript, {"function", "var", "let", "interface", "type", "extends",
                                     "implements", "async", "await", "yield", "case", "switch"}},
        {ast::Grammar::kTsx, {"function", "var", "let", "interface", "type", "extends",
                              "implements", "async", "await", "yield", "case", "switch"}},
        {ast::Grammar::kJavascript, {"function", "var", "let", "case", "switch", "async",
                                     "await", "yield", "typeof", "instanceof", "in", "of"}}
    };
    if (common.contains(name)) {
        throw ToolError("new_name is a reserved keyword in target language");
    }
    const auto language = language_keywords.find(grammar);
    if (language != language_keywords.end() && language->second.contains(name)) {
        throw ToolError("new_name is a reserved keyword in target language");
    }
    return true;
}

struct RenameCounts {
    std::size_t member_skipped = 0;
    std::size_t shadow_skipped = 0;
    std::size_t shorthand_rewritten = 0;
    std::size_t import_aliased = 0;
    std::size_t import_skipped = 0;
};

std::string rename_notes(const RenameCounts& counts) {
    std::string notes;
    if (counts.member_skipped > 0) {
        notes += "- skipped " + std::to_string(counts.member_skipped) +
                 " member/key occurrences (use a member-aware rename)\n";
    }
    if (counts.shadow_skipped > 0) {
        notes += "- skipped " + std::to_string(counts.shadow_skipped) +
                 " shadowed inner-scope occurrence(s)\n";
    }
    if (counts.shorthand_rewritten > 0) {
        notes += "- rewrote " + std::to_string(counts.shorthand_rewritten) +
                 " shorthand property occurrence(s) to `key: newName` (keys preserved)\n";
    }
    if (counts.import_aliased > 0) {
        notes += "- aliased " + std::to_string(counts.import_aliased) +
                 " external import specifier(s) to keep the imported name bound\n";
    }
    if (counts.import_skipped > 0) {
        notes += "- skipped " + std::to_string(counts.import_skipped) +
                 " import specifier occurrence(s) that cannot be aliased safely\n";
    }
    return notes;
}

struct ImportSpecifierInfo {
    bool located = false;
    bool external = false;
    bool is_local_alias = false;
    bool has_alias = false;
};

// Inspects the import_specifier around a hit: whether the hit is the local
// binding (the name itself, or an existing `as` alias) and whether the module
// is external (non-relative). A non-relative import binds a remote export name,
// so renaming the local symbol requires an `as` alias instead of a bare swap.
ImportSpecifierInfo inspect_import_specifier(const ast::AstEngine::Snapshot& snap,
                                             const ast::SymbolHit& hit) {
    ImportSpecifierInfo info;
    if (!snap) return info;
    TSNode node = ts_node_named_descendant_for_byte_range(snap.root(), hit.start_byte, hit.end_byte);
    while (!ts_node_is_null(node) &&
           (ts_node_start_byte(node) != hit.start_byte || ts_node_end_byte(node) != hit.end_byte)) {
        node = ts_node_parent(node);
    }
    if (ts_node_is_null(node)) return info;
    const TSNode specifier = ts_node_parent(node);
    if (ts_node_is_null(specifier) ||
        std::string_view(ts_node_type(specifier)) != "import_specifier") {
        return info;
    }
    const TSNode name_node = ts_node_child_by_field_name(specifier, "name", 4);
    const TSNode alias_node = ts_node_child_by_field_name(specifier, "alias", 5);
    if (ts_node_is_null(name_node)) return info;
    info.located = true;
    info.has_alias = !ts_node_is_null(alias_node);
    info.is_local_alias = info.has_alias &&
                          ts_node_start_byte(alias_node) == hit.start_byte &&
                          ts_node_end_byte(alias_node) == hit.end_byte;
    std::string module;
    for (TSNode statement = ts_node_parent(specifier); !ts_node_is_null(statement);
         statement = ts_node_parent(statement)) {
        if (std::string_view(ts_node_type(statement)) != "import_statement") continue;
        const TSNode source = ts_node_child_by_field_name(statement, "source", 6);
        if (!ts_node_is_null(source)) {
            const auto start = ts_node_start_byte(source);
            const auto end = ts_node_end_byte(source);
            if (end >= start && end <= snap.text->size()) {
                module = snap.text->substr(start, end - start);
            }
        }
        break;
    }
    if (module.size() >= 2 && (module.front() == '\'' || module.front() == '"' ||
                               module.front() == '`') && module.back() == module.front()) {
        module = module.substr(1, module.size() - 2);
    }
    info.external = !module.empty() && module.front() != '.';
    return info;
}

struct PlannedRename {
    std::uint32_t start = 0;
    std::uint32_t end = 0;
    std::string replacement;
};

enum class ImportBinding {
    kNone,          // not inside an import construct
    kLocalBinding,  // local name the import introduces: rename in place
    kExternalName,  // external module export: alias with `as` or skip
    kRemoteName,    // remote module/name that must not be rewritten
};

TSNode identifier_node_at(const ast::AstEngine::Snapshot& snap, const ast::SymbolHit& hit) {
    TSNode node = ts_node_named_descendant_for_byte_range(snap.root(), hit.start_byte, hit.end_byte);
    while (!ts_node_is_null(node) &&
           (ts_node_start_byte(node) != hit.start_byte || ts_node_end_byte(node) != hit.end_byte)) {
        node = ts_node_parent(node);
    }
    return node;
}

bool node_within(TSNode outer, TSNode inner) {
    return !ts_node_is_null(outer) && !ts_node_is_null(inner) &&
           ts_node_start_byte(outer) <= ts_node_start_byte(inner) &&
           ts_node_end_byte(outer) >= ts_node_end_byte(inner);
}

// TS/JS import specifiers carry node_kind == "import_specifier"; the Python,
// Go and Rust grammars have no such node, so classify their import hits from
// the AST shape. Relative imports point at a workspace module that the same
// rename pass rewrites, so in-place renaming stays correct; absolute/external
// import names belong to another module and are aliased or skipped.
ImportBinding classify_import_binding(const ast::AstEngine::Snapshot& snap,
                                      const ast::SymbolHit& hit,
                                      std::string_view symbol,
                                      ast::Grammar grammar) {
    if (!snap) return ImportBinding::kNone;
    const TSNode node = identifier_node_at(snap, hit);
    if (ts_node_is_null(node)) return ImportBinding::kNone;
    const auto type_of = [](TSNode n) { return std::string_view(ts_node_type(n)); };
    const auto within_field = [&](TSNode owner, const char* field, std::uint32_t field_len) {
        return node_within(ts_node_child_by_field_name(owner, field, field_len), node);
    };
    for (TSNode ancestor = ts_node_parent(node), child = node; !ts_node_is_null(ancestor);
         child = ancestor, ancestor = ts_node_parent(ancestor)) {
        const std::string_view type = type_of(ancestor);
        if (grammar == ast::Grammar::kPython) {
            if (type == "aliased_import") {
                return within_field(ancestor, "alias", 5) ? ImportBinding::kLocalBinding
                                                          : ImportBinding::kRemoteName;
            }
            if (type == "import_from_statement") {
                if (within_field(ancestor, "module_name", 11)) return ImportBinding::kRemoteName;
                bool relative = false;
                for (std::uint32_t i = 0; i < ts_node_named_child_count(ancestor); ++i) {
                    if (type_of(ts_node_named_child(ancestor, i)) == "relative_import") relative = true;
                }
                if (relative) return ImportBinding::kLocalBinding;
                const auto start = ts_node_start_byte(child);
                const auto end = ts_node_end_byte(child);
                const bool simple_name = type_of(child) == "dotted_name" && end >= start &&
                                         end <= snap.text->size() &&
                                         snap.text->substr(start, end - start) == symbol;
                return simple_name ? ImportBinding::kExternalName : ImportBinding::kRemoteName;
            }
            if (type == "import_statement") return ImportBinding::kRemoteName;
        } else if (grammar == ast::Grammar::kGo) {
            if (type == "import_spec") {
                return within_field(ancestor, "name", 4) ? ImportBinding::kLocalBinding
                                                         : ImportBinding::kRemoteName;
            }
        } else if (grammar == ast::Grammar::kRust) {
            if (type == "use_as_clause") {
                return within_field(ancestor, "alias", 5) ? ImportBinding::kLocalBinding
                                                          : ImportBinding::kRemoteName;
            }
            if (type == "use_declaration") {
                const auto start = ts_node_start_byte(ancestor);
                if (start > hit.start_byte || hit.start_byte > snap.text->size()) {
                    return ImportBinding::kRemoteName;
                }
                std::string_view prefix(snap.text->data() + start, hit.start_byte - start);
                const auto use_pos = prefix.rfind("use");
                if (use_pos != std::string_view::npos) prefix = prefix.substr(use_pos + 3);
                const auto first = prefix.find_first_not_of(" \t\r\n");
                prefix = first == std::string_view::npos ? std::string_view{} : prefix.substr(first);
                if (prefix.starts_with("crate::") || prefix.starts_with("self::") ||
                    prefix.starts_with("super::")) {
                    return ImportBinding::kLocalBinding;
                }
                // An external use path segment followed by `::` names a remote
                // module; only the final segment is the imported binding that
                // `as` can alias.
                const auto end = ts_node_end_byte(ancestor);
                if (end <= snap.text->size() && hit.end_byte <= end) {
                    std::string_view tail(snap.text->data() + hit.end_byte,
                                          end - hit.end_byte);
                    const auto next = tail.find_first_not_of(" \t\r\n");
                    if (next != std::string_view::npos && tail.substr(next).starts_with("::")) {
                        return ImportBinding::kRemoteName;
                    }
                }
                return ImportBinding::kExternalName;
            }
        }
    }
    return ImportBinding::kNone;
}

// Member/key contexts beyond node_kind: Python attribute names
// (`obj.targetName`) and keyword-argument labels (`f(targetName=1)`) are
// identifiers in that grammar but name members, not the local symbol.
// Dictionary keys (`{targetName: 1}`) are runtime expressions in Python and
// stay renamable.
bool is_member_or_key_identifier(const ast::AstEngine::Snapshot& snap,
                                 const ast::SymbolHit& hit,
                                 ast::Grammar grammar) {
    if (grammar != ast::Grammar::kPython || !snap) return false;
    const TSNode node = identifier_node_at(snap, hit);
    if (ts_node_is_null(node)) return false;
    const TSNode parent = ts_node_parent(node);
    if (ts_node_is_null(parent)) return false;
    const std::string_view parent_type(ts_node_type(parent));
    const auto is_field = [&](const char* field, std::uint32_t len) {
        return node_within(ts_node_child_by_field_name(parent, field, len), node);
    };
    if (parent_type == "attribute") return is_field("attribute", 9);
    if (parent_type == "keyword_argument") return is_field("name", 4);
    return false;
}

mcp::ToolResult rename_action(const mcp::json& args, const fs::path& root, bool dry_run) {
    const auto symbol = arg_string(args, "symbol");
    const auto new_name = arg_string(args, "new_name");
    if (symbol.empty()) throw ToolError("rename_symbol requires symbol and a valid new_name");
    if (symbol == new_name) {
        return {"Rename requested with the same name; no changes.\n", std::nullopt, "", false};
    }
    if (!valid_new_name(new_name, ast::Grammar::kNone)) {
        throw ToolError("rename_symbol requires symbol and a valid new_name");
    }
    const auto patterns = arg_string(args, "file_patterns");
    const auto files = ast::walk_workspace(root, patterns);
    auto& engine = ast::AstEngine::instance();
    std::vector<PendingEdit> edits;
    std::string preview = "## Rename preview\n";
    std::size_t total = 0;
    RenameCounts counts;
    for (const auto& path : files) {
        const fs::path confined = confine_to_directory(root, path);
        std::string ext = platform::path_to_utf8(confined.extension());
        std::transform(ext.begin(), ext.end(), ext.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const auto grammar = ast::grammar_for_extension(ext);
        const auto before_opt = read_raw_bytes(confined);
        if (!before_opt) continue;
        const std::string before_raw = *before_opt;
        validate_text_bytes(before_raw, confined);
        const std::size_t bom_len = bom_prefix_length(before_raw);
        const bool crlf = majority_crlf(std::string_view(before_raw).substr(bom_len));
        std::string after = normalize_newlines(std::string_view(before_raw).substr(bom_len));
        // In-memory overload: the AST is parsed from the normalized buffer that
        // was just read once, so hit offsets and replaced text cannot diverge.
        const auto hits = engine.find_identifier_nodes(confined, after, symbol);
        if (hits.empty()) continue;
        if (!valid_new_name(new_name, grammar)) {
            throw ToolError("rename_symbol requires symbol and a valid new_name");
        }
        const bool can_alias = grammar == ast::Grammar::kTypescript ||
                               grammar == ast::Grammar::kTsx ||
                               grammar == ast::Grammar::kJavascript;
        // Non-TS grammars spell imports and member accesses as plain
        // identifier nodes, so one in-memory snapshot is reused to classify
        // those hits; TS import_specifiers are resolved from the same tree.
        ast::AstEngine::Snapshot context_snap;
        bool context_snap_loaded = false;
        const auto load_context = [&]() -> const ast::AstEngine::Snapshot& {
            if (!context_snap_loaded) {
                context_snap = engine.snapshot(confined, after);
                context_snap_loaded = true;
            }
            return context_snap;
        };
        std::vector<PlannedRename> planned;
        planned.reserve(hits.size());
        for (const auto& hit : hits) {
            if (hit.shadowed) {
                ++counts.shadow_skipped;
                continue;
            }
            const std::string& kind = hit.node_kind;
            if (kind == "property_identifier" || kind == "field_identifier") {
                ++counts.member_skipped;
                continue;
            }
            if (grammar == ast::Grammar::kPython &&
                is_member_or_key_identifier(load_context(), hit, grammar)) {
                ++counts.member_skipped;
                continue;
            }
            std::string replacement = new_name;
            if (kind == "shorthand_property_identifier" ||
                kind == "shorthand_property_identifier_pattern") {
                replacement = symbol + ": " + new_name;
                ++counts.shorthand_rewritten;
            } else if (kind == "import_specifier") {
                const ImportSpecifierInfo info = inspect_import_specifier(load_context(), hit);
                if (info.located && !info.is_local_alias && info.external) {
                    if (info.has_alias) {
                        ++counts.import_skipped;
                        continue;
                    }
                    if (can_alias) {
                        replacement = symbol + " as " + new_name;
                        ++counts.import_aliased;
                    } else {
                        ++counts.import_skipped;
                        continue;
                    }
                }
            } else if (grammar != ast::Grammar::kTypescript &&
                       grammar != ast::Grammar::kTsx &&
                       grammar != ast::Grammar::kJavascript) {
                switch (classify_import_binding(load_context(), hit, symbol, grammar)) {
                    case ImportBinding::kNone:
                    case ImportBinding::kLocalBinding:
                        break;
                    case ImportBinding::kRemoteName:
                        ++counts.import_skipped;
                        continue;
                    case ImportBinding::kExternalName:
                        if (grammar == ast::Grammar::kPython || grammar == ast::Grammar::kRust) {
                            replacement = symbol + " as " + new_name;
                            ++counts.import_aliased;
                        } else {
                            ++counts.import_skipped;
                            continue;
                        }
                        break;
                }
            }
            planned.push_back({hit.start_byte, hit.end_byte, std::move(replacement)});
        }
        if (planned.empty()) continue;
        std::sort(planned.begin(), planned.end(), [](const PlannedRename& a, const PlannedRename& b) {
            return a.start > b.start;
        });
        std::uint32_t previous = static_cast<std::uint32_t>(after.size());
        std::size_t file_occurrences = 0;
        for (const auto& item : planned) {
            const std::size_t length = item.end - item.start;
            if (item.end > after.size() ||
                after.compare(item.start, length, symbol) != 0) {
                throw ToolError("rename slice verification failed for " + platform::path_to_utf8(confined));
            }
            if (item.end > previous) continue;
            after.replace(item.start, length, item.replacement);
            previous = item.start;
            ++file_occurrences;
        }
        if (file_occurrences == 0) continue;
        std::string after_raw = before_raw.substr(0, bom_len) + restore_newlines(after, crlf);
        if (after_raw == before_raw) continue;
        total += file_occurrences;
        edits.push_back({confined, before_raw, std::move(after_raw), file_occurrences});
        preview += "\n" + unified_diff(root, confined,
                                       normalize_newlines(std::string_view(before_raw).substr(bom_len)),
                                       normalize_newlines(std::string_view(edits.back().after).substr(bom_len)));
    }
    const std::string notes = rename_notes(counts);
    if (edits.empty()) return {"Rename found 0 identifier occurrences.\n" + notes, std::nullopt, "", false};
    if (!dry_run) {
        const auto backups = commit_all(edits, root);
        std::string text = "Renamed `" + symbol + "` to `" + new_name + "`: " +
                           std::to_string(total) + " occurrence(s) in " +
                           std::to_string(edits.size()) + " file(s).\n" + notes;
        for (const auto& backup : backups) text += "- Backup: `" + platform::path_to_utf8(backup.path) + "`\n";
        return {std::move(text), std::nullopt, "", false};
    }
    preview += "\nRename `" + symbol + "` -> `" + new_name + "`: " + std::to_string(total) +
               " occurrence(s) in " + std::to_string(edits.size()) +
               " file(s); dry run, no files written.\n" + notes;
    return {truncate_utf8(preview, 512 * 1024), std::nullopt, "", false};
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
