// VibeZoo native -- streaming HTML to Markdown state machine.
#include "web/html_markdown.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace vibezoo::web {
namespace {

bool is_space_char(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

std::string lower_str(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool is_continuation(unsigned char c) {
    return (c & 0xC0u) == 0x80u;
}

std::size_t utf8_lead_length(unsigned char c) {
    if (c >= 0xC2u && c <= 0xDFu) return 2;
    if (c >= 0xE0u && c <= 0xEFu) return 3;
    if (c >= 0xF0u && c <= 0xF4u) return 4;
    return 0;
}

bool valid_utf8_at(const std::string& s, std::size_t start, std::size_t length) {
    if (length < 2 || start > s.size() || s.size() - start < length) return false;
    const unsigned char lead = static_cast<unsigned char>(s[start]);
    const unsigned char second = static_cast<unsigned char>(s[start + 1]);
    if ((lead == 0xE0u && second < 0xA0u) || (lead == 0xEDu && second > 0x9Fu) ||
        (lead == 0xF0u && second < 0x90u) || (lead == 0xF4u && second > 0x8Fu)) {
        return false;
    }
    for (std::size_t k = 1; k < length; ++k) {
        if (!is_continuation(static_cast<unsigned char>(s[start + k]))) return false;
    }
    return true;
}

void fix_utf8_tail(std::string& s) {
    while (!s.empty()) {
        const unsigned char last = static_cast<unsigned char>(s.back());
        if (last < 0x80u) return;
        std::size_t first_continuation = s.size();
        while (first_continuation > 0 &&
               is_continuation(static_cast<unsigned char>(s[first_continuation - 1]))) {
            --first_continuation;
        }
        std::size_t lead = 0;
        if (first_continuation == s.size()) {
            lead = s.size() - 1;
        } else if (first_continuation == 0) {
            s.clear();
            continue;
        } else {
            lead = first_continuation - 1;
            if (utf8_lead_length(static_cast<unsigned char>(s[lead])) == 0) {
                s.resize(first_continuation);
                continue;
            }
        }
        const std::size_t need = utf8_lead_length(static_cast<unsigned char>(s[lead]));
        if (need == 0 || s.size() - lead < need || !valid_utf8_at(s, lead, need)) {
            s.resize(lead);
            continue;
        }
        return;
    }
}

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp == 0) return;
    if ((cp >= 0xD800u && cp <= 0xDFFFu) || cp > 0x10FFFFu) cp = 0xFFFDu;
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

std::uint32_t map_numeric_codepoint(std::uint32_t cp) {
    if (cp < 128u || cp > 159u) return cp;
    static constexpr std::uint32_t kWindows1252[32] = {
        0x20ACu, 0,      0x201Au, 0x0192u, 0x201Eu, 0x2026u, 0x2020u, 0x2021u,
        0x02C6u, 0x2030u, 0x0160u, 0x2039u, 0x0152u, 0,      0x017Du, 0,
        0,      0x2018u, 0x2019u, 0x201Cu, 0x201Du, 0x2022u, 0x2013u, 0x2014u,
        0x02DCu, 0x2122u, 0x0161u, 0x203Au, 0x0153u, 0,      0x017Eu, 0x0178u,
    };
    const std::uint32_t mapped = kWindows1252[cp - 128u];
    return mapped == 0 ? cp : mapped;
}

std::string trim_copy(std::string_view s) {
    std::size_t begin = 0;
    std::size_t end = s.size();
    while (begin < end && is_space_char(s[begin])) ++begin;
    while (end > begin && is_space_char(s[end - 1])) --end;
    return std::string(s.substr(begin, end - begin));
}

struct NamedEntity {
    const char* name;
    const char* utf8;
};

constexpr NamedEntity kNamedEntities[] = {
    {"amp", "&"},        {"lt", "<"},         {"gt", ">"},         {"quot", "\""},
    {"apos", "'"},       {"nbsp", " "},       {"mdash", "\xE2\x80\x94"}, {"ndash", "\xE2\x80\x93"},
    {"hellip", "\xE2\x80\xA6"}, {"copy", "\xC2\xA9"}, {"reg", "\xC2\xAE"},
    {"trade", "\xE2\x84\xA2"}, {"middot", "\xC2\xB7"}, {"bull", "\xE2\x80\xA2"},
    {"lsquo", "\xE2\x80\x98"}, {"rsquo", "\xE2\x80\x99"}, {"ldquo", "\xE2\x80\x9C"},
    {"rdquo", "\xE2\x80\x9D"}, {"laquo", "\xC2\xAB"}, {"raquo", "\xC2\xBB"},
    {"times", "\xC3\x97"}, {"deg", "\xC2\xB0"}, {"euro", "\xE2\x82\xAC"},
    {"pound", "\xC2\xA3"}, {"yen", "\xC2\xA5"}, {"larr", "\xE2\x86\x90"},
    {"rarr", "\xE2\x86\x92"}, {"uarr", "\xE2\x86\x91"}, {"darr", "\xE2\x86\x93"},
    {"ensp", " "}, {"emsp", " "}, {"thinsp", " "}, {"zwj", ""}, {"zwnj", ""},
    {"shy", "\xC2\xAD"}, {"eacute", "\xC3\xA9"}, {"plusmn", "\xC2\xB1"}, {"le", "\xE2\x89\xA4"},
    {"ge", "\xE2\x89\xA5"}, {"divide", "\xC3\xB7"}, {"sect", "\xC2\xA7"},
};

struct Tag {
    std::string name;
    bool closing = false;
    bool self_closing = false;
    std::string_view attrs;
};

struct TagParser {
    std::size_t no_gt_after = std::string_view::npos;
};

bool parse_tag(std::string_view html, std::size_t i, Tag& tag, std::size_t& next,
               TagParser& parser) {
    const std::size_t n = html.size();
    if (i + 1 >= n || (parser.no_gt_after != std::string_view::npos && i < parser.no_gt_after)) {
        return false;
    }
    const char second = html[i + 1];
    if (second == '!' || second == '?') {
        if (html.compare(i, 4, "<!--") == 0) {
            const std::size_t end = html.find("-->", i + 4);
            next = end == std::string_view::npos ? n : end + 3;
        } else if (html.compare(i, 9, "<![CDATA[") == 0) {
            const std::size_t end = html.find("]]>", i + 9);
            next = end == std::string_view::npos ? n : end + 3;
        } else {
            const std::size_t end = html.find('>', i + 2);
            next = end == std::string_view::npos ? n : end + 1;
        }
        tag.name = "!";
        tag.closing = false;
        tag.self_closing = true;
        tag.attrs = {};
        return true;
    }
    std::size_t j = i + 1;
    bool closing = false;
    if (html[j] == '/') {
        closing = true;
        ++j;
    }
    const std::size_t name_start = j;
    while (j < n) {
        const unsigned char c = static_cast<unsigned char>(html[j]);
        if (std::isalnum(c) != 0 || c == '-' || c == ':' || c == '_') {
            ++j;
        } else {
            break;
        }
    }
    if (j == name_start) return false;
    const std::string name = lower_str(html.substr(name_start, j - name_start));
    const std::size_t attrs_start = j;
    constexpr std::size_t kMaxAttributeBytes = 16 * 1024;
    const std::size_t attrs_limit = std::min(n, attrs_start + kMaxAttributeBytes);
    char quote = 0;
    std::size_t first_quote_open = std::string_view::npos;
    while (j < attrs_limit) {
        const char c = html[j];
        if (quote != 0) {
            if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            if (first_quote_open == std::string_view::npos) first_quote_open = j;
            quote = c;
        } else if (c == '>') {
            break;
        } else if (c == '<') {
            // Memoize only positions scanned entirely before the first quote
            // opened: after that point this scan's quote state may differ from
            // a re-scan at an inner '<' (e.g. a closed quote hiding <script>).
            const std::size_t bound = first_quote_open == std::string_view::npos
                                          ? j
                                          : std::min(j, first_quote_open);
            if (parser.no_gt_after == std::string_view::npos || bound > parser.no_gt_after) {
                parser.no_gt_after = bound;
            }
            return false;
        }
        ++j;
    }
    if (j >= attrs_limit) {
        if (quote == 0) {
            // Memoize only when outside quotes so an unclosed attribute quote
            // cannot poison no_gt_after across following tags (e.g. <script>).
            const std::size_t bound = first_quote_open == std::string_view::npos
                                          ? j
                                          : std::min(j, first_quote_open);
            if (parser.no_gt_after == std::string_view::npos || bound > parser.no_gt_after) {
                parser.no_gt_after = bound;
            }
        }
        return false;
    }
    const std::size_t attrs_end = j;
    const bool self_closing = attrs_end > attrs_start && html[attrs_end - 1] == '/';
    tag.name = name;
    tag.closing = closing;
    tag.self_closing = self_closing;
    tag.attrs = html.substr(attrs_start, attrs_end - attrs_start);
    next = j + 1;
    return true;
}

std::string get_attr(std::string_view attrs, std::string_view wanted) {
    const std::size_t n = attrs.size();
    std::size_t i = 0;
    while (i < n) {
        while (i < n && (is_space_char(attrs[i]) || attrs[i] == '/')) ++i;
        const std::size_t key_start = i;
        while (i < n && !is_space_char(attrs[i]) && attrs[i] != '=' && attrs[i] != '>') ++i;
        const std::string_view key = attrs.substr(key_start, i - key_start);
        while (i < n && is_space_char(attrs[i])) ++i;
        std::string_view value;
        if (i < n && attrs[i] == '=') {
            ++i;
            while (i < n && is_space_char(attrs[i])) ++i;
            if (i < n && (attrs[i] == '"' || attrs[i] == '\'')) {
                const char q = attrs[i++];
                const std::size_t v_start = i;
                while (i < n && attrs[i] != q) ++i;
                value = attrs.substr(v_start, i - v_start);
                if (i < n) ++i;
            } else {
                const std::size_t v_start = i;
                while (i < n && !is_space_char(attrs[i]) && attrs[i] != '>') ++i;
                value = attrs.substr(v_start, i - v_start);
            }
        }
        if (key.size() == wanted.size() && lower_str(key) == wanted) {
            return decode_html_entities(value);
        }
    }
    return {};
}

bool is_drop_tag(const std::string& name) {
    static const char* kDrop[] = {"script", "style", "noscript", "svg",       "nav",
                                  "footer",     "aside", "template", "iframe", "title",
                                  "select",     "option", "textarea", "canvas", "object"};
    for (const char* d : kDrop) {
        if (name == d) return true;
    }
    return false;
}

bool is_rawtext_tag(const std::string& name) {
    return name == "script" || name == "style" || name == "noscript";
}

std::size_t find_rawtext_close(std::string_view html, std::size_t start,
                               const std::string& name) {
    if (start >= html.size()) return std::string_view::npos;
    for (std::size_t i = start; i + 2 < html.size(); ++i) {
        if (html[i] != '<' || html[i + 1] != '/') continue;
        std::size_t pos = i + 2;
        bool matches = true;
        for (const char expected : name) {
            if (pos >= html.size() ||
                std::tolower(static_cast<unsigned char>(html[pos])) != expected) {
                matches = false;
                break;
            }
            ++pos;
        }
        if (matches && pos < html.size() &&
            (is_space_char(html[pos]) || html[pos] == '>' || html[pos] == '/')) {
            return i;
        }
    }
    return std::string_view::npos;
}

bool is_block_tag(const std::string& name) {
    static const char* kBlock[] = {"div",   "section", "article", "main",   "header",
                                   "blockquote", "figure", "figcaption", "dl", "dt",
                                   "dd",    "address", "details", "summary"};
    for (const char* t : kBlock) {
        if (name == t) return true;
    }
    return false;
}

bool is_strip_break_tag(const std::string& name) {
    if (name == "br" || name == "hr" || name == "p" || name == "pre" || name == "table" ||
        name == "ul" || name == "ol" || name == "li" || name == "tr" || name == "td" ||
        name == "th" || name == "thead" || name == "tbody" || name == "tfoot") {
        return true;
    }
    if (name.size() == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6') return true;
    return is_block_tag(name);
}

std::string escape_href_parentheses(std::string_view href) {
    std::string out;
    out.reserve(href.size());
    std::size_t backslashes = 0;
    for (const char c : href) {
        if (c == ')') {
            if ((backslashes % 2) == 0) out.push_back('\\');
            out.push_back(c);
        } else {
            out.push_back(c);
        }
        if (c == '\\') {
            ++backslashes;
        } else {
            backslashes = 0;
        }
    }
    return out;
}

std::string escape_cell_pipes(std::string_view cell) {
    std::string out;
    out.reserve(cell.size());
    std::size_t backslashes = 0;
    for (const char c : cell) {
        if (c == '|' && (backslashes % 2) == 0) out.push_back('\\');
        out.push_back(c);
        if (c == '\\') {
            ++backslashes;
        } else {
            backslashes = 0;
        }
    }
    return out;
}

struct Converter {
    explicit Converter(std::size_t max_len) : max_length(max_len) {}

    std::string out;
    std::size_t max_length;
    bool truncated = false;

    int pending_newlines = 0;
    bool at_line_start = true;
    bool pending_space = false;

    int skip_depth = 0;
    std::string skip_tag;
    bool capturing_title = false;
    std::string title_buf;
    std::string title;
    std::string title_prefix;

    bool in_pre = false;
    bool pre_first = false;
    std::string pre_buf;

    struct LinkState {
        std::string href;
        bool has_text = false;
        bool opened_in_cell = false;
        std::size_t opened_table_depth = 0;
        int opened_row_index = -1;  // Matches TableState::row_index (int)
        std::size_t opened_cell_index = 0;
        std::size_t out_size = 0;
        std::size_t cell_size = 0;
    };
    std::vector<LinkState> links;

    struct ListState {
        bool ordered = false;
        int counter = 0;
    };
    std::vector<ListState> lists;

    struct TableState {
        int row_index = 0;
        bool in_cell = false;
        std::string cell_text;
        std::vector<std::string> row_cells;
    };
    std::vector<TableState> tables;
    int table_depth = 0;

    bool in_cell() const { return !tables.empty() && tables.back().in_cell; }

    std::size_t body_limit() const { return max_length - std::min(max_length, title_prefix.size()); }

    void raw_append(std::string_view s) {
        if (truncated || s.empty()) return;
        const std::size_t limit = body_limit();
        if (out.size() >= limit) {
            truncated = true;
            return;
        }
        const std::size_t room = limit - out.size();
        if (s.size() <= room) {
            out.append(s);
        } else {
            out.append(s.substr(0, room));
            truncated = true;
        }
    }

    void reserve_title() {
        title = trim_copy(title_buf);
        title_buf.clear();
        if (title.empty()) {
            title_prefix.clear();
            return;
        }
        title_prefix = "# " + title + "\n\n";
        if (title_prefix.size() > max_length) {
            title_prefix.resize(max_length);
            fix_utf8_tail(title_prefix);
            truncated = true;
        }
        const std::size_t limit = body_limit();
        if (out.size() > limit) {
            out.resize(limit);
            fix_utf8_tail(out);
            truncated = true;
        }
    }

    void flush_newlines() {
        if (pending_newlines <= 0) return;
        const int count = pending_newlines >= 2 ? 2 : 1;
        pending_newlines = 0;
        pending_space = false;
        if (out.empty()) {
            at_line_start = true;
            return;
        }
        std::size_t existing = 0;
        for (auto it = out.rbegin(); it != out.rend() && existing < 2; ++it) {
            if (*it != '\n') break;
            ++existing;
        }
        const int to_write = count > static_cast<int>(existing) ? count - static_cast<int>(existing) : 0;
        for (int k = 0; k < to_write; ++k) raw_append("\n");
        at_line_start = true;
    }

    void request_break(int newlines) {
        if (in_cell()) return;
        if (pending_newlines < newlines) pending_newlines = newlines;
    }

    void markup(std::string_view s) {
        if (in_cell()) {
            tables.back().cell_text.append(s);
            return;
        }
        flush_newlines();
        if (pending_space && !at_line_start) {
            raw_append(" ");
        }
        pending_space = false;
        raw_append(s);
        at_line_start = false;
    }

    void text(std::string_view s) {
        for (const char ch : s) {
            if (is_space_char(ch)) {
                if (in_cell()) {
                    if (!tables.back().cell_text.empty() && tables.back().cell_text.back() != ' ') {
                        tables.back().cell_text.push_back(' ');
                    }
                } else if (!at_line_start) {
                    pending_space = true;
                }
                continue;
            }
            if (in_cell()) {
                tables.back().cell_text.push_back(ch);
            } else {
                flush_newlines();
                if (pending_space) {
                    raw_append(" ");
                    pending_space = false;
                }
                raw_append(std::string_view(&ch, 1));
                at_line_start = false;
            }
            if (!links.empty()) links.back().has_text = true;
        }
    }

    void handle_text(std::string_view decoded) {
        if (skip_depth > 0) {
            if (capturing_title) title_buf.append(decoded);
            return;
        }
        if (in_pre) {
            if (pre_first && !decoded.empty() && decoded[0] == '\n') decoded.remove_prefix(1);
            pre_first = false;
            pre_buf.append(decoded);
            return;
        }
        text(decoded);
    }

    void finish_cell() {
        if (!in_cell()) return;
        TableState& table = tables.back();
        table.in_cell = false;
        table.row_cells.push_back(escape_cell_pipes(trim_copy(table.cell_text)));
        table.cell_text.clear();
    }

    void finish_row() {
        if (tables.empty()) return;
        TableState& table = tables.back();
        if (table.in_cell) finish_cell();
        if (table.row_cells.empty()) return;
        flush_newlines();
        std::string line = "|";
        for (const std::string& cell : table.row_cells) {
            line += " ";
            line += cell;
            line += " |";
        }
        raw_append(line);
        if (table.row_index == 0) {
            std::string sep = "|";
            for (std::size_t k = 0; k < table.row_cells.size(); ++k) sep += " --- |";
            raw_append("\n");
            raw_append(sep);
        }
        raw_append("\n");
        ++table.row_index;
        at_line_start = true;
        pending_space = false;
        pending_newlines = 0;
        table.row_cells.clear();
    }

    void finish_table() {
        if (tables.empty()) return;
        if (in_cell()) finish_cell();
        if (!tables.back().row_cells.empty()) finish_row();
        tables.pop_back();
        --table_depth;
        if (!in_cell()) request_break(2);
    }

    void finish_pre() {
        if (!in_pre) return;
        std::size_t longest = 0;
        std::size_t run = 0;
        for (const char c : pre_buf) {
            if (c == '`') {
                ++run;
                longest = std::max(longest, run);
            } else {
                run = 0;
            }
        }
        const std::size_t fence_length = std::max<std::size_t>(3, longest + 1);
        const std::string fence(static_cast<std::size_t>(fence_length), '`');
        raw_append(fence + "\n");
        raw_append(pre_buf);
        raw_append("\n" + fence);
        pre_buf.clear();
        pre_first = false;
        in_pre = false;
    }

    void handle_anchor(const Tag& tag) {
        if (tag.self_closing) return;
        if (!tag.closing) {
            LinkState link;
            link.href = escape_href_parentheses(get_attr(tag.attrs, "href"));
            links.push_back(std::move(link));
            if (!links.back().href.empty()) markup("[");
            LinkState& current = links.back();
            current.opened_in_cell = in_cell();
            if (current.opened_in_cell) {
                current.opened_table_depth = tables.size();
                current.opened_row_index = tables.back().row_index;
                current.opened_cell_index = tables.back().row_cells.size();
                current.cell_size = tables.back().cell_text.size();
            } else {
                current.out_size = out.size();
            }
            return;
        }
        if (links.empty()) return;
        const LinkState link = links.back();
        links.pop_back();
        if (link.href.empty()) return;
        if (!link.has_text) {
            if (link.opened_in_cell) {
                if (in_cell() &&
                    tables.size() == link.opened_table_depth &&
                    tables.back().row_index == link.opened_row_index &&
                    tables.back().row_cells.size() == link.opened_cell_index &&
                    tables.back().cell_text.size() == link.cell_size &&
                    !tables.back().cell_text.empty() &&
                    tables.back().cell_text.back() == '[') {
                    tables.back().cell_text.pop_back();
                }
            } else if (!in_cell() && !truncated &&
                       out.size() == link.out_size &&
                       !out.empty() &&
                       out.back() == '[') {
                out.pop_back();
            }
            return;
        }
        markup("](" + link.href + ")");
    }

    void handle_heading(const Tag& tag) {
        if (!tag.closing) {
            request_break(2);
            flush_newlines();
            const int level = tag.name[1] - '0';
            markup(std::string(static_cast<std::size_t>(std::max(1, level)), '#') + " ");
        } else {
            request_break(2);
        }
    }

    void handle_list_container(const Tag& tag) {
        if (!tag.closing) {
            request_break(1);
            ListState state;
            state.ordered = tag.name == "ol";
            lists.push_back(state);
        } else {
            if (!lists.empty()) lists.pop_back();
            request_break(1);
        }
    }

    void handle_li(const Tag& tag) {
        if (!tag.closing) {
            request_break(1);
            flush_newlines();
            std::string prefix;
            if (lists.empty()) {
                prefix = "- ";
            } else {
                ListState& lst = lists.back();
                ++lst.counter;
                for (std::size_t k = 1; k < lists.size(); ++k) prefix += "  ";
                prefix += lst.ordered ? std::to_string(lst.counter) + ". " : "- ";
            }
            markup(prefix);
        } else {
            request_break(1);
        }
    }

    void handle_img(const Tag& tag) {
        const std::string src = get_attr(tag.attrs, "src");
        if (src.empty()) return;
        std::string alt = get_attr(tag.attrs, "alt");
        if (alt.empty()) alt = "image";
        markup("![" + alt + "](" + src + ")");
        if (!links.empty()) links.back().has_text = true;
    }

    void handle_tag(const Tag& tag) {
        if (tag.name == "!") return;
        if (skip_depth > 0) {
            if (tag.name == skip_tag) {
                if (tag.closing) {
                    --skip_depth;
                    if (skip_depth == 0) {
                        skip_tag.clear();
                        if (capturing_title) {
                            reserve_title();
                            capturing_title = false;
                        }
                    }
                } else if (!tag.self_closing) {
                    ++skip_depth;
                }
            }
            return;
        }
        if (is_drop_tag(tag.name)) {
            if (!tag.closing) {
                if (tag.name == "title") {
                    capturing_title = true;
                    title_buf.clear();
                }
                if (!tag.self_closing) {
                    skip_depth = 1;
                    skip_tag = tag.name;
                }
            }
            return;
        }
        if (tag.name == "br") {
            if (in_cell()) {
                markup(" ");
            } else {
                request_break(1);
                flush_newlines();
            }
            return;
        }
        if (tag.name == "hr") {
            request_break(2);
            flush_newlines();
            markup("---");
            request_break(2);
            return;
        }
        if (tag.name == "img") {
            if (!tag.closing) handle_img(tag);
            return;
        }
        if (tag.name == "p") {
            request_break(2);
            return;
        }
        if (is_block_tag(tag.name)) {
            request_break(1);
            return;
        }
        if (tag.name.size() == 2 && tag.name[0] == 'h' && tag.name[1] >= '1' && tag.name[1] <= '6') {
            handle_heading(tag);
            return;
        }
        if (tag.name == "ul" || tag.name == "ol") {
            handle_list_container(tag);
            return;
        }
        if (tag.name == "li") {
            handle_li(tag);
            return;
        }
        if (tag.name == "pre") {
            if (tag.self_closing) return;
            if (!tag.closing) {
                request_break(2);
                flush_newlines();
                in_pre = true;
                pre_first = true;
                pre_buf.clear();
                at_line_start = false;
                pending_space = false;
            } else if (in_pre) {
                finish_pre();
                request_break(2);
            }
            return;
        }
        if (tag.name == "code") {
            if (!tag.self_closing && !in_pre) markup("`");
            return;
        }
        if (tag.name == "a") {
            handle_anchor(tag);
            return;
        }
        if (tag.name == "strong" || tag.name == "b") {
            if (!tag.self_closing) markup("**");
            return;
        }
        if (tag.name == "em" || tag.name == "i") {
            if (!tag.self_closing) markup("*");
            return;
        }
        if (tag.name == "del" || tag.name == "s" || tag.name == "strike") {
            if (!tag.self_closing) markup("~~");
            return;
        }
        if (tag.name == "table") {
            if (tag.closing) {
                finish_table();
            } else {
                if (!in_cell()) {
                    request_break(2);
                    flush_newlines();
                }
                tables.emplace_back();
                ++table_depth;
            }
            return;
        }
        if (table_depth > 0) {
            TableState& table = tables.back();
            if (tag.name == "tr") {
                if (tag.closing) {
                    finish_row();
                } else {
                    if (table.in_cell) finish_cell();
                    if (!table.row_cells.empty()) finish_row();
                    if (!in_cell()) flush_newlines();
                }
                return;
            }
            if (tag.name == "th" || tag.name == "td") {
                if (tag.closing) {
                    finish_cell();
                } else {
                    if (table.in_cell) finish_cell();
                    table.in_cell = true;
                    table.cell_text.clear();
                }
                return;
            }
        }
    }

    void finish() {
        if (in_pre) finish_pre();
        while (!tables.empty()) finish_table();
        while (!out.empty() && is_space_char(out.back())) out.pop_back();
        if (!title_prefix.empty() && out.rfind("# " + title, 0) != 0) out = title_prefix + out;
        fix_utf8_tail(out);
    }
};

}  // namespace

std::string decode_html_entities(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c != '&') {
            out.push_back(c);
            continue;
        }
        const std::size_t search_end = std::min(text.size(), i + 17);
        std::size_t semi = std::string_view::npos;
        for (std::size_t k = i + 1; k < search_end; ++k) {
            if (text[k] == ';') {
                semi = k;
                break;
            }
            if (text[k] == '&' || text[k] == '<' || text[k] == ' ' || text[k] == '\n') break;
        }
        if (semi == std::string_view::npos) {
            out.push_back(c);
            continue;
        }
        const std::string_view ent = text.substr(i + 1, semi - i - 1);
        bool handled = false;
        if (!ent.empty() && ent[0] == '#') {
            const bool hex = ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X');
            const std::size_t start = hex ? 2 : 1;
            std::uint32_t cp = 0;
            bool too_large = false;
            handled = start < ent.size();
            for (std::size_t k = start; k < ent.size() && handled; ++k) {
                const char d = ent[k];
                int v = -1;
                if (d >= '0' && d <= '9') v = d - '0';
                else if (hex && d >= 'a' && d <= 'f') v = d - 'a' + 10;
                else if (hex && d >= 'A' && d <= 'F') v = d - 'A' + 10;
                if (v < 0) {
                    handled = false;
                    break;
                }
                if (!too_large) {
                    cp = cp * (hex ? 16u : 10u) + static_cast<std::uint32_t>(v);
                    if (cp > 0x10FFFFu) too_large = true;
                }
            }
            if (handled) append_utf8(out, too_large ? 0x110000u : map_numeric_codepoint(cp));
        } else {
            const std::string lowered = lower_str(ent);
            for (const NamedEntity& e : kNamedEntities) {
                if (lowered == e.name) {
                    out += e.utf8;
                    handled = true;
                    break;
                }
            }
        }
        if (handled) {
            i = semi;
            continue;
        }
        out.push_back(c);
    }
    return out;
}

