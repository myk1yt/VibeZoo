// VibeZoo native -- DOCX (miniz) / PDF (pdftotext) extraction + encoding detection.
#include "vision/doc_extractor.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "platform/platform.hpp"
#include "platform/process.hpp"
#include "settings.hpp"

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4668)
#endif
#include "miniz/miniz.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace vibezoo::vision {
namespace {

constexpr std::size_t kMaxDocxFileBytes = 128u * 1024u * 1024u;
constexpr std::size_t kMaxDocxXmlBytes = 64u * 1024u * 1024u;

std::string trim_copy(std::string_view s) {
    std::size_t begin = 0;
    std::size_t end = s.size();
    while (begin < end && (s[begin] == ' ' || s[begin] == '\t' || s[begin] == '\r' ||
                           s[begin] == '\n' || s[begin] == '\f')) {
        ++begin;
    }
    while (end > begin && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' ||
                           s[end - 1] == '\n' || s[end - 1] == '\f')) {
        --end;
    }
    return std::string(s.substr(begin, end - begin));
}

void append_utf8(std::string& out, std::uint32_t cp) {
    // Lone surrogates are not valid UTF-8: replace with U+FFFD.
    if (cp >= 0xD800u && cp <= 0xDFFFu) cp = 0xFFFDu;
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

std::string decode_entities(std::string_view in) {
    std::string out;
    out.reserve(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) {
        const char c = in[i];
        if (c != '&') {
            out.push_back(c);
            continue;
        }
        // Bounded scan: the longest valid entity is "&thetasym;" (10 chars
        // incl. '&'). Searching the whole remaining string per '&' was O(n^2)
        // on pathological input (1 MB of '&' took ~23 s).
        constexpr std::size_t kMaxEntityLen = 12;
        const std::size_t limit = std::min(in.size(), i + kMaxEntityLen + 1);
        std::size_t semi = std::string_view::npos;
        for (std::size_t k = i + 1; k < limit; ++k) {
            if (in[k] == ';') {
                semi = k;
                break;
            }
        }
        if (semi == std::string_view::npos) {
            out.push_back(c);
            continue;
        }
        const std::string_view ent = in.substr(i + 1, semi - i - 1);
        bool handled = true;
        if (ent == "amp") {
            out.push_back('&');
        } else if (ent == "lt") {
            out.push_back('<');
        } else if (ent == "gt") {
            out.push_back('>');
        } else if (ent == "quot") {
            out.push_back('"');
        } else if (ent == "apos") {
            out.push_back('\'');
        } else if (ent == "nbsp") {
            out.push_back(' ');
        } else if (!ent.empty() && ent[0] == '#') {
            const bool hex = ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X');
            const std::size_t start = hex ? 2 : 1;
            std::uint32_t cp = 0;
            if (start >= ent.size()) {
                handled = false;
            }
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
            if (handled && cp > 0) {
                if (cp >= 0xD800u && cp <= 0xDFFFu) cp = 0xFFFDu;
                append_utf8(out, cp);
            } else {
                handled = false;
            }
        } else {
            handled = false;
        }
        if (handled) {
            i = semi;
            continue;
        }
        out.push_back(c);
    }
    return out;
}

struct DocxStats {
    int paragraphs = 0;
    int tables = 0;
};

std::string extract_word_xml_text(std::string_view xml, DocxStats& stats) {
    std::string out;
    out.reserve(xml.size() / 8 + 16);
    std::string text_buf;
    bool in_text = false;
    std::size_t i = 0;
    const std::size_t n = xml.size();
    int tbl_depth = 0;
    int fallback_depth = 0;
    bool in_row = false;
    bool in_cell = false;
    std::string row_buf;
    std::string cell_buf;
    const auto emit = [&](std::string_view s) {
        if (s.empty()) return;
        if (in_cell) {
            cell_buf.append(s);
        } else if (in_row) {
            row_buf.append(s);
        } else {
            out.append(s);
        }
    };
    const auto emit_char = [&](char c) { emit(std::string_view(&c, 1)); };
    while (i < n) {
        const char c = xml[i];
        if (c == '<') {
            if (xml.compare(i, 4, "<!--") == 0) {
                const std::size_t end = xml.find("-->", i + 4);
                i = end == std::string_view::npos ? n : end + 3;
                continue;
            }
            if (xml.compare(i, 9, "<![CDATA[") == 0) {
                const std::size_t end = xml.find("]]>", i + 9);
                if (end == std::string_view::npos) {
                    i = n;
                } else {
                    if (in_text && fallback_depth == 0) {
                        text_buf.append(xml.substr(i + 9, end - (i + 9)));
                    }
                    i = end + 3;
                }
                continue;
            }
            std::size_t j = i + 1;
            char quote = 0;
            while (j < n) {
                const char t = xml[j];
                if (quote != 0) {
                    if (t == quote) quote = 0;
                } else if (t == '"' || t == '\'') {
                    quote = t;
                } else if (t == '>') {
                    break;
                }
                ++j;
            }
            if (j >= n) break;
            std::string_view tag = xml.substr(i + 1, j - i - 1);
            const bool closing = !tag.empty() && tag[0] == '/';
            const bool self_closing = !tag.empty() && tag.back() == '/';
            if (closing) tag.remove_prefix(1);
            if (self_closing) tag.remove_suffix(1);
            const std::size_t sp = tag.find_first_of(" \t\r\n/");
            if (sp != std::string_view::npos) tag = tag.substr(0, sp);
            i = j + 1;

            // <mc:AlternateContent> carries both <mc:Choice> and
            // <mc:Fallback> copies of the same content: keep the Choice.
            if (tag == "mc:Fallback") {
                if (!closing && !self_closing) {
                    ++fallback_depth;
                } else if (closing && fallback_depth > 0) {
                    --fallback_depth;
                }
                continue;
            }
            if (fallback_depth > 0) continue;

            if (tag == "w:t") {
                if (closing) {
                    if (!text_buf.empty()) {
                        emit(decode_entities(text_buf));
                        text_buf.clear();
                    }
                    in_text = false;
                } else if (!self_closing) {
                    in_text = true;
                    text_buf.clear();
                }
            } else if (tag == "w:tab") {
                if (!in_text) emit_char('\t');
            } else if (tag == "w:br" || tag == "w:cr") {
                if (!in_text) emit_char('\n');
            } else if (tag == "w:p") {
                if (closing) {
                    ++stats.paragraphs;
                    if (in_cell) {
                        if (!cell_buf.empty() && cell_buf.back() != ' ' &&
                            cell_buf.back() != '\n') {
                            cell_buf.push_back(' ');
                        }
                    } else {
                        emit_char('\n');
                    }
                }
            } else if (tag == "w:tbl") {
                if (!closing && !self_closing) {
                    ++tbl_depth;
                    if (tbl_depth == 1) {
                        ++stats.tables;
                        emit_char('\n');
                    }
                } else if (closing && tbl_depth > 0) {
                    if (tbl_depth == 1) emit_char('\n');
                    --tbl_depth;
                }
            } else if (tag == "w:tr") {
                if (tbl_depth == 1) {
                    if (!closing && !self_closing) {
                        in_row = true;
                        in_cell = false;
                        row_buf.clear();
                    } else if (closing && in_row) {
                        in_cell = false;
                        out += row_buf;
                        out += "|\n";
                        row_buf.clear();
                        in_row = false;
                    }
                }
            } else if (tag == "w:tc") {
                if (tbl_depth == 1) {
                    if (!closing && !self_closing) {
                        if (!in_row) {
                            in_row = true;
                            row_buf.clear();
                        }
                        in_cell = true;
                        cell_buf.clear();
                    } else if (self_closing) {
                        if (!in_row) {
                            in_row = true;
                            row_buf.clear();
                        }
                        row_buf += "|  ";
                    } else if (in_cell) {
                        std::string cell = trim_copy(cell_buf);
                        for (char& ch : cell) {
                            if (ch == '\n' || ch == '\r') ch = ' ';
                        }
                        row_buf += "| " + cell + " ";
                        cell_buf.clear();
                        in_cell = false;
                    }
                }
            }
            continue;
        }
        if (fallback_depth > 0) {
            ++i;
            continue;
        }
        if (in_text) {
            const std::size_t next = xml.find('<', i);
            const std::size_t stop = next == std::string_view::npos ? n : next;
            text_buf.append(xml.substr(i, stop - i));
            i = stop;
            continue;
        }
        ++i;
    }
    if (in_text && fallback_depth == 0 && !text_buf.empty()) emit(decode_entities(text_buf));
    return out;
}

void normalize_extracted_text(std::string& text) {
    std::string normalized;
    normalized.reserve(text.size());
    std::size_t i = 0;
    const std::size_t n = text.size();
    int empty_run = 0;
    while (i < n) {
        const std::size_t line_end = text.find('\n', i);
        const std::size_t stop = line_end == std::string::npos ? n : line_end;
        std::string_view line(text.data() + i, stop - i);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
            line.remove_suffix(1);
        }
        bool all_space = true;
        for (const char ch : line) {
            if (ch != ' ' && ch != '\t' && ch != '\r') {
                all_space = false;
                break;
            }
        }
        if (all_space) {
            ++empty_run;
            if (empty_run <= 1 && !normalized.empty()) normalized.push_back('\n');
        } else {
            empty_run = 0;
            normalized.append(line);
            normalized.push_back('\n');
        }
        i = stop + 1;
    }
    while (!normalized.empty() && normalized.back() == '\n') normalized.pop_back();
    text = std::move(normalized);
}

