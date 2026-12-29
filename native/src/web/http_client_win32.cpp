// VibeZoo native -- WinHTTP transport for the SSRF-hardened client (blueprint §5.5).
#ifdef _WIN32

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <schannel.h>
#include <winhttp.h>

#include "platform/platform.hpp"
#include "web/charset.hpp"
#include "web/http_client.hpp"

namespace vibezoo::web {

// Defined in http_client.cpp.
bool validate_http_headers(const std::vector<std::pair<std::string, std::string>>& headers,
                           std::string& error);

// Grammar-level parser for VIBEZOO_WEB_PROXY (defined below, exposed for tests).
bool parse_web_proxy(std::string_view raw, int& mode_out, std::string& host_port,
                     std::string& userinfo, std::string& error);

// Fail-closed peer classification: every family other than IPv4/IPv6 is denied
// (FIX-002). Non-static so the SSRF suite can assert the AF_UNSPEC verdict.
bool sockaddr_is_denied(const SOCKADDR_STORAGE& storage) {
    if (storage.ss_family == AF_INET) {
        const auto* sa = reinterpret_cast<const sockaddr_in*>(&storage);
        std::uint8_t ip[4] = {};
        std::memcpy(ip, &sa->sin_addr, 4);
        return is_ipv4_denied(ip);
    }
    if (storage.ss_family == AF_INET6) {
        const auto* sa = reinterpret_cast<const sockaddr_in6*>(&storage);
        std::uint8_t ip[16] = {};
        std::memcpy(ip, &sa->sin6_addr, 16);
        return is_ipv6_denied(ip);
    }
    return true;
}

namespace {

struct InternetHandle {
    HINTERNET handle = nullptr;

    InternetHandle() = default;
    explicit InternetHandle(HINTERNET h) : handle(h) {}
    ~InternetHandle() {
        if (handle != nullptr) ::WinHttpCloseHandle(handle);
    }
    InternetHandle(const InternetHandle&) = delete;
    InternetHandle& operator=(const InternetHandle&) = delete;
    bool valid() const { return handle != nullptr; }
};

bool query_status_code(HINTERNET request, DWORD& status) {
    DWORD length = sizeof(status);
    return ::WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &length,
                                 WINHTTP_NO_HEADER_INDEX) != 0;
}

std::string query_header(HINTERNET request, DWORD info_level) {
    DWORD length = 0;
    ::WinHttpQueryHeaders(request, info_level, WINHTTP_HEADER_NAME_BY_INDEX,
                          WINHTTP_NO_OUTPUT_BUFFER, &length, WINHTTP_NO_HEADER_INDEX);
    if (::GetLastError() != ERROR_INSUFFICIENT_BUFFER || length == 0) return {};
    std::wstring buffer(length / sizeof(wchar_t), L'\0');
    if (::WinHttpQueryHeaders(request, info_level, WINHTTP_HEADER_NAME_BY_INDEX, buffer.data(),
                              &length, WINHTTP_NO_HEADER_INDEX) == 0) {
        return {};
    }
    buffer.resize(length / sizeof(wchar_t));
    while (!buffer.empty() && buffer.back() == L'\0') buffer.pop_back();
    return platform::utf16_to_utf8(buffer);
}

std::string win_error(const char* what, DWORD code) {
    return std::string(what) + " failed (WinHTTP error " + std::to_string(static_cast<unsigned long>(code)) + ")";
}

std::string lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string trim_ascii(std::string_view s) {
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

// WinHTTP only auto-decodes gzip and deflate; a custom "br" token would leave
// Brotli-encoded bytes undecoded, so it is dropped from Accept-Encoding.
std::string strip_brotli_tokens(std::string_view value) {
    std::string out;
    std::size_t i = 0;
    while (i <= value.size()) {
        const std::size_t comma = value.find(',', i);
        const std::string_view part =
            comma == std::string_view::npos ? value.substr(i) : value.substr(i, comma - i);
        const std::string token = lower_ascii(trim_ascii(part));
        if (!token.empty() && token != "br" && token != "brotli") {
            if (!out.empty()) out += ", ";
            out += trim_ascii(part);
        }
        if (comma == std::string_view::npos) break;
        i = comma + 1;
    }
    return out;
}

// ---------------------------------------------------------------------------
// VIBEZOO_WEB_PROXY parsing (FIX-051)
// ---------------------------------------------------------------------------
enum class ProxyMode { Disabled, Automatic, Named };

struct WebProxyConfig {
    ProxyMode mode = ProxyMode::Disabled;
    std::string host_port;
    std::string username;
    std::string password;
    std::string error;
};

bool validate_proxy_host_port(std::string_view host_port, std::string& error) {
    std::string_view host;
    std::string_view port;
    if (!host_port.empty() && host_port.front() == '[') {
        const std::size_t close = host_port.find(']');
        if (close == std::string_view::npos || close + 1 >= host_port.size() ||
            host_port[close + 1] != ':') {
            error = "VIBEZOO_WEB_PROXY has a malformed bracketed IPv6 proxy address";
            return false;
        }
        host = host_port.substr(1, close - 1);
        port = host_port.substr(close + 2);
    } else {
        const std::size_t colon = host_port.rfind(':');
        if (colon == std::string_view::npos) {
            error = "VIBEZOO_WEB_PROXY must be host:port";
            return false;
        }
        host = host_port.substr(0, colon);
        port = host_port.substr(colon + 1);
        if (host.find(':') != std::string_view::npos) {
            error = "VIBEZOO_WEB_PROXY IPv6 addresses must be bracketed ([::1]:8080)";
            return false;
        }
    }
    if (host.empty()) {
        error = "VIBEZOO_WEB_PROXY has an empty proxy host";
        return false;
    }
    for (const char c : host) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u <= 0x20 || u == 0x7F || c == '/' || c == '\\' || c == '@' || c == '?' || c == '#') {
            error = "VIBEZOO_WEB_PROXY host contains an invalid character";
            return false;
        }
    }
    if (port.empty() || port.size() > 5) {
        error = "VIBEZOO_WEB_PROXY has an invalid port";
        return false;
    }
    int value = 0;
    for (const char c : port) {
        if (c < '0' || c > '9') {
            error = "VIBEZOO_WEB_PROXY has an invalid port";
            return false;
        }
        value = value * 10 + (c - '0');
    }
    if (value < 1 || value > 65535) {
        error = "VIBEZOO_WEB_PROXY port is out of range";
        return false;
    }
    return true;
}

