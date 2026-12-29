// VibeZoo native -- custom_modes.yaml block-scalar-safe merger (§7.4).
#include "install/modes_yaml.hpp"

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "install/installer.hpp"
#include "install/path_ops.hpp"
#include "install/templates_embedded.hpp"
#include "platform/platform.hpp"

namespace vibezoo::install {

namespace {

constexpr std::size_t kMaxModesBytes = 8u * 1024u * 1024u;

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

std::string normalize_newlines(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r') {
            if (i + 1 < text.size() && text[i + 1] == '\n') continue;
            out.push_back('\n');
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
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

// ---------------------------------------------------------------------------
// Multi-line quoted scalar tracking (FIX-065). A `'` or `"` only opens a
// quoted scalar at the start of a scalar value (line start, after `- `, or
// after `key: `), so an apostrophe inside a plain scalar ("don't") cannot
// leave the parser stuck in quote mode. Escapes: `''` (single), `\"` (double).
// ---------------------------------------------------------------------------
struct QuoteState {
    bool sq = false;
    bool dq = false;
};

void scan_quotes(std::string_view line, QuoteState& st) {
    bool at_scalar_start = !st.sq && !st.dq;
    const std::size_t n = line.size();
    std::size_t i = 0;
    while (i < n) {
        const char c = line[i];
        if (st.sq) {
            if (c == '\'') {
                if (i + 1 < n && line[i + 1] == '\'') {
                    i += 2;
                    continue;
                }
                st.sq = false;
                at_scalar_start = false;
            }
            ++i;
            continue;
        }
        if (st.dq) {
            if (c == '\\') {
                i += 2;
                continue;
            }
            if (c == '"') {
                st.dq = false;
                at_scalar_start = false;
            }
            ++i;
            continue;
        }
        if (at_scalar_start) {
            if (c == ' ' || c == '\t') {
                ++i;
                continue;
            }
            if (c == '-' && (i + 1 == n || line[i + 1] == ' ' || line[i + 1] == '\t')) {
                i += 2;
                continue;  // sequence indicator: the scalar starts after it
            }
            if (c == '#') break;  // comment-only remainder
            if (c == '\'') {
                st.sq = true;
                ++i;
                continue;
            }
            if (c == '"') {
                st.dq = true;
                ++i;
                continue;
            }
            at_scalar_start = false;
            ++i;
            continue;
        }
        if (c == ':' && (i + 1 == n || line[i + 1] == ' ' || line[i + 1] == '\t')) {
            at_scalar_start = true;
            i += (i + 1 < n) ? 2 : 1;
            continue;
        }
        if (c == '#' && (i == 0 || line[i - 1] == ' ' || line[i - 1] == '\t')) break;
        ++i;
    }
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

// FIX-065: only the item's own key column (`item_indent + 2`) or the
// `- slug:` dash line may declare a slug. Lines inside block scalars or
// multi-line quoted scalars are skipped so user prompt text like "slug: code"
// can never impersonate a mode slug.
std::string extract_slug_from_block(const std::vector<std::string>& lines, int item_indent) {
    bool in_block = false;
    int parent_indent = -1;
    QuoteState quote;
    const int key_indent = item_indent + 2;
    for (const std::string& line : lines) {
        const int ind = indent_of(line);
        const std::string t = trim_copy(line);
        if (in_block) {
            if (t.empty() || ind > parent_indent) continue;
            in_block = false;
        }
        if (quote.sq || quote.dq) {
            scan_quotes(line, quote);
            continue;
        }
        if (t.empty() || t.front() == '#') continue;
        if (ind == item_indent && is_dash_line(t)) {
            std::string_view content = t;
            content.remove_prefix(1);
            while (!content.empty() && (content.front() == ' ' || content.front() == '\t')) {
                content.remove_prefix(1);
            }
            if (const std::string slug = parse_slug_value(content); !slug.empty()) return slug;
        } else if (ind == key_indent) {
            if (const std::string slug = parse_slug_value(t); !slug.empty()) return slug;
        }
        if (opens_block_scalar(line)) {
            in_block = true;
            parent_indent = block_scalar_parent_indent(line);
        } else {
            scan_quotes(line, quote);
        }
    }
    return {};
}

void split_block_trailing(ModeBlock& block) {
    bool in_block = false;
    int parent_indent = -1;
    QuoteState quote;
    std::vector<bool> trivia(block.core.size(), false);
    for (std::size_t j = 0; j < block.core.size(); ++j) {
        const int ind = indent_of(block.core[j]);
        const std::string t = trim_copy(block.core[j]);
        if (in_block) {
            if (t.empty() || ind > parent_indent) continue;  // literal scalar body
            in_block = false;
        }
        if (quote.sq || quote.dq) {
            scan_quotes(block.core[j], quote);  // quoted scalar continuation
            continue;
        }
        if (t.empty() || t.front() == '#') {
            trivia[j] = true;
            continue;
        }
        if (opens_block_scalar(block.core[j])) {
            in_block = true;
            parent_indent = block_scalar_parent_indent(block.core[j]);
        } else {
            scan_quotes(block.core[j], quote);
        }
    }
    std::size_t cut = block.core.size();
    while (cut > 0 && trivia[cut - 1]) --cut;
    block.trailing.assign(block.core.begin() + static_cast<std::ptrdiff_t>(cut), block.core.end());
    block.core.resize(cut);
}

std::string strip_inline_comment(std::string value) {
    const std::size_t hash = value.find(" #");
    if (hash != std::string::npos) value = trim_copy(std::string_view(value).substr(0, hash));
    return value;
}

}  // namespace

ModesDoc parse_modes_document(std::string_view text) {
    ModesDoc out;
    const std::vector<std::string> lines = split_yaml_lines(text);

    std::size_t key_index = lines.size();
    QuoteState key_quote;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::string& line = lines[i];
        const bool in_quote = key_quote.sq || key_quote.dq;
        if (!in_quote && indent_of(line) == 0) {
            const std::string t = trim_copy(line);
            if (t.size() >= 11 && t.compare(0, 11, "customModes") == 0) {
                const std::string rest = trim_copy(std::string_view(t).substr(11));
                if (!rest.empty() && rest[0] == ':') {
                    key_index = i;
                    break;
                }
            }
        }
        scan_quotes(line, key_quote);
    }

    if (key_index == lines.size()) {
        // FIX-065: a non-empty file without a top-level customModes: key is not
        // appended to; merging fails closed and leaves the file untouched.
        for (const std::string& line : lines) {
            const std::string t = trim_copy(line);
            if (!t.empty() && t.front() != '#') {
                out.has_key = false;
                out.parse_error = true;
                out.error =
                    "existing custom_modes.yaml has no top-level customModes: key; left untouched";
                return out;
            }
        }
        out.header = lines;
        return out;
    }

    out.has_key = true;
    out.header.assign(lines.begin(), lines.begin() + static_cast<std::ptrdiff_t>(key_index));

    // Inspect the value on the customModes: line itself.
    {
        const std::string t = trim_copy(lines[key_index]);
        const std::string rest = trim_copy(std::string_view(t).substr(11));
        std::string value = trim_copy(std::string_view(rest).substr(1));
        value = strip_inline_comment(value);
        if (!value.empty()) {
            if (value == "[]" || value == "null" || value == "Null" || value == "NULL" ||
                value == "~") {
                // Empty sequence / null: handled as zero items.
            } else if (value.front() == '[' || value.front() == '{') {
                // FIX-065: inline flow sequence/mapping is rejected safely:
                // never deleted, never rewritten.
                out.parse_error = true;
                out.error =
                    "customModes uses an inline flow sequence/mapping (" + value.substr(0, 40) +
                    "); convert it to a block sequence before installing (file left untouched)";
                return out;
            } else {
                out.parse_error = true;
                out.error = "unsupported inline value for customModes: (file left untouched)";
                return out;
            }
        }
    }

    int item_indent = -1;
    bool in_block = false;
    int block_parent_indent = 0;
    QuoteState quote;
    std::ptrdiff_t current = -1;

    auto append_content = [&](const std::string& line, bool scan) {
        if (current >= 0) {
            out.items[static_cast<std::size_t>(current)].core.push_back(line);
        } else {
            out.pre_items.push_back(line);
        }
        (void)scan;
    };

    for (std::size_t i = key_index + 1; i < lines.size(); ++i) {
        const std::string& line = lines[i];
        const int ind = indent_of(line);
        const std::string t = trim_copy(line);
        if (in_block) {
            if (t.empty() || ind > block_parent_indent) {
                append_content(line, false);
                continue;
            }
            in_block = false;
        }
        if (quote.sq || quote.dq) {
            // Continuation of a multi-line quoted scalar: content, never a
            // mode boundary, slug or footer (FIX-065).
            scan_quotes(line, quote);
            append_content(line, true);
            continue;
        }
        if (t.empty() || t.front() == '#') {
            append_content(line, false);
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
            } else {
                scan_quotes(line, quote);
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
            append_content(line, false);
            scan_quotes(line, quote);
            continue;
        }
        if (current < 0) {
            append_content(line, false);
            if (opens_block_scalar(line)) {
                in_block = true;
                block_parent_indent = block_scalar_parent_indent(line);
            } else {
                scan_quotes(line, quote);
            }
            continue;
        }
        append_content(line, false);
        if (opens_block_scalar(line)) {
            in_block = true;
            block_parent_indent = block_scalar_parent_indent(line);
        } else {
            scan_quotes(line, quote);
        }
    }

    const int effective_indent = item_indent < 0 ? 0 : item_indent;
    for (ModeBlock& block : out.items) {
        block.slug = extract_slug_from_block(block.core, effective_indent);
        split_block_trailing(block);
    }
    if (item_indent > 0) out.item_indent = item_indent;
    return out;
}

namespace {

std::string render_modes_document(const ModesDoc& doc, const std::vector<ModeBlock>& tpl_items) {
    const int tpl_indent =
        (!tpl_items.empty() && !tpl_items[0].core.empty()) ? indent_of(tpl_items[0].core[0]) : 2;
    const int target_indent = doc.items.empty() ? tpl_indent : doc.item_indent;

    std::vector<std::string> out_lines = doc.header;
    const std::size_t key_line = out_lines.size();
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
    // FIX-065: an empty customModes must render as a flow empty sequence, not
    // YAML null (`customModes:` with nothing under it).
    if (!any_item) out_lines[key_line] = "customModes: []";
    for (const std::string& line : doc.footer) out_lines.push_back(line);

    while (!out_lines.empty() && trim_copy(out_lines.back()).empty()) out_lines.pop_back();
    std::string text;
    for (const std::string& line : out_lines) {
        text += line;
        text.push_back('\n');
    }
    return text;
}

}  // namespace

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
    if (doc.parse_error) {
        r.status = "error";
        r.message = doc.error;
        return r;
    }
    const std::string rendered = render_modes_document(doc, tpl_items);
    if (exists && rendered == normalize_newlines(existing)) {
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
    if (!doc.has_key || doc.parse_error) return original;
    bool removed = false;
    bool any_remaining = false;
    for (const auto& item : doc.items) {
        if (is_vibezoo_mode_slug(item.slug)) {
            removed = true;
        } else {
            any_remaining = true;
        }
    }
    if (!removed) return original;
    std::vector<std::string> out = doc.header;
    out.push_back(any_remaining ? "customModes:" : "customModes: []");
    for (const auto& line : doc.pre_items) out.push_back(line);
    for (const auto& item : doc.items) {
        if (is_vibezoo_mode_slug(item.slug)) continue;
        for (const auto& line : item.core) out.push_back(line);
        for (const auto& line : item.trailing) out.push_back(line);
    }
    for (const auto& line : doc.footer) out.push_back(line);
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
    if (before.parse_error) {
        if (!before.has_key) {
            // A file without customModes holds no VibeZoo modes to remove.
            r.status = "unchanged";
            return r;
        }
        // Inline flow sequence etc: refuse to rewrite/delete anything.
        r.status = "error";
        r.message = before.error;
        return r;
    }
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
    touch_mtime(modes_file);
    r.status = "cleaned";
    r.changed = true;
    return r;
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

}  // namespace vibezoo::install