bool looks_like_cp949(const std::uint8_t* data, std::size_t size, bool& has_hangul) {
    has_hangul = false;
    std::size_t i = 0;
    while (i < size) {
        const std::uint8_t b = data[i];
        if (b < 0x80) {
            ++i;
            continue;
        }
        if (b < 0x81 || b == 0xFF) return false;
        if (i + 1 >= size) return false;
        const std::uint8_t t = data[i + 1];
        bool valid_trail = false;
        if (b <= 0xA0) {
            valid_trail = (t >= 0x41 && t <= 0x5A) || (t >= 0x61 && t <= 0x7A) ||
                          (t >= 0x81 && t <= 0xFE);
            if (valid_trail) has_hangul = true;  // UHC 0x81..0xA0 extended Hangul
        } else if (b <= 0xC6) {
            valid_trail = (t >= 0x41 && t <= 0x5A) || (t >= 0x61 && t <= 0x7A) ||
                          (t >= 0x81 && t <= 0xFE);
            if (b == 0xC6 && t > 0x52 && t < 0xA1) valid_trail = false;
            if (valid_trail && ((t < 0xA1) || (b >= 0xB0 && b <= 0xC8 && t >= 0xA1))) {
                has_hangul = true;
            }
        } else {
            valid_trail = t >= 0xA1 && t <= 0xFE;
            if (valid_trail && b >= 0xB0 && b <= 0xC8) has_hangul = true;
        }
        if (!valid_trail) return false;
        i += 2;
    }
    return true;
}

