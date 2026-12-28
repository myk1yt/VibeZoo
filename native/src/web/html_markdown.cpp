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

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp == 0) return;
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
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
};

struct Tag {
    std::string name;
    bool closing = false;
    bool self_closing = false;
    std::string_view attrs;
};

bool parse_tag(std::string_view html, std::size_t i, Tag& tag, std::size_t& next) {
    const std::size_t n = html.size();
    if (i + 1 >= n) return false;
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
    char quote = 0;
    while (j < n) {
        const char c = html[j];
        if (quote != 0) {
            if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '>') {
            break;
        }
        ++j;
    }
    if (j >= n) return false;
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

bool is_void_tag(const std::string& name) {
    static const char* kVoid[] = {"br",   "hr",    "img",  "meta", "link", "input",
                                  "area", "base",  "col",  "embed", "param", "source",
                                  "track", "wbr"};
    for (const char* v : kVoid) {
        if (name == v) return true;
    }
    return false;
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

    bool in_pre = false;
    bool pre_first = false;

    struct LinkState {
        std::string href;
        std::size_t out_size = 0;
        std::size_t cell_size = 0;
        bool has_text = false;
    };
    std::vector<LinkState> links;

    struct ListState {
        bool ordered = false;
        int counter = 0;
    };
    std::vector<ListState> lists;

    bool in_table = false;
    int table_row_index = 0;
    bool in_cell = false;
    bool row_has_header = false;
    std::string cell_text;
    std::vector<std::string> row_cells;

    void raw_append(std::string_view s) {
        if (truncated || s.empty()) return;
        if (out.size() >= max_length) {
            truncated = true;
            return;
        }
        const std::size_t room = max_length - out.size();
        if (s.size() <= room) {
            out.append(s);
        } else {
            out.append(s.substr(0, room));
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
        if (in_cell) return;
        if (pending_newlines < newlines) pending_newlines = newlines;
    }

    void markup(std::string_view s) {
        if (in_cell) {
            cell_text.append(s);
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
                if (in_cell) {
                    if (!cell_text.empty() && cell_text.back() != ' ') cell_text.push_back(' ');
                } else if (!at_line_start) {
                    pending_space = true;
                }
                continue;
            }
            if (in_cell) {
                cell_text.push_back(ch);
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
            raw_append(decoded);
            return;
        }
        text(decoded);
    }

    void finish_cell() {
        if (!in_cell) return;
        in_cell = false;
        row_cells.push_back(trim_copy(cell_text));
        cell_text.clear();
    }

    void finish_row() {
        if (in_cell) finish_cell();
        if (row_cells.empty()) return;
        flush_newlines();
        std::string line = "|";
        for (const std::string& cell : row_cells) {
            line += " ";
            line += cell;
            line += " |";
        }
        raw_append(line);
        if (table_row_index == 0) {
            std::string sep = "|";
            for (std::size_t k = 0; k < row_cells.size(); ++k) sep += " --- |";
            raw_append("\n");
            raw_append(sep);
        }
        raw_append("\n");
        ++table_row_index;
        at_line_start = true;
        pending_space = false;
        pending_newlines = 0;
        row_cells.clear();
        row_has_header = false;
    }

    void finish_table() {
        if (in_cell) finish_cell();
        if (!row_cells.empty()) finish_row();
        in_table = false;
        in_cell = false;
        cell_text.clear();
        row_cells.clear();
        request_break(2);
    }

    void handle_anchor(const Tag& tag) {
        if (!tag.closing) {
            LinkState link;
            link.href = get_attr(tag.attrs, "href");
            link.out_size = out.size();
            link.cell_size = cell_text.size();
            links.push_back(std::move(link));
            if (!links.back().href.empty()) markup("[");
            return;
        }
        if (links.empty()) return;
        const LinkState link = links.back();
        links.pop_back();
        if (link.href.empty()) return;
        if (!link.has_text) {
            if (in_cell) {
                if (cell_text.size() == link.cell_size + 1) cell_text.pop_back();
            } else if (!truncated && out.size() == link.out_size + 1) {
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
            if (lists.empty()) lists.push_back(ListState{});
            ListState& lst = lists.back();
            ++lst.counter;
            request_break(1);
            flush_newlines();
            std::string prefix;
            for (std::size_t k = 1; k < lists.size(); ++k) prefix += "  ";
            prefix += lst.ordered ? std::to_string(lst.counter) + ". " : "- ";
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
                            title = trim_copy(title_buf);
                            title_buf.clear();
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
            request_break(1);
            flush_newlines();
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
            if (!tag.closing) {
                request_break(2);
                flush_newlines();
                raw_append("```\n");
                in_pre = true;
                pre_first = true;
                at_line_start = false;
                pending_space = false;
            } else if (in_pre) {
                raw_append("\n```");
                in_pre = false;
                request_break(2);
            }
            return;
        }
        if (tag.name == "code") {
            if (!in_pre) markup("`");
            return;
        }
        if (tag.name == "a") {
            handle_anchor(tag);
            return;
        }
        if (tag.name == "strong" || tag.name == "b") {
            markup("**");
            return;
        }
        if (tag.name == "em" || tag.name == "i") {
            markup("*");
            return;
        }
        if (tag.name == "del" || tag.name == "s" || tag.name == "strike") {
            markup("~~");
            return;
        }
        if (tag.name == "table") {
            if (tag.closing) {
                finish_table();
            } else {
                request_break(2);
                flush_newlines();
                in_table = true;
                table_row_index = 0;
                row_cells.clear();
                row_has_header = false;
            }
            return;
        }
        if (in_table) {
            if (tag.name == "tr") {
                if (tag.closing) {
                    finish_row();
                } else {
                    flush_newlines();
                    row_cells.clear();
                    cell_text.clear();
                    in_cell = false;
                }
                return;
            }
            if (tag.name == "th" || tag.name == "td") {
                if (tag.closing) {
                    finish_cell();
                } else {
                    in_cell = true;
                    cell_text.clear();
                    if (tag.name == "th") row_has_header = true;
                }
                return;
            }
        }
    }

    void finish() {
        if (in_pre) {
            raw_append("\n```");
            in_pre = false;
        }
        while (!out.empty() && (is_space_char(out.back()))) out.pop_back();
        if (!title.empty()) {
            const std::string prefix = "# " + title + "\n\n";
            if (out.rfind("# " + title, 0) != 0) {
                if (out.size() + prefix.size() <= max_length) {
                    out = prefix + out;
                }
            }
        }
        fix_utf8_tail();
    }

    void fix_utf8_tail() {
        if (out.empty()) return;
        const unsigned char last = static_cast<unsigned char>(out.back());
        if ((last & 0x80u) == 0) return;
        std::size_t start = out.size() - 1;
        while (start > 0 && (static_cast<unsigned char>(out[start]) & 0xC0u) == 0x80u) --start;
        const unsigned char lead = static_cast<unsigned char>(out[start]);
        std::size_t need = 1;
        if ((lead & 0xE0u) == 0xC0u) need = 2;
        else if ((lead & 0xF0u) == 0xE0u) need = 3;
        else if ((lead & 0xF8u) == 0xF0u) need = 4;
        if (out.size() - start < need) out.resize(start);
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
        const std::size_t semi = text.find(';', i + 1);
        if (semi == std::string_view::npos || semi - i > 16) {
            out.push_back(c);
            continue;
        }
        const std::string_view ent = text.substr(i + 1, semi - i - 1);
        bool handled = false;
        if (!ent.empty() && ent[0] == '#') {
            const bool hex = ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X');
            const std::size_t start = hex ? 2 : 1;
            std::uint32_t cp = 0;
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
                cp = cp * (hex ? 16u : 10u) + static_cast<std::uint32_t>(v);
                if (cp > 0x10FFFFu) {
                    handled = false;
                    break;
                }
            }
            if (handled) append_utf8(out, cp);
        } else {
            for (const NamedEntity& e : kNamedEntities) {
                if (ent == e.name) {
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

std::string html_to_markdown(std::string_view html, std::size_t max_length) {
    Converter conv(max_length == 0 ? 1 : max_length);
    const std::size_t n = html.size();
    std::size_t i = 0;
    while (i < n && !conv.truncated) {
        if (html[i] == '<') {
            Tag tag;
            std::size_t next = i;
            if (parse_tag(html, i, tag, next)) {
                conv.handle_tag(tag);
                i = next;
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
    return conv.out;
}

std::string strip_html_tags(std::string_view html) {
    std::string out;
    out.reserve(html.size() / 2 + 16);
    std::size_t i = 0;
    while (i < html.size()) {
        if (html[i] == '<') {
            std::size_t j = i + 1;
            char quote = 0;
            while (j < html.size()) {
                const char c = html[j];
                if (quote != 0) {
                    if (c == quote) quote = 0;
                } else if (c == '"' || c == '\'') {
                    quote = c;
                } else if (c == '>') {
                    break;
                }
                ++j;
            }
            i = j < html.size() ? j + 1 : html.size();
            if (!out.empty() && out.back() != ' ') out.push_back(' ');
            continue;
        }
        const std::size_t next = html.find('<', i);
        const std::size_t stop = next == std::string_view::npos ? html.size() : next;
        const std::string decoded = decode_html_entities(html.substr(i, stop - i));
        for (const char c : decoded) {
            if (is_space_char(c)) {
                if (!out.empty() && out.back() != ' ') out.push_back(' ');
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
