// VibeZoo native -- SSRF-hardened URL validation and HTTP redirect loop.
#include "web/http_client.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#endif

#if defined(_WIN32) && defined(_MSC_VER)
#pragma comment(lib, "normaliz.lib")  // IdnToAscii (FIX-050)
#endif

#include "platform/platform.hpp"

namespace vibezoo::web {
namespace {

std::string lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool is_url_forbidden_char(unsigned char c) { return c <= 0x20 || c == 0x7F; }

// RFC 9110 token characters for header field names.
bool is_header_token_char(unsigned char c) {
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) return true;
    switch (c) {
        case '!':
        case '#':
        case '$':
        case '%':
        case '&':
        case '\'':
        case '*':
        case '+':
        case '-':
        case '.':
        case '^':
        case '_':
        case '`':
        case '|':
        case '~':
            return true;
        default:
            return false;
    }
}

// Strict dotted-quad only: exactly four decimal octets 0-255 with no leading
// zeros (0177.0.0.1 is an octal alias for loopback that Windows inet_addr
// would still resolve). Anything else falls through to DNS resolution, so the
// validator and the transport can never disagree about what the host is.
bool parse_ipv4_literal(const std::string& host, std::uint8_t out[4]) {
    int part = 0;
    int value = 0;
    int digits = 0;
    for (std::size_t i = 0; i <= host.size(); ++i) {
        const char c = i < host.size() ? host[i] : '.';
        if (c >= '0' && c <= '9') {
            if (digits == 1 && value == 0) return false;  // leading zero
            value = value * 10 + (c - '0');
            ++digits;
            if (value > 255 || digits > 3) return false;
            continue;
        }
        if (c != '.') return false;
        if (digits == 0 || part >= 4) return false;
        out[part++] = static_cast<std::uint8_t>(value);
        value = 0;
        digits = 0;
    }
    return part == 4;
}

// All-digits-and-dots host that is not a strict dotted-quad (e.g. the octal
// alias "0177.0.0.1"). Such names cannot be legitimate public hostnames.
bool is_numeric_ip_alias(const std::string& host) {
    if (host.empty()) return false;
    bool any_dot = false;
    for (const char c : host) {
        if (c == '.') {
            any_dot = true;
            continue;
        }
        if (c < '0' || c > '9') return false;
    }
    return any_dot;
}

std::string format_ipv4(const std::uint8_t ip[4]) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u", static_cast<unsigned>(ip[0]),
                  static_cast<unsigned>(ip[1]), static_cast<unsigned>(ip[2]),
                  static_cast<unsigned>(ip[3]));
    return buf;
}

std::string format_ipv6(const std::uint8_t ip[16]) {
    char buf[64];
    if (::inet_ntop(AF_INET6, ip, buf, sizeof(buf)) != nullptr) return buf;
    return "::";
}