bool looks_like_shift_jis(const std::uint8_t* data, std::size_t size, bool& has_kana) {
    has_kana = false;
    std::size_t i = 0;
    while (i < size) {
        const std::uint8_t b = data[i];
        if (b < 0x80) {
            ++i;
            continue;
        }
        if (b >= 0xA1 && b <= 0xDF) {
            ++i;
            continue;
        }
        const bool lead = (b >= 0x81 && b <= 0x9F) || (b >= 0xE0 && b <= 0xEF);
        if (!lead) return false;
        if (i + 1 >= size) return false;
        const std::uint8_t t = data[i + 1];
        if (!((t >= 0x40 && t <= 0x7E) || (t >= 0x80 && t <= 0xFC))) return false;
        if (b == 0x82 && t >= 0xA0 && t <= 0xF1) has_kana = true;
        if (b == 0x83 && t >= 0x40 && t <= 0x96) has_kana = true;
        i += 2;
    }
    return true;
}

bool codepage_to_utf8(unsigned int codepage, const std::uint8_t* data, std::size_t size,
                      std::string& out) {
#ifdef _WIN32
    if (size > static_cast<std::size_t>(std::numeric_limits<int>::max() / 2)) return false;
    const int n_in = static_cast<int>(size);
    const int wide_len = ::MultiByteToWideChar(codepage, MB_ERR_INVALID_CHARS,
                                               reinterpret_cast<const char*>(data), n_in, nullptr, 0);
    if (wide_len <= 0) return false;
    std::wstring wide(static_cast<std::size_t>(wide_len), L'\0');
    if (::MultiByteToWideChar(codepage, MB_ERR_INVALID_CHARS, reinterpret_cast<const char*>(data),
                              n_in, wide.data(), wide_len) <= 0) {
        return false;
    }
    out = platform::utf16_to_utf8(wide);
    return !out.empty();
#else
    if (data == nullptr || size == 0) return false;
    if (size > static_cast<std::size_t>(std::numeric_limits<int>::max() / 2)) return false;
    std::string converted;
    if (!platform::legacy_codepage_to_utf8(
            codepage, std::string_view(reinterpret_cast<const char*>(data), size), converted)) {
        return false;
    }
    out = std::move(converted);
    return !out.empty();
#endif
}