std::string html_to_markdown(std::string_view html, std::size_t max_length, bool* out_truncated) {
    Converter conv(max_length == 0 ? 1 : max_length);
    TagParser parser;
    const std::size_t n = html.size();
    std::size_t i = 0;
    while (i < n) {
        if (html[i] == '<') {
            Tag tag;
            std::size_t next = i;
            if (parse_tag(html, i, tag, next, parser)) {
                conv.handle_tag(tag);
                i = next;
                if (!tag.closing && !tag.self_closing && is_rawtext_tag(tag.name)) {
                    const std::size_t close = find_rawtext_close(html, i, tag.name);
                    if (close == std::string_view::npos) {
                        i = n;
                        break;
                    }
                    Tag close_tag;
                    close_tag.name = tag.name;
                    close_tag.closing = true;
                    conv.handle_tag(close_tag);
                    const std::size_t end = html.find('>', close + 2 + tag.name.size());
                    i = end == std::string_view::npos ? n : end + 1;
                }
                continue;
            }
            conv.handle_text("<");
            ++i;
            continue;
        }
        std::size_t next = html.find('<', i);
        if (next == std::string_view::npos) next = n;
        conv.handle_text(decode_html_entities(html.substr(i, next - i)));
        i = next;
    }
    conv.finish();
    if (out_truncated != nullptr) *out_truncated = conv.truncated;
    return conv.out;
}