#ifdef _WIN32
void ensure_winsock() {
    static const bool started = [] {
        WSADATA data{};
        return ::WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    (void)started;
}
#endif

bool has_non_ascii(std::string_view s) {
    for (const char c : s) {
        if (static_cast<unsigned char>(c) >= 0x80) return true;
    }
    return false;
}

#ifndef _WIN32
constexpr std::uint32_t kPunycodeBase = 36;
constexpr std::uint32_t kPunycodeTmin = 1;
constexpr std::uint32_t kPunycodeTmax = 26;
constexpr std::uint32_t kPunycodeSkew = 38;
constexpr std::uint32_t kPunycodeDamp = 700;
constexpr std::uint32_t kPunycodeInitialBias = 72;
constexpr std::uint32_t kPunycodeInitialN = 128;

char punycode_digit(std::uint32_t digit) {
    return digit < 26 ? static_cast<char>('a' + digit) : static_cast<char>('0' + (digit - 26));
}

std::uint32_t punycode_adapt(std::uint32_t delta, std::uint32_t num_points, bool first_time) {
    delta = first_time ? delta / kPunycodeDamp : delta / 2;
    delta += delta / num_points;
    std::uint32_t k = 0;
    while (delta > ((kPunycodeBase - kPunycodeTmin) * kPunycodeTmax) / 2) {
        delta /= kPunycodeBase - kPunycodeTmin;
        k += kPunycodeBase;
    }
    return k + ((kPunycodeBase - kPunycodeTmin + 1) * delta) / (delta + kPunycodeSkew);
}

bool decode_utf8_codepoints(std::string_view text, std::u32string& out) {
    out.clear();
    std::size_t i = 0;
    while (i < text.size()) {
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        std::size_t length = 0;
        std::uint32_t cp = 0;
        if (lead < 0x80) {
            length = 1;
            cp = lead;
        } else if ((lead & 0xE0) == 0xC0) {
            length = 2;
            cp = lead & 0x1F;
        } else if ((lead & 0xF0) == 0xE0) {
            length = 3;
            cp = lead & 0x0F;
        } else if ((lead & 0xF8) == 0xF0) {
            length = 4;
            cp = lead & 0x07;
        } else {
            return false;
        }
        if (length > text.size() - i) return false;
        for (std::size_t k = 1; k < length; ++k) {
            const unsigned char cont = static_cast<unsigned char>(text[i + k]);
            if ((cont & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (cont & 0x3F);
        }
        if (length == 2 && cp < 0x80) return false;
        if (length == 3 && cp < 0x800) return false;
        if (length == 4 && (cp < 0x10000 || cp > 0x10FFFF)) return false;
        if (cp >= 0xD800 && cp <= 0xDFFF) return false;
        out.push_back(static_cast<char32_t>(cp));
        i += length;
    }
    return true;
}

bool punycode_encode_label(std::string_view label, std::string& out) {
    std::u32string cps;
    if (!decode_utf8_codepoints(label, cps) || cps.empty()) return false;
    bool all_ascii = true;
    for (const char32_t cp : cps) {
        if (cp < 0x80) {
            const bool ldh = (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') ||
                             (cp >= '0' && cp <= '9') || cp == '-';
            if (!ldh) return false;
        } else {
            all_ascii = false;
        }
    }
    if (all_ascii) {
        out.assign(label);
        return true;
    }

    std::string encoded;
    std::size_t basic = 0;
    for (const char32_t cp : cps) {
        if (cp < 0x80) {
            encoded.push_back(static_cast<char>(cp));
            ++basic;
        }
    }
    if (basic > 0) encoded.push_back('-');

    std::uint32_t n = kPunycodeInitialN;
    std::uint32_t delta = 0;
    std::uint32_t bias = kPunycodeInitialBias;
    std::size_t handled = basic;
    while (handled < cps.size()) {
        std::uint32_t m = 0xFFFFFFFFu;
        for (const char32_t cp : cps) {
            const auto c = static_cast<std::uint32_t>(cp);
            if (c >= n && c < m) m = c;
        }
        if (m == 0xFFFFFFFFu) return false;
        const std::uint64_t step =
            static_cast<std::uint64_t>(m - n) * static_cast<std::uint64_t>(handled + 1);
        if (step > 0xFFFFFFFFull - delta) return false;
        delta += static_cast<std::uint32_t>(step);
        n = m;
        for (const char32_t cp : cps) {
            const auto c = static_cast<std::uint32_t>(cp);
            if (c < n) {
                if (delta == 0xFFFFFFFFu) return false;
                ++delta;
            } else if (c == n) {
                std::uint32_t q = delta;
                for (std::uint32_t k = kPunycodeBase;; k += kPunycodeBase) {
                    const std::uint32_t t =
                        k <= bias ? kPunycodeTmin
                                  : (k >= bias + kPunycodeTmax ? kPunycodeTmax : k - bias);
                    if (q < t) break;
                    encoded.push_back(punycode_digit(t + (q - t) % (kPunycodeBase - t)));
                    q = (q - t) / (kPunycodeBase - t);
                }
                encoded.push_back(punycode_digit(q));
                bias = punycode_adapt(delta, static_cast<std::uint32_t>(handled + 1),
                                      handled == basic);
                delta = 0;
                ++handled;
            }
        }
        if (delta == 0xFFFFFFFFu) return false;
        ++delta;
        ++n;
    }

    out = "xn--" + encoded;
    return out.size() <= 63;
}

bool idn_to_ascii_posix(const std::string& host, std::string& out) {
    out.clear();
    std::string_view name(host);
    bool trailing_dot = false;
    if (!name.empty() && name.back() == '.') {
        trailing_dot = true;
        name.remove_suffix(1);
    }
    if (name.empty()) return false;
    std::string result;
    std::size_t pos = 0;
    while (pos <= name.size()) {
        const std::size_t dot = name.find('.', pos);
        const std::string_view label =
            dot == std::string_view::npos ? name.substr(pos) : name.substr(pos, dot - pos);
        if (label.empty()) return false;
        std::string encoded;
        if (!punycode_encode_label(label, encoded)) return false;
        result += encoded;
        if (dot == std::string_view::npos) break;
        result.push_back('.');
        pos = dot + 1;
    }
    if (trailing_dot) result.push_back('.');
    if (result.empty() || has_non_ascii(result) || result.size() > 253) return false;
    out = lower_ascii(result);
    return !out.empty();
}
#endif

// Converts an internationalized host name to its Punycode ASCII form so that
// getaddrinfo() and WinHttpConnect() (which performs its own IDN conversion)
// always receive the exact same host string (FIX-050).
bool idn_to_ascii(const std::string& host, std::string& out) {
#ifdef _WIN32
    const std::wstring wide = platform::utf8_to_utf16(host);
    if (wide.empty()) return false;
    const int length = static_cast<int>(wide.size());
    const int needed = ::IdnToAscii(IDN_USE_STD3_ASCII_RULES, wide.c_str(), length, nullptr, 0);
    if (needed <= 0) return false;
    std::wstring buffer(static_cast<std::size_t>(needed), L'\0');
    const int written =
        ::IdnToAscii(IDN_USE_STD3_ASCII_RULES, wide.c_str(), length, buffer.data(), needed);
    if (written <= 0) return false;
    buffer.resize(static_cast<std::size_t>(written));
    while (!buffer.empty() && buffer.back() == L'\0') buffer.pop_back();
    if (buffer.empty()) return false;
    std::string ascii = platform::utf16_to_utf8(buffer);
    if (ascii.empty() || has_non_ascii(ascii) || ascii.size() > 253) return false;
    for (const char c : ascii) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u <= 0x20 || u == 0x7F) return false;
    }
    out = lower_ascii(ascii);
    return !out.empty();
#else
    return idn_to_ascii_posix(host, out);
#endif
}

std::string host_ascii_or_raw(const std::string& host) {
    if (!has_non_ascii(host)) return lower_ascii(host);
    std::string ascii;
    if (idn_to_ascii(host, ascii)) return ascii;
    return lower_ascii(host);
}

bool ends_with(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}

bool is_local_host_name(std::string_view host) {
    std::string h(host);
    if (!h.empty() && h.back() == '.') h.pop_back();
    if (h.empty()) return false;
    return h == "localhost" || ends_with(h, ".localhost") || ends_with(h, ".local") ||
           ends_with(h, ".internal");
}

std::string normalize_path_segments(std::string_view path) {
    std::vector<std::string> segs;
    bool trailing_slash = !path.empty() && path.back() == '/';
    std::size_t i = 0;
    while (i < path.size()) {
        const std::size_t slash = path.find('/', i);
        const std::string_view seg =
            slash == std::string_view::npos ? path.substr(i) : path.substr(i, slash - i);
        if (seg == "..") {
            if (!segs.empty()) segs.pop_back();
            trailing_slash = true;
        } else if (seg == ".") {
            trailing_slash = true;
        } else if (!seg.empty()) {
            segs.push_back(std::string(seg));
            trailing_slash = false;
        }
        if (slash == std::string_view::npos) break;
        i = slash + 1;
        if (i == path.size()) trailing_slash = true;
    }
    std::string out = "/";
    for (std::size_t k = 0; k < segs.size(); ++k) {
        if (k > 0) out.push_back('/');
        out += segs[k];
    }
    if (trailing_slash && !segs.empty() && out.back() != '/') out.push_back('/');
    return out;
}

std::string normalize_path_and_query(std::string_view path_query) {
    const std::size_t qpos = path_query.find_first_of("?#");
    const std::string_view path = qpos == std::string_view::npos ? path_query : path_query.substr(0, qpos);
    const std::string_view tail = qpos == std::string_view::npos ? std::string_view() : path_query.substr(qpos);
    std::string out = normalize_path_segments(path.empty() ? std::string_view("/") : path);
    if (!tail.empty() && tail.front() == '?') out += std::string(tail);
    return out;
}

std::string trim_copy(std::string_view s) {
    std::size_t begin = 0;
    std::size_t end = s.size();
    while (begin < end && (s[begin] == ' ' || s[begin] == '\t' || s[begin] == '\r' || s[begin] == '\n')) {
        ++begin;
    }
    while (end > begin &&
           (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return std::string(s.substr(begin, end - begin));
}

// Safe headers permitted across a cross-origin redirect (FUP-026). Everything
// else (including custom auth headers such as X-Subscription-Token or
// Ocp-Apim-Subscription-Key) is stripped on cross-origin redirects.
bool is_safe_cross_origin_header(std::string_view lower_name) {
    return lower_name == "accept" || lower_name == "accept-encoding" ||
           lower_name == "accept-language" || lower_name == "cache-control" ||
           lower_name == "pragma" || lower_name == "user-agent" ||
           lower_name == "content-type" || lower_name == "content-length" ||
           lower_name == "if-modified-since" || lower_name == "if-none-match";
}

// Headers that carry credentials and must never follow a redirect to a
// different origin (FIX-003, FUP-026).
bool is_sensitive_header_name(std::string_view lower_name) {
    if (lower_name == "authorization" || lower_name == "proxy-authorization" ||
        lower_name == "cookie" || lower_name == "x-api-key" || lower_name == "api-key" ||
        lower_name == "x-auth-token") {
        return true;
    }
    return lower_name.find("token") != std::string_view::npos ||
           lower_name.find("key") != std::string_view::npos ||
           lower_name.find("auth") != std::string_view::npos ||
           lower_name.find("secret") != std::string_view::npos ||
           lower_name.find("cookie") != std::string_view::npos;
}

bool has_sensitive_credentials(const HttpRequest& request) {
    for (const auto& kv : request.headers) {
        const std::string lower = lower_ascii(kv.first);
        if (!is_safe_cross_origin_header(lower) || is_sensitive_header_name(lower)) return true;
    }
    return false;
}

// Shared URL validation core. resolve_dns=false is the explicit-proxy mode:
// the proxy resolves the target name, so only literal-IP and local-name blocks
// apply (see validate_url_impl for the trade-off note).
UrlValidation validate_url_impl(std::string_view url, bool allow_local_network, bool resolve_dns) {
    UrlValidation out;
    out.parsed = parse_url(url);
    if (!out.parsed.valid) {
        out.error = out.parsed.error;
        out.error_code = "bad_url";
        return out;
    }
    ParsedUrl& p = out.parsed;
#ifdef _WIN32
    ensure_winsock();
#endif
    if (!p.is_ipv6_literal && has_non_ascii(p.host)) {
        std::string ascii_host;
        if (!idn_to_ascii(p.host, ascii_host)) {
            out.error = "host name '" + p.host + "' cannot be converted to Punycode";
            out.error_code = "bad_url";
            return out;
        }
        p.host = ascii_host;
    }
    if (!p.is_ipv6_literal && is_local_host_name(p.host)) {
        if (!allow_local_network) {
            out.error = "host '" + p.host + "' is a local-only name (SSRF blocked)";
            out.error_code = "ssrf_blocked";
            return out;
        }
    }
    std::uint8_t v4[4] = {};
    if (!p.is_ipv6_literal && parse_ipv4_literal(p.host, v4)) {
        out.resolved_ips.push_back(format_ipv4(v4));
        if (!allow_local_network && is_ipv4_denied(v4)) {
            out.error = "target IP " + format_ipv4(v4) +
                        " is in a private/loopback/link-local range (SSRF blocked)";
            out.error_code = "ssrf_blocked";
            return out;
        }
        out.ok = true;
        return out;
    }
    if (!p.is_ipv6_literal &&
        (is_numeric_ip_alias(p.host) ||
         (p.host.size() > 2 &&
          (p.host.rfind("0x", 0) == 0 || p.host.rfind("0X", 0) == 0)))) {
        // Deterministic alias rejection: BSD/macOS resolvers accept leading-
        // zero (octal/decimal) and 0x hex IPv4 aliases that Windows and glibc
        // refuse, which would make the SSRF verdict OS-dependent. Anything
        // that looks numeric but is not a strict dotted-quad never reaches DNS.
        out.error = "invalid IPv4 literal alias '" + p.host + "'";
        out.error_code = "bad_url";
        return out;
    }
    if (p.is_ipv6_literal) {
        std::uint8_t v6[16] = {};
        if (::inet_pton(AF_INET6, p.host.c_str(), v6) != 1) {
            out.error = "invalid IPv6 literal '" + p.host + "'";
            out.error_code = "bad_url";
            return out;
        }
        out.resolved_ips.push_back(format_ipv6(v6));
        if (!allow_local_network && is_ipv6_denied(v6)) {
            out.error = "target IP " + format_ipv6(v6) +
                        " is in a private/loopback/link-local range (SSRF blocked)";
            out.error_code = "ssrf_blocked";
            return out;
        }
        out.ok = true;
        return out;
    }
    if (!resolve_dns) {
        // Explicit proxy mode (VIBEZOO_WEB_PROXY=http://[user:pass@]host:port):
        // the proxy performs the name lookup, so a local getaddrinfo() would
        // simply fail on proxy-only corporate networks (and would leak internal
        // host names to the local resolver). Literal IPs and local host names
        // were already judged statically above; for host names the SSRF verdict
        // is delegated to the proxy. That trade-off is the documented price of
        // opting into a proxy (README "VIBEZOO_WEB_PROXY").
        out.ok = true;
        return out;
    }

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    const std::string port_text = std::to_string(p.port);
    const int rc = ::getaddrinfo(p.host.c_str(), port_text.c_str(), &hints, &res);
    if (rc != 0 || res == nullptr) {
        out.error = "DNS resolution failed for host '" + p.host + "'";
        out.error_code = "dns";
        return out;
    }
    bool denied = false;
    std::string denied_ip;
    for (const addrinfo* ai = res; ai != nullptr; ai = ai->ai_next) {
        if (ai->ai_family == AF_INET) {
            const auto* sa = reinterpret_cast<const sockaddr_in*>(ai->ai_addr);
            std::uint8_t ip[4] = {};
            std::memcpy(ip, &sa->sin_addr, 4);
            out.resolved_ips.push_back(format_ipv4(ip));
            if (!allow_local_network && is_ipv4_denied(ip)) {
                denied = true;
                denied_ip = format_ipv4(ip);
            }
        } else if (ai->ai_family == AF_INET6) {
            const auto* sa = reinterpret_cast<const sockaddr_in6*>(ai->ai_addr);
            std::uint8_t ip[16] = {};
            std::memcpy(ip, &sa->sin6_addr, 16);
            out.resolved_ips.push_back(format_ipv6(ip));
            if (!allow_local_network && is_ipv6_denied(ip)) {
                denied = true;
                denied_ip = format_ipv6(ip);
            }
        }
    }
    ::freeaddrinfo(res);
    if (out.resolved_ips.empty()) {
        out.error = "DNS resolution returned no usable addresses for '" + p.host + "'";
        out.error_code = "dns";
        return out;
    }
    if (denied) {
        out.error = "host '" + p.host + "' resolves to denied address " + denied_ip +
                    " (SSRF blocked)";
        out.error_code = "ssrf_blocked";
        return out;
    }
    out.ok = true;
    return out;
}

}  // namespace

// ---------------------------------------------------------------------------
// Transport-facing helpers (defined here; declared in http_client_win32.cpp).
// ---------------------------------------------------------------------------

// Rejects header names outside the RFC 9110 token set and header values that
// carry CR, LF, or NUL (CWE-113 header injection, FIX-048).
bool validate_http_headers(const std::vector<std::pair<std::string, std::string>>& headers,
                           std::string& error) {
    for (const auto& kv : headers) {
        if (kv.first.empty()) {
            error = "invalid characters in HTTP header";
            return false;
        }
        for (const char c : kv.first) {
            if (!is_header_token_char(static_cast<unsigned char>(c))) {
                error = "invalid characters in HTTP header";
                return false;
            }
        }
        for (const char c : kv.second) {
            if (c == '\r' || c == '\n' || c == '\0') {
                error = "invalid characters in HTTP header";
                return false;
            }
        }
    }
    return true;
}

// Redirect decision state machine (FIX-003), exposed so tests can cover the
// HTTPS-to-HTTP downgrade without a TLS fixture.
//   0 = follow (same origin, headers and body may be kept)
//   1 = cross-origin: strip credential headers before following
//   2 = refuse: HTTPS->HTTP downgrade carrying credentials or a request body
//   3 = refuse: cross-origin 307/308 would replay the request body
int redirect_origin_verdict(const ParsedUrl& from, const ParsedUrl& to, int status,
                            bool has_credentials, bool has_body) {
    if (from.scheme == "https" && to.scheme == "http" && (has_credentials || has_body)) return 2;
    if (from.scheme == to.scheme && from.port == to.port &&
        host_ascii_or_raw(from.host) == host_ascii_or_raw(to.host)) {
        return 0;
    }
    if ((status == 307 || status == 308) && has_body) return 3;
    return 1;
}

// ---------------------------------------------------------------------------
ParsedUrl parse_url(std::string_view url) {
    ParsedUrl out;
    if (url.empty()) {
        out.error = "URL is empty";
        return out;
    }
    for (const char ch : url) {
        if (is_url_forbidden_char(static_cast<unsigned char>(ch))) {
            out.error = "URL contains whitespace or control characters";
            return out;
        }
    }
    const std::size_t scheme_sep = url.find("://");
    if (scheme_sep == std::string_view::npos || scheme_sep == 0) {
        out.error = "URL must start with http:// or https://";
        return out;
    }
    const std::string scheme = lower_ascii(url.substr(0, scheme_sep));
    if (scheme != "http" && scheme != "https") {
        out.error = "unsupported URL scheme '" + scheme + "' (only http and https are allowed)";
        return out;
    }
    out.scheme = scheme;
    std::string_view rest = url.substr(scheme_sep + 3);
    const std::size_t hash = rest.find('#');
    if (hash != std::string_view::npos) rest = rest.substr(0, hash);
    std::string_view authority = rest;
    std::string_view path_query;
    const std::size_t slash = rest.find_first_of("/?");
    if (slash != std::string_view::npos) {
        authority = rest.substr(0, slash);
        path_query = rest.substr(slash);
    }
    if (authority.empty()) {
        out.error = "URL has no host";
        return out;
    }
    for (const char ch : authority) {
        const unsigned char cu = static_cast<unsigned char>(ch);
        if (ch == '\\') {
            out.error = "URL authority contains a backslash";
            return out;
        }
        if (cu <= 0x20 || cu == 0x7F) {
            out.error = "URL authority contains whitespace or control characters";
            return out;
        }
    }
    if (authority.find('@') != std::string_view::npos) {
        out.error = "URL credentials (user:pass@host) are not supported";
        return out;
    }
    std::string host;
    std::string port_text;
    if (authority.front() == '[') {
        const std::size_t close = authority.find(']');
        if (close == std::string_view::npos) {
            out.error = "malformed IPv6 literal in URL";
            return out;
        }
        host = std::string(authority.substr(1, close - 1));
        out.is_ipv6_literal = true;
        if (close + 1 < authority.size()) {
            if (authority[close + 1] != ':') {
                out.error = "malformed authority in URL";
                return out;
            }
            port_text = std::string(authority.substr(close + 2));
            if (port_text.find(':') != std::string::npos) {
                out.error = "malformed authority in URL";
                return out;
            }
        }
    } else {
        const std::size_t first_colon = authority.find(':');
        const std::size_t last_colon = authority.rfind(':');
        if (first_colon != std::string_view::npos && first_colon != last_colon) {
            out.error = "malformed authority in URL (unbracketed ':' in host)";
            return out;
        }
        if (last_colon != std::string_view::npos) {
            host = std::string(authority.substr(0, last_colon));
            port_text = std::string(authority.substr(last_colon + 1));
        } else {
            host = std::string(authority);
        }
    }
    if (host.empty()) {
        out.error = "URL has no host";
        return out;
    }
    if (host.size() > 253) {
        out.error = "host name is too long";
        return out;
    }
    out.host = lower_ascii(host);
    int port = scheme == "https" ? 443 : 80;
    if (!port_text.empty()) {
        if (port_text.size() > 5) {
            out.error = "invalid port '" + port_text + "'";
            return out;
        }
        int value = 0;
        for (const char c : port_text) {
            if (c < '0' || c > '9') {
                out.error = "invalid port '" + port_text + "'";
                return out;
            }
            value = value * 10 + (c - '0');
        }
        if (value < 1 || value > 65535) {
            out.error = "port out of range: " + port_text;
            return out;
        }
        port = value;
    }
    out.port = port;
    if (path_query.empty()) {
        out.path_query = "/";
    } else if (path_query.front() == '?') {
        out.path_query = "/" + std::string(path_query);
    } else {
        out.path_query = std::string(path_query);
    }
    out.valid = true;
    return out;
}

// ---------------------------------------------------------------------------
bool is_ipv4_denied(const std::uint8_t ip[4]) {
    const std::uint8_t a = ip[0];
    const std::uint8_t b = ip[1];
    const std::uint8_t c = ip[2];
    if (a == 0) return true;                        // 0.0.0.0/8
    if (a == 10) return true;                       // 10.0.0.0/8
    if (a == 100 && (b & 0xC0) == 64) return true;  // 100.64.0.0/10
    if (a == 127) return true;                      // 127.0.0.0/8
    if (a == 169 && b == 254) return true;          // 169.254.0.0/16
    if (a == 172 && (b & 0xF0) == 16) return true;  // 172.16.0.0/12
    if (a == 192 && b == 0 && c == 0) return true;  // 192.0.0.0/24
    if (a == 192 && b == 0 && c == 2) return true;  // 192.0.2.0/24 (TEST-NET-1)
    if (a == 192 && b == 88 && c == 99) return true;  // 192.88.99.0/24 (6to4 relay)
    if (a == 192 && b == 168) return true;          // 192.168.0.0/16
    if (a == 198 && (b == 18 || b == 19)) return true;  // 198.18.0.0/15 (benchmark)
    if (a == 198 && b == 51 && c == 100) return true;   // 198.51.100.0/24 (TEST-NET-2)
    if (a == 203 && b == 0 && c == 113) return true;    // 203.0.113.0/24 (TEST-NET-3)
    if (a >= 224) return true;                      // 224.0.0.0/4 and 240.0.0.0/4
    return false;
}

bool is_ipv6_denied(const std::uint8_t ip[16]) {
    bool all_zero = true;
    for (int i = 0; i < 16; ++i) {
        if (ip[i] != 0) {
            all_zero = false;
            break;
        }
    }
    if (all_zero) return true;  // ::/128
    bool zero_prefix = true;
    for (int i = 0; i < 15; ++i) {
        if (ip[i] != 0) {
            zero_prefix = false;
            break;
        }
    }
    if (zero_prefix && ip[15] == 1) return true;              // ::1/128
    if (ip[0] == 0x20 && ip[1] == 0x02) return true;          // 2002::/16 (6to4)
    if (ip[0] == 0x20 && ip[1] == 0x01 && ip[2] == 0x00 && ip[3] == 0x00) {
        return true;                                          // 2001:0000::/32 (Teredo)
    }
    if (ip[0] == 0x20 && ip[1] == 0x01 && ip[2] == 0x0D && ip[3] == 0xB8) {
        return true;                                          // 2001:db8::/32 (documentation)
    }
    if (ip[0] == 0x01 && ip[1] == 0x00 && ip[2] == 0x00 && ip[3] == 0x00 && ip[4] == 0x00 &&
        ip[5] == 0x00 && ip[6] == 0x00 && ip[7] == 0x00) {
        return true;                                          // 100::/64 (discard)
    }
    if (ip[0] == 0x00 && ip[1] == 0x64 && ip[2] == 0xFF && ip[3] == 0x9B && ip[4] == 0x00 &&
        ip[5] == 0x01) {
        return true;                                          // 64:ff9b:1::/48 (local NAT64)
    }
    if ((ip[0] & 0xFE) == 0xFC) return true;                  // fc00::/7
    if (ip[0] == 0xFE && (ip[1] & 0xC0) == 0x80) return true;  // fe80::/10
    if (ip[0] == 0xFE && (ip[1] & 0xC0) == 0xC0) return true;  // fec0::/10 (deprecated site-local)
    if (ip[0] == 0xFF) return true;                           // ff00::/8
    bool mapped_prefix = true;
    for (int i = 0; i < 10; ++i) {
        if (ip[i] != 0) {
            mapped_prefix = false;
            break;
        }
    }
    if (mapped_prefix && ip[10] == 0xFF && ip[11] == 0xFF) {
        return is_ipv4_denied(ip + 12);  // ::ffff:0:0/96
    }
    bool compat_prefix = mapped_prefix;
    if (compat_prefix) {
        if (ip[10] == 0 && ip[11] == 0) return is_ipv4_denied(ip + 12);  // ::a.b.c.d
    }
    if (ip[0] == 0x00 && ip[1] == 0x64 && ip[2] == 0xFF && ip[3] == 0x9B) {
        bool nat64_prefix = true;
        for (int i = 4; i < 12; ++i) {
            if (ip[i] != 0) {
                nat64_prefix = false;
                break;
            }
        }
        if (nat64_prefix) return is_ipv4_denied(ip + 12);  // 64:ff9b::/96
    }
    return false;
}

// ---------------------------------------------------------------------------
UrlValidation validate_url_and_resolve_ip(std::string_view url, bool allow_local_network) {
    return validate_url_impl(url, allow_local_network, true);
}

UrlValidation validate_url_for_request(std::string_view url, const HttpClientOptions& options) {
    const bool resolve_dns = !proxy_applies_to_url(url, options);
    return validate_url_impl(url, options.allow_local_network, resolve_dns);
}

// ---------------------------------------------------------------------------
std::string resolve_redirect_url(std::string_view base_url, std::string_view location) {
    const std::string loc = trim_copy(location);
    if (loc.empty()) return {};
    for (const char c : loc) {
        if (is_url_forbidden_char(static_cast<unsigned char>(c))) return {};
    }
    const std::string lower_loc = lower_ascii(loc);
    if (lower_loc.rfind("http://", 0) == 0 || lower_loc.rfind("https://", 0) == 0) {
        return loc;
    }
    const std::size_t proto = loc.find("://");
    if (proto != std::string::npos && proto > 0) {
        bool scheme_like = true;
        for (std::size_t k = 0; k < proto && scheme_like; ++k) {
            const char c = loc[k];
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                            (k > 0 && ((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.'));
            if (!ok) scheme_like = false;
        }
        if (scheme_like) return loc;  // foreign scheme: let the validator reject it
    }
    const ParsedUrl base = parse_url(base_url);
    if (!base.valid) return {};
    const std::string scheme_prefix = base.scheme + "://";
    std::string_view rest = base_url.substr(scheme_prefix.size());
    const std::size_t authority_end = rest.find_first_of("/?#");
    const std::string authority(rest.substr(0, authority_end));
    if (authority.empty()) return {};
    const std::string origin = scheme_prefix + authority;

    if (loc.rfind("//", 0) == 0) return base.scheme + ":" + loc;
    if (loc[0] == '/') return origin + normalize_path_and_query(loc);
    if (loc[0] == '?') {
        const std::string base_path = normalize_path_segments(
            base.path_query.substr(0, base.path_query.find('?')));
        return origin + base_path + loc;
    }
    if (loc[0] == '#') {
        return origin + normalize_path_and_query(base.path_query);
    }
    const std::string base_path = base.path_query.substr(0, base.path_query.find('?'));
    const std::size_t last_slash = base_path.rfind('/');
    const std::string dir = last_slash == std::string::npos
                                ? std::string("/")
                                : base_path.substr(0, last_slash + 1);
    return origin + normalize_path_and_query(dir + loc);
}

// ---------------------------------------------------------------------------
HttpResponse http_request(const HttpRequest& request, const HttpClientOptions& options) {
    {
        std::string header_error;
        if (!validate_http_headers(request.headers, header_error)) {
            HttpResponse fail;
            fail.error = header_error;
            fail.error_code = "bad_header";
            fail.final_url = request.url;
            return fail;
        }
    }
    HttpRequest current = request;
    if (current.method.empty()) current.method = "GET";
    const long long base_timeout_ms = options.timeout_ms > 0 ? options.timeout_ms : 15000;
    // One wall-clock deadline covers every redirect hop plus the body stream
    // (FIX-081 slow-drip defense); honor caller timeout without a 30s floor (FUP-025).
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(base_timeout_ms * 2);
    std::string current_url = request.url;
    int redirects = 0;
    for (int hop = 0; hop < 200; ++hop) {
        const bool proxy_for_hop = proxy_applies_to_url(current_url, options);
        const UrlValidation validation =
            validate_url_impl(current_url, options.allow_local_network, !proxy_for_hop);
        if (!validation.ok) {
            HttpResponse fail;
            fail.error = validation.error;
            fail.error_code = validation.error_code;
            fail.blocked_by_ssrf = validation.error_code == "ssrf_blocked";
            fail.final_url = current_url;
            fail.redirects = redirects;
            return fail;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            HttpResponse fail;
            fail.error = "request exceeded its total wall-clock deadline";
            fail.error_code = "timeout";
            fail.final_url = current_url;
            fail.redirects = redirects;
            return fail;
        }
        const long long remaining_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        HttpClientOptions hop_options = options;
        hop_options.timeout_ms =
            static_cast<int>(std::max<long long>(1, std::min(base_timeout_ms, remaining_ms)));
        current.url = current_url;
        HttpResponse resp = perform_http_once(current, hop_options, validation.parsed);
        resp.final_url = current_url;
        resp.redirects = redirects;
        if (!resp.ok) return resp;
        const bool redirect_status = resp.status == 301 || resp.status == 302 ||
                                     resp.status == 303 || resp.status == 307 ||
                                     resp.status == 308;
        if (!redirect_status || resp.location.empty()) return resp;
        if (redirects >= options.max_redirects) {
            HttpResponse fail;
            fail.error = "too many redirects (limit " + std::to_string(options.max_redirects) + ")";
            fail.error_code = "too_many_redirects";
            fail.final_url = current_url;
            fail.redirects = redirects;
            return fail;
        }
        const std::string next = resolve_redirect_url(current_url, resp.location);
        if (next.empty()) {
            HttpResponse fail;
            fail.error = "invalid redirect Location header";
            fail.error_code = "bad_redirect";
            fail.final_url = current_url;
            fail.redirects = redirects;
            return fail;
        }
        const ParsedUrl next_parsed = parse_url(next);
        if (next_parsed.valid) {
            const int verdict =
                redirect_origin_verdict(validation.parsed, next_parsed, resp.status,
                                        has_sensitive_credentials(current), !current.body.empty());
            if (verdict == 2) {
                HttpResponse fail;
                fail.error = "refused HTTPS-to-HTTP redirect with credentials or request body";
                fail.error_code = "insecure_redirect";
                fail.final_url = current_url;
                fail.redirects = redirects;
                return fail;
            }
            if (verdict == 3) {
                HttpResponse fail;
                fail.error =
                    "refused cross-origin redirect that would replay the request body";
                fail.error_code = "cross_origin_redirect_body";
                fail.final_url = current_url;
                fail.redirects = redirects;
                return fail;
            }
            if (verdict == 1) {
                current.headers.erase(
                    std::remove_if(current.headers.begin(), current.headers.end(),
                                   [](const std::pair<std::string, std::string>& kv) {
                                       return !is_safe_cross_origin_header(lower_ascii(kv.first));
                                   }),
                    current.headers.end());
            }
        }
        if (resp.status == 303 ||
            ((resp.status == 301 || resp.status == 302) && current.method != "GET" &&
             current.method != "HEAD")) {
            current.method = "GET";
            current.body.clear();
            current.headers.erase(
                std::remove_if(current.headers.begin(), current.headers.end(),
                               [](const std::pair<std::string, std::string>& kv) {
                                   const std::string name = lower_ascii(kv.first);
                                   return name == "content-type" || name == "content-length";
                               }),
                current.headers.end());
        }
        current_url = next;
        ++redirects;
    }
    HttpResponse fail;
    fail.error = "redirect loop limit reached";
    fail.error_code = "too_many_redirects";
    fail.final_url = current_url;
    fail.redirects = redirects;
    return fail;
}

HttpResponse http_get(std::string_view url, const HttpClientOptions& options) {
    HttpRequest request;
    request.method = "GET";
    request.url = std::string(url);
    return http_request(request, options);
}

HttpResponse http_post(std::string_view url, std::string_view body, std::string_view content_type,
                       const HttpClientOptions& options) {
    HttpRequest request;
    request.method = "POST";
    request.url = std::string(url);
    request.body = std::string(body);
    if (!content_type.empty()) {
        request.headers.emplace_back("Content-Type", std::string(content_type));
    }
    return http_request(request, options);
}

}  // namespace vibezoo::web
