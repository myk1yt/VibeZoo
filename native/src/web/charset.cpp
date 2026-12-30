// VibeZoo native -- HTTP body charset detection and UTF-8 normalization
// (FIX-053). Windows code pages via MultiByteToWideChar (POSIX has no legacy
// code pages: valid UTF-8 passes through unchanged); the heuristic
// fallback reuses vision::decode_text_bytes().
#include "web/charset.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#ifdef _WIN32
#include <windows.h>
#endif

#include "platform/platform.hpp"
#include "vision/doc_extractor.hpp"

namespace vibezoo::web {
namespace {

char lower_ascii_char(char c) {
    return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
}

std::string lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = lower_ascii_char(c);
    return out;
}

bool ends_with(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}

std::string_view trim_view(std::string_view s) {
    std::size_t begin = 0;
    std::size_t end = s.size();
    while (begin < end && (s[begin] == ' ' || s[begin] == '\t' || s[begin] == '\r' || s[begin] == '\n')) {
        ++begin;
    }
    while (end > begin && (s[end - 1] == '\r' || s[end - 1] == '\n' || s[end - 1] == ' ' || s[end - 1] == '\t')) {
        --end;
    }
    return s.substr(begin, end - begin);
}

// Maps a charset label to a Windows code page. 0 = unknown, 65001 = UTF-8.
unsigned codepage_for_charset(std::string_view label) {
    std::string l;
    l.reserve(label.size());
    for (const char c : label) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u == ' ' || u == '\t' || u == '"' || u == '\'' || u == '\r' || u == '\n') continue;
        l.push_back(lower_ascii_char(c));
    }
    while (!l.empty() && (l.back() == ';' || l.back() == ',')) l.pop_back();
    if (l.empty()) return 0;
    if (l == "utf-8" || l == "utf8" || l == "unicode-1-1-utf-8" || l == "x-unicode20utf8") return 65001;
    if (l == "utf-16" || l == "utf16" || l == "utf-16le" || l == "utf16le" || l == "ucs-2" ||
        l == "unicode" || l == "iso-10646-ucs-2") {
        return 1200;
    }
    if (l == "utf-16be" || l == "utf16be" || l == "unicodefffe") return 1201;
    if (l == "euc-kr" || l == "euckr" || l == "cp949" || l == "windows-949" || l == "ks_c_5601-1987" ||
        l == "ks_c_5601" || l == "ksc5601" || l == "ks_c_5601-1989" || l == "korean" || l == "csksc56011987") {
        return 949;
    }
    if (l == "shift_jis" || l == "shift-jis" || l == "sjis" || l == "cp932" || l == "ms932" ||
        l == "windows-31j" || l == "x-sjis" || l == "csshiftjis" || l == "ms_kanji") {
        return 932;
    }
    if (l == "euc-jp" || l == "eucjp" || l == "x-euc-jp" || l == "cseucpkdfmtjapanese") return 51932;
    if (l == "gbk" || l == "gb2312" || l == "gb_2312-80" || l == "gb2312-80" || l == "x-gbk" ||
        l == "csgb2312") {
        return 936;
    }
    if (l == "gb18030") return 54936;
    if (l == "big5" || l == "big5-hkscs" || l == "cp950" || l == "x-x-big5") return 950;
    if (l == "iso-8859-1" || l == "iso8859-1" || l == "iso88591" || l == "latin1" || l == "latin-1" ||
        l == "l1" || l == "windows-1252" || l == "cp1252" || l == "x-cp1252" || l == "us-ascii" ||
        l == "ascii") {
        return 1252;
    }
    return 0;
}

std::string charset_from_content_type(std::string_view content_type) {
    // Semicolon-separated parameters; look for a `charset=` one.
    std::size_t i = 0;
    while (i <= content_type.size()) {
        const std::size_t semi = content_type.find(';', i);
        const std::string_view param =
            trim_view(semi == std::string_view::npos ? content_type.substr(i)
                                                     : content_type.substr(i, semi - i));
        const std::string lower = lower_ascii(param);
        if (lower.rfind("charset", 0) == 0) {
            std::size_t j = 7;
            while (j < param.size() && (param[j] == ' ' || param[j] == '\t')) ++j;
            if (j < param.size() && param[j] == '=') {
                ++j;
                std::string_view value = trim_view(param.substr(j));
                if (value.size() >= 2 &&
                    ((value.front() == '"' && value.back() == '"') ||
                     (value.front() == '\'' && value.back() == '\''))) {
                    value = value.substr(1, value.size() - 2);
                }
                if (!value.empty()) return std::string(value);
            }
        }
        if (semi == std::string_view::npos) break;
        i = semi + 1;
    }
    return {};
}