std::string strip_html_tags(std::string_view html) {
    std::string out;
    out.reserve(html.size() / 2 + 16);
    auto append_space = [&out]() {
        if (!out.empty() && out.back() != ' ') out.push_back(' ');
    };
    TagParser parser;
    std::size_t i = 0;
    while (i < html.size()) {
        if (html[i] == '<') {
            if (html.compare(i, 4, "<!--") == 0) {
                const std::size_t end = html.find("-->", i + 4);
                i = end == std::string_view::npos ? html.size() : end + 3;
                continue;
            }
            Tag tag;
            std::size_t next = i;
            if (parse_tag(html, i, tag, next, parser)) {
                i = next;
                if (tag.name == "!") continue;
                if (is_rawtext_tag(tag.name)) {
                    if (tag.closing || tag.self_closing) continue;
                    const std::size_t close = find_rawtext_close(html, i, tag.name);
                    if (close == std::string_view::npos) {
                        i = html.size();
                        break;
                    }
                    const std::size_t end = html.find('>', close + 2 + tag.name.size());
                    i = end == std::string_view::npos ? html.size() : end + 1;
                    continue;
                }
                if (is_strip_break_tag(tag.name)) append_space();
                continue;
            }
            out.push_back('<');
            ++i;
            continue;
        }
        const std::size_t next = html.find('<', i);
        const std::size_t stop = next == std::string_view::npos ? html.size() : next;
        const std::string decoded = decode_html_entities(html.substr(i, stop - i));
        for (const char c : decoded) {
            if (is_space_char(c)) {
                append_space();
            } else {
                out.push_back(c);
            }
        }
        i = stop;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    std::size_t start = 0;
    while (start < out.size() && out[start] == ' ') ++start;
    return out.substr(start);
}

}  // namespace vibezoo::web