std::string latin1_to_utf8(const std::uint8_t* data, std::size_t size) {
    std::string out;
    out.reserve(size + size / 8);
    for (std::size_t i = 0; i < size; ++i) {
        const std::uint8_t b = data[i];
        if (b < 0x80) {
            out.push_back(static_cast<char>(b));
        } else {
            out.push_back(static_cast<char>(0xC0u | (b >> 6)));
            out.push_back(static_cast<char>(0x80u | (b & 0x3Fu)));
        }
    }
    return out;
}

TextDecodeResult decode_utf16(const std::uint8_t* data, std::size_t size, bool big_endian) {
    TextDecodeResult result;
    std::wstring wide;
    wide.reserve(size / 2);
    for (std::size_t i = 0; i + 1 < size; i += 2) {
        const std::uint16_t lo = big_endian ? data[i + 1] : data[i];
        const std::uint16_t hi = big_endian ? data[i] : data[i + 1];
        wide.push_back(static_cast<wchar_t>(lo | (hi << 8)));
    }
    result.text = platform::utf16_to_utf8(wide);
    result.encoding = big_endian ? "utf-16be" : "utf-16le";
    result.ok = true;
    return result;
}

}  // namespace

std::string decode_xml_entities(std::string_view in) { return decode_entities(in); }