// <meta charset="..."> / <meta http-equiv="content-type" content="...; charset=...">
// in the first 4 KiB of the document.
std::string charset_from_meta(std::string_view body) {
    const std::size_t limit = std::min<std::size_t>(body.size(), 4096);
    const std::string window = lower_ascii(body.substr(0, limit));
    std::size_t pos = 0;
    while ((pos = window.find("<meta", pos)) != std::string::npos) {
        std::size_t i = pos + 5;
        if (i < window.size()) {
            const char next = window[i];
            if (next != ' ' && next != '\t' && next != '\r' && next != '\n' && next != '/' &&
                next != '>') {
                pos = i;
                continue;
            }
        }
        const std::size_t end = window.find('>', i);
        if (end == std::string::npos) break;
        const std::string_view tag(window.data() + i, end - i);
        std::size_t c = tag.find("charset");
        while (c != std::string_view::npos) {
            std::size_t j = c + 7;
            while (j < tag.size() && (tag[j] == ' ' || tag[j] == '\t')) ++j;
            if (j < tag.size() && tag[j] == '=') {
                ++j;
                while (j < tag.size() && (tag[j] == ' ' || tag[j] == '\t')) ++j;
                char quote = 0;
                if (j < tag.size() && (tag[j] == '"' || tag[j] == '\'')) {
                    quote = tag[j];
                    ++j;
                }
                std::size_t k = j;
                while (k < tag.size()) {
                    const unsigned char ch = static_cast<unsigned char>(tag[k]);
                    const bool label_char = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') ||
                                            (ch >= 'A' && ch <= 'Z') || ch == '-' || ch == '_' ||
                                            ch == '.' || ch == ':';
                    if (quote != 0 ? tag[k] == quote : !label_char) break;
                    ++k;
                }
                if (k > j) return std::string(tag.substr(j, k - j));
            }
            c = tag.find("charset", c + 7);
        }
        pos = end + 1;
    }
    return {};
}

std::string utf16_bytes_to_utf8(std::string_view bytes, bool big_endian) {
    std::wstring wide;
    wide.reserve(bytes.size() / 2);
    for (std::size_t i = 0; i + 1 < bytes.size(); i += 2) {
        const unsigned char a = static_cast<unsigned char>(bytes[i]);
        const unsigned char b = static_cast<unsigned char>(bytes[i + 1]);
        const unsigned code_unit = big_endian ? (static_cast<unsigned>(a) << 8) | b
                                              : (static_cast<unsigned>(b) << 8) | a;
        wide.push_back(static_cast<wchar_t>(code_unit));
    }
    return platform::utf16_to_utf8(wide);
}

std::optional<std::string> convert_codepage(unsigned codepage, std::string_view input) {
    if (input.empty()) return std::string();
    if (codepage == 1200) return utf16_bytes_to_utf8(input, false);
    if (codepage == 1201) return utf16_bytes_to_utf8(input, true);
#ifdef _WIN32
    if (input.size() > static_cast<std::size_t>(0x7FFFFFFF)) return std::nullopt;
    const int size = static_cast<int>(input.size());
    const int needed = ::MultiByteToWideChar(codepage, 0, input.data(), size, nullptr, 0);
    if (needed <= 0) return std::nullopt;
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    if (::MultiByteToWideChar(codepage, 0, input.data(), size, wide.data(), needed) <= 0) {
        return std::nullopt;
    }
    return platform::utf16_to_utf8(wide);
#else
    (void)codepage;
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(input.data());
    if (!vision::is_valid_utf8(bytes, input.size())) return std::nullopt;
    return std::string(input);
#endif
}

std::optional<std::string> convert_with_label(std::string_view label, std::string_view body) {
    const unsigned codepage = codepage_for_charset(label);
    if (codepage == 0) return std::nullopt;
    if (codepage == 65001) {
        if (!vision::is_valid_utf8(reinterpret_cast<const std::uint8_t*>(body.data()),
                                   body.size())) {
            return std::nullopt;
        }
        return std::string(body);
    }
    return convert_codepage(codepage, body);
}

}  // namespace

bool is_textual_content_type(std::string_view content_type) {
    const std::size_t semi = content_type.find(';');
    const std::string lower =
        lower_ascii(trim_view(semi == std::string_view::npos ? content_type
                                                             : content_type.substr(0, semi)));
    if (lower.empty()) return false;
    if (lower.rfind("text/", 0) == 0) return true;
    if (lower == "application/json" || lower == "application/xml" ||
        lower == "application/javascript" || lower == "application/x-javascript" ||
        lower == "application/ecmascript" || lower == "application/x-www-form-urlencoded" ||
        lower == "application/x-ndjson" || lower == "application/ld+json" ||
        lower == "application/graphql" || lower == "application/yaml" ||
        lower == "application/x-yaml") {
        return true;
    }
    return ends_with(lower, "+xml") || ends_with(lower, "+json");
}

std::string normalize_body_to_utf8(std::string_view content_type, std::string_view body) {
    if (body.empty()) return {};
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(body.data());
    const std::size_t size = body.size();

    // 1. Byte order marks take precedence over every declaration.
    if (size >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) {
        return std::string(body.substr(3));
    }
    if (size >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE) {
        return utf16_bytes_to_utf8(body.substr(2), false);
    }
    if (size >= 2 && bytes[0] == 0xFE && bytes[1] == 0xFF) {
        return utf16_bytes_to_utf8(body.substr(2), true);
    }

    // 2. Content-Type charset parameter.
    const std::string ct_label = charset_from_content_type(content_type);
    if (!ct_label.empty()) {
        if (auto converted = convert_with_label(ct_label, body)) return std::move(*converted);
    }

    // 3. <meta> declaration in the first 4 KiB.
    const std::string meta_label = charset_from_meta(body);
    if (!meta_label.empty()) {
        if (auto converted = convert_with_label(meta_label, body)) return std::move(*converted);
    }

    // 4. Already valid UTF-8.
    if (vision::is_valid_utf8(bytes, size)) return std::string(body);

    // 5. Heuristic fallback (CP949 / Shift-JIS / Latin-1).
    const vision::TextDecodeResult decoded = vision::decode_text_bytes(bytes, size);
    if (decoded.ok && !decoded.text.empty()) return decoded.text;
    return std::string(body);
}

}  // namespace vibezoo::web
