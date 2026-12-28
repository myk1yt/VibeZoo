// VibeZoo native -- SSRF-hardened URL validation and HTTP redirect loop.
#include "web/http_client.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#endif

namespace vibezoo::web {
namespace {

std::string lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool is_url_forbidden_char(unsigned char c) { return c <= 0x20 || c == 0x7F; }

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

}  // namespace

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
        }
    } else {
        const std::size_t colon = authority.rfind(':');
        if (colon != std::string_view::npos) {
            host = std::string(authority.substr(0, colon));
            port_text = std::string(authority.substr(colon + 1));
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
    if (a == 0) return true;                        // 0.0.0.0/8
    if (a == 10) return true;                       // 10.0.0.0/8
    if (a == 100 && (b & 0xC0) == 64) return true;  // 100.64.0.0/10
    if (a == 127) return true;                      // 127.0.0.0/8
    if (a == 169 && b == 254) return true;          // 169.254.0.0/16
    if (a == 172 && (b & 0xF0) == 16) return true;  // 172.16.0.0/12
    if (a == 192 && b == 168) return true;          // 192.168.0.0/16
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
    if ((ip[0] & 0xFE) == 0xFC) return true;                  // fc00::/7
    if (ip[0] == 0xFE && (ip[1] & 0xC0) == 0x80) return true;  // fe80::/10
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
    UrlValidation out;
    out.parsed = parse_url(url);
    if (!out.parsed.valid) {
        out.error = out.parsed.error;
        out.error_code = "bad_url";
        return out;
    }
    const ParsedUrl& p = out.parsed;
#ifdef _WIN32
    ensure_winsock();
#endif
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
    HttpRequest current = request;
    if (current.method.empty()) current.method = "GET";
    std::string current_url = request.url;
    int redirects = 0;
    for (int hop = 0; hop < 200; ++hop) {
        const UrlValidation validation =
            validate_url_and_resolve_ip(current_url, options.allow_local_network);
        if (!validation.ok) {
            HttpResponse fail;
            fail.error = validation.error;
            fail.error_code = validation.error_code;
            fail.blocked_by_ssrf = validation.error_code == "ssrf_blocked";
            fail.final_url = current_url;
            fail.redirects = redirects;
            return fail;
        }
        current.url = current_url;
        HttpResponse resp = perform_http_once(current, options, validation.parsed);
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