bool is_valid_utf8(const std::uint8_t* data, std::size_t size) {
    std::size_t i = 0;
    while (i < size) {
        const std::uint8_t c = data[i];
        if (c < 0x80) {
            ++i;
            continue;
        }
        int len = 0;
        std::uint32_t cp = 0;
        if ((c & 0xE0) == 0xC0) {
            len = 2;
            cp = c & 0x1F;
        } else if ((c & 0xF0) == 0xE0) {
            len = 3;
            cp = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            len = 4;
            cp = c & 0x07;
        } else {
            return false;
        }
        if (i + static_cast<std::size_t>(len) > size) return false;
        for (int k = 1; k < len; ++k) {
            const std::uint8_t cc = data[i + static_cast<std::size_t>(k)];
            if ((cc & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (len == 2 && cp < 0x80) return false;
        if (len == 3 && cp < 0x800) return false;
        if (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) return false;
        if (cp >= 0xD800 && cp <= 0xDFFF) return false;
        i += static_cast<std::size_t>(len);
    }
    return true;
}

namespace {

TextDecodeResult decode_text_raw(const std::uint8_t* data, std::size_t size) {
    TextDecodeResult result;
    if (size == 0) {
        result.ok = true;
        result.encoding = "utf-8";
        return result;
    }
    if (data == nullptr) return result;
    if (size >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF) {
        // Only trust the BOM when the remaining bytes are valid UTF-8;
        // otherwise fall through to the other encodings.
        if (is_valid_utf8(data + 3, size - 3)) {
            result.text.assign(reinterpret_cast<const char*>(data + 3), size - 3);
            result.encoding = "utf-8-sig";
            result.ok = true;
            return result;
        }
    }
    if (size >= 2 && data[0] == 0xFF && data[1] == 0xFE) {
        return decode_utf16(data + 2, size - 2, false);
    }
    if (size >= 2 && data[0] == 0xFE && data[1] == 0xFF) {
        return decode_utf16(data + 2, size - 2, true);
    }
    // BOM-less UTF-16: ASCII characters concentrate NUL bytes on one parity
    // (odd for LE, even for BE). Check before is_valid_utf8(), which otherwise
    // accepts NUL bytes as valid ASCII.
    if (size >= 4 && (size & 1u) == 0) {
        const std::size_t sample = std::min<std::size_t>(size, 4096);
        std::size_t nul_even = 0;
        std::size_t nul_odd = 0;
        for (std::size_t i = 0; i < sample; ++i) {
            if (data[i] != 0) continue;
            if ((i & 1u) == 0) ++nul_even;
            else ++nul_odd;
        }
        if (nul_even + nul_odd >= 4) {
            if (nul_even == 0 && nul_odd > 0) return decode_utf16(data, size, false);
            if (nul_odd == 0 && nul_even > 0) return decode_utf16(data, size, true);
        }
    }
    if (is_valid_utf8(data, size)) {
        result.text.assign(reinterpret_cast<const char*>(data), size);
        result.encoding = "utf-8";
        result.ok = true;
        return result;
    }
    bool has_hangul = false;
    if (looks_like_cp949(data, size, has_hangul) && has_hangul) {
        std::string converted;
        if (codepage_to_utf8(949, data, size, converted)) {
            result.text = std::move(converted);
            result.encoding = "cp949";
            result.ok = true;
            return result;
        }
    }
    bool has_kana = false;
    if (looks_like_shift_jis(data, size, has_kana) && has_kana) {
        std::string converted;
        if (codepage_to_utf8(932, data, size, converted)) {
            result.text = std::move(converted);
            result.encoding = "shift-jis";
            result.ok = true;
            return result;
        }
    }
    result.text = latin1_to_utf8(data, size);
    result.encoding = "latin-1";
    result.ok = true;
    return result;
}

void normalize_newlines(std::string& text) {
    if (text.find('\r') == std::string::npos) return;
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\r') {
            out.push_back('\n');
            if (i + 1 < text.size() && text[i + 1] == '\n') ++i;
        } else {
            out.push_back(c);
        }
    }
    text = std::move(out);
}

}  // namespace

TextDecodeResult decode_text_bytes(const std::uint8_t* data, std::size_t size) {
    TextDecodeResult result = decode_text_raw(data, size);
    if (result.ok) normalize_newlines(result.text);
    return result;
}

namespace {

struct ZipReaderGuard {
    mz_zip_archive* zip = nullptr;
    ZipReaderGuard() = default;
    ~ZipReaderGuard() {
        if (zip != nullptr) mz_zip_reader_end(zip);
    }
    ZipReaderGuard(const ZipReaderGuard&) = delete;
    ZipReaderGuard& operator=(const ZipReaderGuard&) = delete;
};

struct DocxExtractBuffer {
    std::string data;
    std::size_t cap = 0;
    bool capped = false;
};

// Streaming sink for mz_zip_reader_extract_to_callback: returns 0 (abort) the
// moment the cumulative output would exceed the cap, so a ZIP bomb with a
// spoofed header can never inflate past the shared DOCX XML budget.
size_t docx_extract_callback(void* opaque, mz_uint64 /*file_ofs*/, const void* buf, size_t n) {
    auto* ctx = static_cast<DocxExtractBuffer*>(opaque);
    if (n > ctx->cap - ctx->data.size()) {
        ctx->capped = true;
        return 0;
    }
    ctx->data.append(static_cast<const char*>(buf), n);
    return n;
}

bool is_word_aux_xml(const std::string& name) {
    if (name.size() <= 4 || name.compare(name.size() - 4, 4, ".xml") != 0) return false;
    const auto flat_under = [&name](const char* prefix) {
        const std::size_t plen = std::strlen(prefix);
        if (name.size() <= plen || name.compare(0, plen, prefix) != 0) return false;
        return name.find('/', plen) == std::string::npos;
    };
    if (flat_under("word/header") || flat_under("word/footer")) return true;
    return name == "word/footnotes.xml" || name == "word/comments.xml";
}

// UTF-8-safe byte truncation for stderr snippets (never splits a codepoint).
std::string truncate_utf8_safe(std::string_view text, std::size_t max_bytes) {
    if (text.size() <= max_bytes) return std::string(text);
    std::size_t cut = max_bytes;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0u) == 0x80u) --cut;
    return std::string(text.substr(0, cut)) + "...";
}

}  // namespace