WebProxyConfig web_proxy_config(bool api_opt_in) {
    WebProxyConfig config;
    const auto raw = platform::getenv_utf8("VIBEZOO_WEB_PROXY");
    const std::string value = raw ? *raw : std::string();
    if (value.empty()) {
        config.mode = api_opt_in ? ProxyMode::Automatic : ProxyMode::Disabled;
        return config;
    }
    int mode = 0;
    std::string host_port;
    std::string userinfo;
    std::string error;
    if (!parse_web_proxy(value, mode, host_port, userinfo, error)) {
        config.mode = ProxyMode::Disabled;
        config.error = error;
        return config;
    }
    if (mode == 1) {
        config.mode = ProxyMode::Automatic;
    } else if (mode == 2) {
        config.mode = ProxyMode::Named;
        config.host_port = host_port;
        if (!userinfo.empty()) {
            const std::size_t colon = userinfo.find(':');
            config.username = userinfo.substr(0, colon);
            config.password = userinfo.substr(colon + 1);
        }
    }
    return config;
}

// ---------------------------------------------------------------------------
// Automatic proxy resolution (FUP-026)
// ---------------------------------------------------------------------------
bool host_matches_bypass_pattern(std::string_view host, std::string_view pattern) {
    std::size_t hi = 0;
    std::size_t pi = 0;
    std::size_t star = std::string_view::npos;
    std::size_t match = 0;
    while (hi < host.size()) {
        if (pi < pattern.size() &&
            std::tolower(static_cast<unsigned char>(pattern[pi])) ==
                std::tolower(static_cast<unsigned char>(host[hi]))) {
            ++hi;
            ++pi;
        } else if (pi < pattern.size() && pattern[pi] == '*') {
            star = pi++;
            match = hi;
        } else if (star != std::string_view::npos) {
            pi = star + 1;
            hi = ++match;
        } else {
            return false;
        }
    }
    while (pi < pattern.size() && pattern[pi] == '*') ++pi;
    return pi == pattern.size();
}

bool url_matches_proxy_bypass(std::string_view host, std::string_view bypass) {
    std::size_t i = 0;
    while (i < bypass.size()) {
        while (i < bypass.size() &&
               (bypass[i] == ';' || bypass[i] == ' ' || bypass[i] == '\t')) {
            ++i;
        }
        const std::size_t start = i;
        while (i < bypass.size() && bypass[i] != ';' && bypass[i] != ' ' &&
               bypass[i] != '\t') {
            ++i;
        }
        const std::string_view entry = bypass.substr(start, i - start);
        if (entry.empty()) continue;
        if (lower_ascii(entry) == "<local>") {
            if (host.find('.') == std::string_view::npos) return true;
            continue;
        }
        if (host_matches_bypass_pattern(host, entry)) return true;
    }
    return false;
}