DocExtractResult extract_docx(const std::filesystem::path& path) {
    DocExtractResult result;
    result.kind = "docx";
    const auto bytes = platform::read_file_bytes(path, kMaxDocxFileBytes);
    if (!bytes) {
        result.error = "cannot read file or file exceeds the 128 MiB cap";
        return result;
    }
    mz_zip_archive zip{};
    if (mz_zip_reader_init_mem(&zip, bytes->data(), bytes->size(), 0) == MZ_FALSE) {
        result.error = "not a valid ZIP/DOCX container";
        return result;
    }
    ZipReaderGuard guard;
    guard.zip = &zip;

    int document_index = -1;
    std::vector<std::pair<std::string, mz_uint>> headers;
    std::vector<std::pair<std::string, mz_uint>> footers;
    std::vector<std::pair<std::string, mz_uint>> extras;
    const mz_uint file_count = mz_zip_reader_get_num_files(&zip);
    for (mz_uint idx = 0; idx < file_count; ++idx) {
        mz_zip_archive_file_stat stat{};
        // Fail closed: unreadable entry metadata means the archive cannot be
        // trusted (spoofed or truncated central directory).
        if (mz_zip_reader_file_stat(&zip, idx, &stat) == MZ_FALSE) {
            result.error = "failed to read ZIP entry metadata (corrupt or hostile archive)";
            return result;
        }
        if (stat.m_is_directory) continue;
        const std::string name(stat.m_filename);
        if (name == "word/document.xml") {
            document_index = static_cast<int>(idx);
        } else if (is_word_aux_xml(name)) {
            if (name.rfind("word/header", 0) == 0) {
                headers.emplace_back(name, idx);
            } else if (name.rfind("word/footer", 0) == 0) {
                footers.emplace_back(name, idx);
            } else {
                extras.emplace_back(name, idx);
            }
        }
    }
    if (document_index < 0) {
        result.error = "word/document.xml not found in the DOCX archive";
        return result;
    }
    const auto by_name = [](const std::pair<std::string, mz_uint>& a,
                            const std::pair<std::string, mz_uint>& b) {
        return a.first < b.first;
    };
    std::sort(headers.begin(), headers.end(), by_name);
    std::sort(footers.begin(), footers.end(), by_name);
    std::sort(extras.begin(), extras.end(), by_name);

    std::size_t remaining = kMaxDocxXmlBytes;  // shared across every part
    DocxStats stats;
    std::string text;
    const auto read_entry = [&](const std::string& name, mz_uint index,
                                std::string& out) -> bool {
        DocxExtractBuffer buffer;
        buffer.cap = remaining;
        const mz_bool ok =
            mz_zip_reader_extract_to_callback(&zip, index, &docx_extract_callback, &buffer, 0);
        if (ok == MZ_FALSE) {
            result.error = buffer.capped
                               ? name + " exceeds the 64 MiB total DOCX XML extraction cap"
                               : "failed to inflate " + name;
            return false;
        }
        remaining -= buffer.data.size();
        out = std::move(buffer.data);
        return true;
    };
    const auto read_section_parts =
        [&](const std::vector<std::pair<std::string, mz_uint>>& parts) -> bool {
        for (const auto& part : parts) {
            std::string xml;
            if (!read_entry(part.first, part.second, xml)) return false;
            if (xml.empty()) continue;
            std::string part_text = extract_word_xml_text(xml, stats);
            if (part_text.empty()) continue;
            if (!text.empty()) text += "\n";
            text += "--- " + part.first + " ---\n";
            text += part_text;
        }
        return true;
    };

    std::string document_xml;
    if (!read_entry("word/document.xml", static_cast<mz_uint>(document_index), document_xml)) {
        return result;
    }
    if (document_xml.empty()) {
        result.error = "failed to inflate word/document.xml";
        return result;
    }
    if (!read_section_parts(headers)) return result;
    {
        std::string body = extract_word_xml_text(document_xml, stats);
        document_xml.clear();
        document_xml.shrink_to_fit();
        if (!body.empty()) {
            if (!text.empty()) text += "\n";
            text += body;
        }
    }
    if (!read_section_parts(footers)) return result;
    if (!read_section_parts(extras)) return result;
    normalize_extracted_text(text);
    result.ok = true;
    result.text = std::move(text);
    result.paragraphs = stats.paragraphs;
    result.tables = stats.tables;
    return result;
}

DocExtractResult extract_pdf(const std::filesystem::path& path) {
    DocExtractResult result;
    result.kind = "pdf";
    platform::ProcessSpec spec;
    std::string resolved;
    const auto& configured = settings::instance().inspect.pdftotext_path;
    if (!configured.empty()) {
        const std::filesystem::path configured_path = platform::path_from_utf8(configured);
        std::error_code ec;
        if (!configured_path.is_absolute() || !std::filesystem::is_regular_file(configured_path, ec)) {
            result.error = "configured pdftotext_path must be an absolute path to an existing file";
            return result;
        }
        resolved = platform::path_to_utf8(configured_path);
    } else {
        resolved = platform::resolve_executable("pdftotext");
    }
    if (resolved.empty()) {
        result.error = "pdftotext CLI not available (install Poppler and add pdftotext to PATH)";
        return result;
    }
    spec.command = resolved;
    // Force UTF-8 output: without -enc the Windows build writes text in the
    // system ANSI code page and non-ASCII PDF text gets garbled.
    spec.args = {"-enc", "UTF-8", platform::path_to_utf8(path), "-"};
    spec.timeout_ms = 10000;
    spec.max_output_bytes = 4 * 1024 * 1024;
    platform::ProcessResult proc;
    try {
        proc = platform::ProcessRunner::run(spec);
    } catch (const std::exception&) {
        result.error = "pdftotext CLI not available (install Poppler and add pdftotext to PATH)";
        return result;
    }
    if (proc.timed_out) {
        result.error = "pdftotext timed out after 10 s";
        return result;
    }
    if (proc.exit_code != 0) {
        result.error = "pdftotext exited with code " + std::to_string(proc.exit_code);
        const std::string err = trim_copy(proc.stderr_text);
        if (!err.empty()) {
            result.error += ": " + truncate_utf8_safe(err, 300);
        } else {
            const std::string out = trim_copy(proc.stdout_text);
            if (!out.empty()) result.error += ": " + truncate_utf8_safe(out, 300);
        }
        return result;
    }
    const std::string& raw = proc.stdout_text;
    int pages = 0;
    std::string text;
    text.reserve(raw.size());
    for (const char c : raw) {
        if (c == '\f') {
            ++pages;
            if (!text.empty() && text.back() != '\n') text.push_back('\n');
        } else if (c != '\r') {
            text.push_back(c);
        }
    }
    if (pages == 0 && !raw.empty()) pages = 1;
    result.ok = true;
    result.pages = pages;
    result.text = std::move(text);
    return result;
}

}  // namespace vibezoo::vision