bool static_proxy_covers_scheme(std::string_view proxy_list, std::string_view scheme) {
    if (proxy_list.empty()) return false;
    if (proxy_list.find('=') == std::string_view::npos) return true;
    const std::string want = lower_ascii(scheme);
    std::size_t i = 0;
    while (i < proxy_list.size()) {
        while (i < proxy_list.size() &&
               (proxy_list[i] == ';' || proxy_list[i] == ' ' || proxy_list[i] == '\t')) {
            ++i;
        }
        const std::size_t start = i;
        while (i < proxy_list.size() && proxy_list[i] != ';' && proxy_list[i] != ' ' &&
               proxy_list[i] != '\t') {
            ++i;
        }
        const std::string_view entry = proxy_list.substr(start, i - start);
        const std::size_t eq = entry.find('=');
        if (eq == std::string_view::npos) continue;
        if (lower_ascii(entry.substr(0, eq)) == want && eq + 1 < entry.size()) return true;
    }
    return false;
}

std::string build_canonical_url(const ParsedUrl& parsed) {
    std::string url = parsed.scheme + "://";
    if (parsed.is_ipv6_literal) {
        url += "[" + parsed.host + "]";
    } else {
        url += parsed.host;
    }
    url += ":" + std::to_string(parsed.port);
    url += parsed.path_query;
    return url;
}

struct AutoProxyResolution {
    bool uses_proxy = false;
    std::wstring proxy_list;
    std::wstring proxy_bypass;
};

AutoProxyResolution resolve_auto_proxy_for_url(const ParsedUrl& parsed, int timeout_ms) {
    AutoProxyResolution out;
    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG ie{};
    if (!::WinHttpGetIEProxyConfigForCurrentUser(&ie)) {
        return out;  // Fall back to DIRECT so SSRF peer checks stay enabled.
    }
    struct IeConfigGuard {
        WINHTTP_CURRENT_USER_IE_PROXY_CONFIG& c;
        ~IeConfigGuard() {
            if (c.lpszAutoConfigUrl != nullptr) ::GlobalFree(c.lpszAutoConfigUrl);
            if (c.lpszProxy != nullptr) ::GlobalFree(c.lpszProxy);
            if (c.lpszProxyBypass != nullptr) ::GlobalFree(c.lpszProxyBypass);
        }
    } ie_guard{ie};

    const bool has_auto =
        ie.fAutoDetect || (ie.lpszAutoConfigUrl != nullptr && *ie.lpszAutoConfigUrl != L'\0');
    if (has_auto) {
        const std::wstring ua = platform::utf8_to_utf16(kHttpClientUserAgent);
        InternetHandle probe_session(::WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_NO_PROXY,
                                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS,
                                                   0));
        if (probe_session.valid()) {
            const int probe_timeout = std::clamp(timeout_ms, 500, 10000);
            ::WinHttpSetTimeouts(probe_session.handle, probe_timeout, probe_timeout, probe_timeout,
                                 probe_timeout);
            WINHTTP_AUTOPROXY_OPTIONS auto_opts{};
            auto_opts.fAutoLogonIfChallenged = FALSE;
            if (ie.lpszAutoConfigUrl != nullptr && *ie.lpszAutoConfigUrl != L'\0') {
                auto_opts.dwFlags = WINHTTP_AUTOPROXY_CONFIG_URL;
                auto_opts.lpszAutoConfigUrl = ie.lpszAutoConfigUrl;
            } else {
                auto_opts.dwFlags = WINHTTP_AUTOPROXY_AUTO_DETECT;
                auto_opts.dwAutoDetectFlags =
                    WINHTTP_AUTO_DETECT_TYPE_DHCP | WINHTTP_AUTO_DETECT_TYPE_DNS_A;
            }
            const std::wstring wide_url = platform::utf8_to_utf16(build_canonical_url(parsed));
            WINHTTP_PROXY_INFO info{};
            if (::WinHttpGetProxyForUrl(probe_session.handle, wide_url.c_str(), &auto_opts,
                                        &info) != 0) {
                struct ProxyInfoGuard {
                    WINHTTP_PROXY_INFO& p;
                    ~ProxyInfoGuard() {
                        if (p.lpszProxy != nullptr) ::GlobalFree(p.lpszProxy);
                        if (p.lpszProxyBypass != nullptr) ::GlobalFree(p.lpszProxyBypass);
                    }
                } info_guard{info};
                if (info.dwAccessType == WINHTTP_ACCESS_TYPE_NAMED_PROXY &&
                    info.lpszProxy != nullptr && *info.lpszProxy != L'\0') {
                    const std::string proxy_utf8 = platform::utf16_to_utf8(info.lpszProxy);
                    const std::string bypass_utf8 =
                        info.lpszProxyBypass != nullptr
                            ? platform::utf16_to_utf8(info.lpszProxyBypass)
                            : std::string();
                    if (static_proxy_covers_scheme(proxy_utf8, parsed.scheme) &&
                        !url_matches_proxy_bypass(parsed.host, bypass_utf8)) {
                        out.uses_proxy = true;
                        out.proxy_list = info.lpszProxy;
                        if (info.lpszProxyBypass != nullptr) {
                            out.proxy_bypass = info.lpszProxyBypass;
                        }
                        return out;
                    }
                }
                return out;  // PAC/WPAD resolved to DIRECT.
            }
        }
    }

    if (ie.lpszProxy != nullptr && *ie.lpszProxy != L'\0') {
        const std::string proxy_utf8 = platform::utf16_to_utf8(ie.lpszProxy);
        const std::string bypass_utf8 =
            ie.lpszProxyBypass != nullptr ? platform::utf16_to_utf8(ie.lpszProxyBypass)
                                          : std::string();
        if (static_proxy_covers_scheme(proxy_utf8, parsed.scheme) &&
            !url_matches_proxy_bypass(parsed.host, bypass_utf8)) {
            out.uses_proxy = true;
            out.proxy_list = ie.lpszProxy;
            if (ie.lpszProxyBypass != nullptr) {
                out.proxy_bypass = ie.lpszProxyBypass;
            }
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Pre-connect peer guard (FIX-002, FUP-025)
// ---------------------------------------------------------------------------
struct PreConnectGuard {
    std::atomic<bool> blocked{false};
    std::atomic<bool> handle_closed{false};
    HINTERNET request = nullptr;

    ~PreConnectGuard() {
        if (!handle_closed.load() && request != nullptr) {
            ::WinHttpSetStatusCallback(request, nullptr, WINHTTP_CALLBACK_FLAG_ALL_NOTIFICATIONS,
                                       0);
        }
    }
};

// Parses the wide IP literal that NAME_RESOLVED / CONNECTING_TO_SERVER deliver
// and returns true when the peer must be refused (unparseable -> fail closed).
bool callback_ip_is_denied(const wchar_t* text) {
    if (text == nullptr) return true;
    std::wstring literal;
    for (std::size_t i = 0; i < 64 && text[i] != L'\0'; ++i) literal.push_back(text[i]);
    if (literal.empty()) return true;
    if (literal.front() == L'[') {
        const std::size_t close = literal.find(L']');
        if (close != std::wstring::npos) literal = literal.substr(1, close - 1);
    }
    const std::size_t zone = literal.find(L'%');
    if (zone != std::wstring::npos) literal.resize(zone);
    if (literal.empty()) return true;
    IN_ADDR v4{};
    if (::InetPtonW(AF_INET, literal.c_str(), &v4) == 1) {
        std::uint8_t ip[4] = {};
        std::memcpy(ip, &v4, 4);
        return is_ipv4_denied(ip);
    }
    IN6_ADDR v6{};
    if (::InetPtonW(AF_INET6, literal.c_str(), &v6) == 1) {
        std::uint8_t ip[16] = {};
        std::memcpy(ip, &v6, 16);
        return is_ipv6_denied(ip);
    }
    return true;
}

void CALLBACK preconnect_status_callback(HINTERNET /*handle*/, DWORD_PTR context, DWORD status,
                                         LPVOID info, DWORD /*info_len*/) {
    auto* guard = reinterpret_cast<PreConnectGuard*>(context);
    if (guard == nullptr) return;
    if (status != WINHTTP_CALLBACK_STATUS_NAME_RESOLVED &&
        status != WINHTTP_CALLBACK_STATUS_CONNECTING_TO_SERVER) {
        return;
    }
    if (!callback_ip_is_denied(static_cast<const wchar_t*>(info))) return;
    guard->blocked.store(true);
    // Abort before any request byte is sent. In synchronous mode this callback
    // runs on the WinHTTP caller thread inside WinHttpSendRequest, and closing
    // the request handle cancels the pending connect/send (measured:
    // WinHttpSendRequest then fails with ERROR_WINHTTP_OPERATION_CANCELLED and
    // the peer never receives the request). Closing the connection or session
    // handle here does NOT stop the payload, so the request handle is closed.
    if (!guard->handle_closed.exchange(true) && guard->request != nullptr) {
        ::WinHttpSetStatusCallback(guard->request, nullptr, WINHTTP_CALLBACK_FLAG_ALL_NOTIFICATIONS,
                                   0);
        ::WinHttpCloseHandle(guard->request);
    }
}

}  // namespace

// Grammar-level parser for VIBEZOO_WEB_PROXY, exposed so unit tests can cover
// the keyword and host:port forms without a live proxy.
//   mode_out: 0 = disabled, 1 = automatic (system proxy), 2 = named proxy
//   userinfo: "user:pass" when the URL carried credentials, else empty
bool parse_web_proxy(std::string_view raw, int& mode_out, std::string& host_port,
                     std::string& userinfo, std::string& error) {
    mode_out = 0;
    host_port.clear();
    userinfo.clear();
    error.clear();
    const std::string value = trim_ascii(raw);
    const std::string lower = lower_ascii(value);
    if (value.empty() || lower == "0" || lower == "false" || lower == "off" || lower == "no" ||
        lower == "none" || lower == "direct") {
        mode_out = 0;
        return true;
    }
    if (lower == "1" || lower == "true" || lower == "on" || lower == "auto" ||
        lower == "system") {
        mode_out = 1;
        return true;
    }
    std::string_view rest(value);
    const std::size_t scheme_sep = rest.find("://");
    if (scheme_sep != std::string_view::npos) {
        const std::string scheme = lower_ascii(rest.substr(0, scheme_sep));
        if (scheme != "http") {
            error = "VIBEZOO_WEB_PROXY only supports http:// proxies (got '" + scheme + "://')";
            return false;
        }
        rest = rest.substr(scheme_sep + 3);
    }
    if (rest.empty()) {
        error = "VIBEZOO_WEB_PROXY is missing the proxy host";
        return false;
    }
    std::string_view host_port_view = rest;
    const std::size_t at = rest.rfind('@');
    if (at != std::string_view::npos) {
        const std::string_view creds = rest.substr(0, at);
        host_port_view = rest.substr(at + 1);
        const std::size_t colon = creds.find(':');
        if (colon == std::string_view::npos || colon == 0) {
            error = "VIBEZOO_WEB_PROXY credentials must be user:pass@host:port";
            return false;
        }
        for (const char c : creds) {
            const unsigned char u = static_cast<unsigned char>(c);
            if (u <= 0x20 || u == 0x7F) {
                error = "VIBEZOO_WEB_PROXY credentials contain a control character";
                return false;
            }
        }
        userinfo = std::string(creds);
    }
    if (host_port_view.find('/') != std::string_view::npos ||
        host_port_view.find('?') != std::string_view::npos ||
        host_port_view.find('#') != std::string_view::npos) {
        error = "VIBEZOO_WEB_PROXY must not include a path, query, or fragment";
        return false;
    }
    std::string host_error;
    if (!validate_proxy_host_port(host_port_view, host_error)) {
        error = host_error;
        return false;
    }
    host_port = std::string(host_port_view);
    mode_out = 2;
    return true;
}

bool proxy_transport_active(const HttpClientOptions& options) {
    return web_proxy_config(options.use_proxy).mode != ProxyMode::Disabled;
}

bool proxy_applies_to_url(std::string_view url, const HttpClientOptions& options) {
    const WebProxyConfig proxy = web_proxy_config(options.use_proxy);
    if (!proxy.error.empty() || proxy.mode == ProxyMode::Disabled) return false;
    if (proxy.mode == ProxyMode::Named) return true;
    const ParsedUrl parsed = parse_url(url);
    if (!parsed.valid) return false;
    const int timeout = options.timeout_ms > 0 ? options.timeout_ms : 15000;
    return resolve_auto_proxy_for_url(parsed, timeout).uses_proxy;
}

HttpResponse perform_http_once(const HttpRequest& request, const HttpClientOptions& options,
                               const ParsedUrl& parsed) {
    HttpResponse response;
    {
        std::string header_error;
        if (!validate_http_headers(request.headers, header_error)) {
            response.error = header_error;
            response.error_code = "bad_header";
            return response;
        }
    }
    if (request.body.size() > static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())) {
        response.error = "request body exceeds the WinHTTP 32-bit length limit";
        response.error_code = "send";
        return response;
    }
    const WebProxyConfig proxy = web_proxy_config(options.use_proxy);
    if (!proxy.error.empty()) {
        response.error = proxy.error;
        response.error_code = "bad_proxy";
        return response;
    }
    const int timeout = options.timeout_ms > 0 ? options.timeout_ms : 15000;
    bool proxy_active = false;
    DWORD access_type = WINHTTP_ACCESS_TYPE_NO_PROXY;
    std::wstring proxy_list;
    if (proxy.mode == ProxyMode::Named) {
        proxy_active = true;
        access_type = WINHTTP_ACCESS_TYPE_NAMED_PROXY;
        proxy_list = platform::utf8_to_utf16(proxy.host_port);
    } else if (proxy.mode == ProxyMode::Automatic) {
        // Resolve system proxy / PAC for this URL so DIRECT fallback retains
        // full pre-connect and post-connect SSRF peer checks (FUP-026).
        AutoProxyResolution resolved = resolve_auto_proxy_for_url(parsed, timeout);
        if (resolved.uses_proxy && !resolved.proxy_list.empty()) {
            proxy_active = true;
            access_type = WINHTTP_ACCESS_TYPE_NAMED_PROXY;
            proxy_list = std::move(resolved.proxy_list);
        }
    }
    const std::wstring user_agent = platform::utf8_to_utf16(kHttpClientUserAgent);
    // SSRF defense: without a proxy (or when automatic proxy resolves to
    // DIRECT) the TCP peer must remain the direct target for rebinding checks,
    // so the access type is NO_PROXY. Opting into a proxy that actually routes
    // this URL delegates resolution to the proxy (literal IPs and local host
    // names remain rejected by URL validation before the transport is reached).
    // Routing is pre-decided per URL above, so never forward a bypass list to
    // WinHTTP: its own bypass semantics could re-route DIRECT while the SSRF
    // peer checks are disabled for the proxy path (FUP-026 adjudication).
    InternetHandle session(
        ::WinHttpOpen(user_agent.c_str(), access_type,
                      proxy_active ? proxy_list.c_str() : WINHTTP_NO_PROXY_NAME,
                      WINHTTP_NO_PROXY_BYPASS,
                      0));
    if (!session.valid()) {
        response.error = win_error("WinHttpOpen", ::GetLastError());
        response.error_code = "connect";
        return response;
    }
    {
        // TLS floor: TLS 1.2 (+ TLS 1.3 where the OS knows the flag); fall back
        // to TLS 1.2 only on down-level Windows that rejects the TLS 1.3 bit.
        DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
        if (::WinHttpSetOption(session.handle, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols,
                               sizeof(protocols)) == 0) {
            protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
            ::WinHttpSetOption(session.handle, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols,
                               sizeof(protocols));
        }
    }
    {
        DWORD decompression = WINHTTP_DECOMPRESSION_FLAG_ALL;
        ::WinHttpSetOption(session.handle, WINHTTP_OPTION_DECOMPRESSION, &decompression,
                           sizeof(decompression));
    }
    ::WinHttpSetTimeouts(session.handle, timeout, timeout, timeout, timeout);
    // One wall-clock deadline for the whole hop (connect, send, headers, body
    // stream) honoring caller timeout_ms without a 30s floor (FIX-081, FUP-025).
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout);

    const std::wstring host = platform::utf8_to_utf16(parsed.host);
    InternetHandle connection(::WinHttpConnect(session.handle, host.c_str(),
                                               static_cast<INTERNET_PORT>(parsed.port), 0));
    if (!connection.valid()) {
        response.error = win_error("WinHttpConnect", ::GetLastError());
        response.error_code = "connect";
        return response;
    }
    const std::wstring method = platform::utf8_to_utf16(request.method.empty() ? "GET" : request.method);
    const std::wstring target = platform::utf8_to_utf16(parsed.path_query);
    const DWORD flags = parsed.scheme == "https" ? WINHTTP_FLAG_SECURE : 0;
    // Declare PreConnectGuard BEFORE InternetHandle handle so `guard` outlives
    // `handle` across all return paths (FUP-025).
    PreConnectGuard guard;
    InternetHandle handle(::WinHttpOpenRequest(connection.handle, method.c_str(), target.c_str(),
                                               nullptr, WINHTTP_NO_REFERER,
                                               WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!handle.valid()) {
        response.error = win_error("WinHttpOpenRequest", ::GetLastError());
        response.error_code = "connect";
        return response;
    }
    // Unregisters the status callback BEFORE `handle` closes on any return path
    // while keeping `guard` alive until after `~InternetHandle()`.
    struct CallbackUnregisterGuard {
        PreConnectGuard& g;
        bool active = false;
        CallbackUnregisterGuard(PreConnectGuard& guard_ref) : g(guard_ref) {}
        CallbackUnregisterGuard(const CallbackUnregisterGuard&) = delete;
        CallbackUnregisterGuard& operator=(const CallbackUnregisterGuard&) = delete;
        ~CallbackUnregisterGuard() {
            if (active && !g.handle_closed.load() && g.request != nullptr) {
                ::WinHttpSetStatusCallback(g.request, nullptr,
                                           WINHTTP_CALLBACK_FLAG_ALL_NOTIFICATIONS, 0);
                g.request = nullptr;
            }
        }
    } unregister_guard(guard);
    {
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        ::WinHttpSetOption(handle.handle, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
        DWORD revocation = WINHTTP_ENABLE_SSL_REVOCATION;
        ::WinHttpSetOption(handle.handle, WINHTTP_OPTION_ENABLE_FEATURE, &revocation,
                           sizeof(revocation));
    }
    if (proxy.mode == ProxyMode::Named && !proxy.username.empty()) {
        const std::wstring user = platform::utf8_to_utf16(proxy.username);
        const std::wstring pass = platform::utf8_to_utf16(proxy.password);
        if (::WinHttpSetCredentials(handle.handle, WINHTTP_AUTH_TARGET_PROXY,
                                    WINHTTP_AUTH_SCHEME_BASIC, user.c_str(), pass.c_str(),
                                    nullptr) == 0) {
            response.error = win_error("WinHttpSetCredentials", ::GetLastError());
            response.error_code = "connect";
            return response;
        }
    }
    std::wstring header_block;
    for (const auto& kv : request.headers) {
        std::string value = kv.second;
        if (lower_ascii(kv.first) == "accept-encoding") {
            value = strip_brotli_tokens(value);
            if (value.empty()) continue;
        }
        header_block += platform::utf8_to_utf16(kv.first);
        header_block += L": ";
        header_block += platform::utf8_to_utf16(value);
        header_block += L"\r\n";
    }
    if (!header_block.empty()) {
        ::WinHttpAddRequestHeaders(handle.handle, header_block.c_str(), static_cast<DWORD>(-1),
                                   WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    const bool check_peer = !options.allow_local_network && !proxy_active;
    if (check_peer) {
        guard.request = handle.handle;
        const WINHTTP_STATUS_CALLBACK previous = ::WinHttpSetStatusCallback(
            handle.handle, preconnect_status_callback,
            WINHTTP_CALLBACK_FLAG_RESOLVE_NAME | WINHTTP_CALLBACK_FLAG_CONNECT_TO_SERVER, 0);
        if (previous == WINHTTP_INVALID_STATUS_CALLBACK) {
            guard.request = nullptr;
            response.error = win_error("WinHttpSetStatusCallback", ::GetLastError());
            response.error_code = "connect";
            return response;
        }
        unregister_guard.active = true;
    }

    const DWORD body_len = static_cast<DWORD>(request.body.size());
    LPVOID optional = request.body.empty() ? WINHTTP_NO_REQUEST_DATA
                                            : const_cast<char*>(request.body.data());
    // WinHttpSendRequest's dwContext is what the request's status callback
    // receives (measured: NAME_RESOLVED / CONNECTING_TO_SERVER deliver it).
    const BOOL sent = ::WinHttpSendRequest(
        handle.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0, optional, body_len, body_len,
        check_peer ? reinterpret_cast<DWORD_PTR>(&guard) : 0);
    const DWORD send_error = sent ? 0 : ::GetLastError();
    BOOL received = 0;
    DWORD receive_error = 0;
    if (sent != 0 && !guard.handle_closed.load() && !guard.blocked.load()) {
        received = ::WinHttpReceiveResponse(handle.handle, nullptr);
        if (received == 0) receive_error = ::GetLastError();
    }
    if (unregister_guard.active && !guard.handle_closed.load() && guard.request != nullptr) {
        // Unregister before any WinHttpCloseHandle so no callback can fire
        // against a closed handle (use-after-free guard).
        ::WinHttpSetStatusCallback(guard.request, nullptr, WINHTTP_CALLBACK_FLAG_ALL_NOTIFICATIONS,
                                   0);
        guard.request = nullptr;
        unregister_guard.active = false;
    }
    if (guard.handle_closed.load() || guard.blocked.load()) {
        if (guard.handle_closed.load()) handle.handle = nullptr;  // closed inside the callback
        response.error_code = "dns_rebinding";
        response.blocked_by_ssrf = true;
        response.error = "target resolved or connected to a denied private/loopback network "
                         "(SSRF blocked before request send)";
        return response;
    }
    if (sent == 0) {
        if (send_error == ERROR_WINHTTP_TIMEOUT) response.error_code = "timeout";
        else if (send_error == ERROR_WINHTTP_CANNOT_CONNECT) response.error_code = "connect";
        else if (send_error == ERROR_WINHTTP_NAME_NOT_RESOLVED) response.error_code = "dns";
        else response.error_code = "send";
        response.error = win_error("WinHttpSendRequest", send_error);
        return response;
    }
    if (received == 0) {
        if (receive_error == ERROR_WINHTTP_TIMEOUT) response.error_code = "timeout";
        else if (receive_error == ERROR_WINHTTP_CANNOT_CONNECT) response.error_code = "connect";
        else response.error_code = "receive";
        response.error = win_error("WinHttpReceiveResponse", receive_error);
        return response;
    }

    if (check_peer) {
        // Second line of defense behind the pre-connect callback: verify the
        // peer that actually completed the TCP handshake.
        WINHTTP_CONNECTION_INFO info{};
        info.cbSize = sizeof(info);
        DWORD info_len = sizeof(info);
        if (::WinHttpQueryOption(handle.handle, WINHTTP_OPTION_CONNECTION_INFO, &info, &info_len) == 0) {
            // Fail closed: without the connected peer address the
            // DNS-rebinding check cannot be performed.
            response.error_code = "dns_rebinding";
            response.blocked_by_ssrf = true;
            response.error =
                "cannot verify the connected peer address (DNS rebinding defense)";
            return response;
        }
        if (sockaddr_is_denied(info.RemoteAddress)) {
            response.error_code = "dns_rebinding";
            response.blocked_by_ssrf = true;
            response.error =
                "connected peer is inside a denied private/loopback network (DNS rebinding "
                "defense)";
            return response;
        }
    }

    DWORD status = 0;
    if (query_status_code(handle.handle, status)) response.status = static_cast<int>(status);
    response.content_type = query_header(handle.handle, WINHTTP_QUERY_CONTENT_TYPE);
    if (response.status >= 300 && response.status < 400) {
        const std::string location = query_header(handle.handle, WINHTTP_QUERY_LOCATION);
        const bool followable = response.status == 301 || response.status == 302 ||
                                response.status == 303 || response.status == 307 ||
                                response.status == 308;
        if (followable && !location.empty()) {
            response.location = location;
            response.ok = true;
            return response;
        }
        // 300/304/bare 302 (no Location) or any other 3xx is not a redirect
        // we follow: fall through and read its body like a normal response.
    }

    std::string body;
    body.reserve(65536);
    std::vector<char> buffer(65536);
    while (true) {
        const long long remaining_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                           deadline - std::chrono::steady_clock::now())
                                           .count();
        if (remaining_ms <= 0) {
            response.error_code = "timeout";
            response.error = "response body exceeded the total request deadline";
            return response;
        }
        // Clamp the per-receive timeout to the remaining budget so a stalled
        // or slow-drip peer cannot hold the stream past the deadline (FUP-025).
        const int recv_timeout = static_cast<int>(std::min<long long>(timeout, remaining_ms));
        ::WinHttpSetTimeouts(handle.handle, timeout, timeout, timeout, recv_timeout);
        DWORD available = 0;
        if (::WinHttpQueryDataAvailable(handle.handle, &available) == 0) {
            const DWORD err = ::GetLastError();
            response.error_code = err == ERROR_WINHTTP_TIMEOUT ? "timeout" : "receive";
            response.error = win_error("WinHttpQueryDataAvailable", err);
            return response;
        }
        if (available == 0) break;  // clean end of stream
        const DWORD to_read = static_cast<std::size_t>(available) < buffer.size()
                                  ? available
                                  : static_cast<DWORD>(buffer.size());
        DWORD got = 0;
        if (::WinHttpReadData(handle.handle, buffer.data(), to_read, &got) == 0) {
            const DWORD err = ::GetLastError();
            response.error_code = err == ERROR_WINHTTP_TIMEOUT ? "timeout" : "receive";
            response.error = win_error("WinHttpReadData", err);
            return response;
        }
        if (got == 0) break;  // TRUE return with zero bytes is the clean EOF
        if (body.size() + static_cast<std::size_t>(got) > options.max_bytes) {
            response.error_code = "too_large";
            response.error = "response body exceeds the " + std::to_string(options.max_bytes) +
                             " byte download cap";
            return response;
        }
        body.append(buffer.data(), got);
    }
    std::string content_type = response.content_type;
    bool textual = is_textual_content_type(content_type);
    if (!textual && content_type.empty()) {
        // Servers occasionally omit Content-Type; sniff markup so a legacy
        // <meta charset> page is still normalized to UTF-8.
        std::size_t i = 0;
        while (i < body.size() && i < 64 &&
               (body[i] == ' ' || body[i] == '\t' || body[i] == '\r' || body[i] == '\n')) {
            ++i;
        }
        textual = i < body.size() && body[i] == '<';
    }
    if (textual) {
        response.body = normalize_body_to_utf8(content_type, body);
    } else {
        response.body = std::move(body);
    }
    response.ok = true;
    return response;
}

}  // namespace vibezoo::web

#endif  // _WIN32
