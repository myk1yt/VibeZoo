// VibeZoo native -- libcurl transport for the SSRF-hardened HTTP client
// (blueprint §5.5). The Windows build compiles this file as an empty TU; the
// POSIX build pairs it with the shared validation layer in http_client.cpp.
#include "web/http_client.hpp"

#if !defined(_WIN32)

#include <cctype>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <arpa/inet.h>
#include <curl/curl.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include "platform/platform.hpp"
#include "web/charset.hpp"

namespace vibezoo::web {

// Defined in http_client.cpp.
bool validate_http_headers(const std::vector<std::pair<std::string, std::string>>& headers,
                           std::string& error);

// Grammar-level parser for VIBEZOO_WEB_PROXY (defined below, exposed for tests).
bool parse_web_proxy(std::string_view raw, int& mode_out, std::string& host_port,
                     std::string& userinfo, std::string& error);

// Fail-closed peer classification: every family other than IPv4/IPv6 is denied
// (FIX-002). Mirrors http_client_win32.cpp so the SSRF suite asserts the same
// matrix on POSIX.
bool sockaddr_is_denied(const sockaddr_storage& storage) {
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

// libcurl only auto-decodes the encodings its build was compiled with; a custom
// "br" token would leave Brotli-encoded bytes undecoded when brotli is absent,
// so it is dropped from Accept-Encoding (mirrors http_client_win32.cpp).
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
std::string read_env(const char* name) {
    const auto value = platform::getenv_utf8(name);
    return value ? *value : std::string();
}

int parse_port_digits(std::string_view text) {
    if (text.empty() || text.size() > 5) return 0;
    int value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return 0;
        value = value * 10 + (c - '0');
    }
    return value >= 1 && value <= 65535 ? value : 0;
}

// Minimal NO_PROXY matcher: comma/space separated entries with an optional
// ":port" suffix, an optional leading dot and suffix matching on a domain
// boundary. Limitations (documented, judged safe): CIDR entries and "*."
// wildcards are not interpreted, and a malformed entry never matches. A false
// negative routes the request through the proxy; a false positive keeps the
// request direct, where the SSRF peer pin is in force.
bool host_matches_no_proxy(std::string_view host, std::string_view no_proxy, int port) {
    const std::string host_lower = lower_ascii(host);
    std::size_t i = 0;
    while (i < no_proxy.size()) {
        while (i < no_proxy.size() && (no_proxy[i] == ',' || no_proxy[i] == ';' ||
                                       no_proxy[i] == ' ' || no_proxy[i] == '\t')) {
            ++i;
        }
        const std::size_t start = i;
        while (i < no_proxy.size() && no_proxy[i] != ',' && no_proxy[i] != ';' &&
               no_proxy[i] != ' ' && no_proxy[i] != '\t') {
            ++i;
        }
        std::string_view entry = no_proxy.substr(start, i - start);
        if (entry.empty()) continue;
        if (entry == "*") return true;
        int entry_port = 0;
        std::string_view entry_host = entry;
        if (entry_host.front() == '[') {
            const std::size_t close = entry_host.find(']');
            if (close != std::string_view::npos) {
                const std::string_view tail = entry_host.substr(close + 1);
                entry_host = entry_host.substr(1, close - 1);
                if (tail.size() > 1 && tail.front() == ':') {
                    entry_port = parse_port_digits(tail.substr(1));
                }
            }
        } else {
            const std::size_t colon = entry_host.find(':');
            if (colon != std::string_view::npos) {
                entry_port = parse_port_digits(entry_host.substr(colon + 1));
                entry_host = entry_host.substr(0, colon);
            }
        }
        if (entry_port > 0 && port > 0 && entry_port != port) continue;
        if (!entry_host.empty() && entry_host.front() == '.') entry_host.remove_prefix(1);
        if (entry_host.empty()) continue;
        const std::string pattern = lower_ascii(entry_host);
        if (host_lower == pattern) return true;
        if (host_lower.size() > pattern.size() &&
            host_lower.compare(host_lower.size() - pattern.size(), pattern.size(), pattern) == 0 &&
            host_lower[host_lower.size() - pattern.size() - 1] == '.') {
            return true;
        }
    }
    return false;
}

// The proxy that will actually carry a request for `parsed`. libcurl has no
// OS/PAC proxy discovery; its automatic mode is the proxy environment
// variables, so they are resolved here once and then handed to libcurl
// explicitly. Both proxy_applies_to_url() and perform_http_once() call this, so
// the shared layer's DNS verdict can never disagree with the transport.
struct EffectiveProxy {
    bool active = false;
    std::string url;       // CURLOPT_PROXY value
    std::string username;  // CURLOPT_PROXYUSERNAME (named proxy only)
    std::string password;  // CURLOPT_PROXYPASSWORD
};

EffectiveProxy resolve_effective_proxy(const ParsedUrl& parsed, const WebProxyConfig& config) {
    EffectiveProxy out;
    if (!config.error.empty() || config.mode == ProxyMode::Disabled) return out;
    if (config.mode == ProxyMode::Named) {
        // An http:// proxy tunnels https targets with CONNECT, exactly like the
        // WinHTTP backend, so a named proxy covers both http and https URLs.
        out.active = true;
        out.url = "http://" + config.host_port;
        out.username = config.username;
        out.password = config.password;
        return out;
    }
    std::string proxy_url;
    if (parsed.scheme == "https") {
        proxy_url = read_env("https_proxy");
        if (proxy_url.empty()) proxy_url = read_env("HTTPS_PROXY");
        if (proxy_url.empty()) proxy_url = read_env("all_proxy");
        if (proxy_url.empty()) proxy_url = read_env("ALL_PROXY");
    } else {
        // libcurl ignores uppercase HTTP_PROXY for http URLs (CGI safety).
        proxy_url = read_env("http_proxy");
        if (proxy_url.empty()) proxy_url = read_env("all_proxy");
        if (proxy_url.empty()) proxy_url = read_env("ALL_PROXY");
    }
    if (proxy_url.empty()) return out;
    std::string no_proxy = read_env("no_proxy");
    if (no_proxy.empty()) no_proxy = read_env("NO_PROXY");
    if (host_matches_no_proxy(parsed.host, no_proxy, parsed.port)) return out;
    out.active = true;
    out.url = proxy_url;
    return out;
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

bool is_ip_literal_host(const ParsedUrl& parsed) {
    if (parsed.is_ipv6_literal) return true;
    std::uint8_t v4[4] = {};
    return ::inet_pton(AF_INET, parsed.host.c_str(), v4) == 1;
}

bool is_followable_redirect(long status) {
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

// ---------------------------------------------------------------------------
// libcurl plumbing
// ---------------------------------------------------------------------------
bool curl_global_ready() {
    static const bool ready = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
    return ready;
}

struct CurlEasy {
    CURL* handle = nullptr;

    CurlEasy() : handle(curl_easy_init()) {}
    ~CurlEasy() {
        if (handle != nullptr) curl_easy_cleanup(handle);
    }
    CurlEasy(const CurlEasy&) = delete;
    CurlEasy& operator=(const CurlEasy&) = delete;
    bool valid() const { return handle != nullptr; }
};

struct CurlSlist {
    curl_slist* list = nullptr;

    CurlSlist() = default;
    ~CurlSlist() {
        if (list != nullptr) curl_slist_free_all(list);
    }
    CurlSlist(const CurlSlist&) = delete;
    CurlSlist& operator=(const CurlSlist&) = delete;
    bool append(const std::string& line) {
        curl_slist* next = curl_slist_append(list, line.c_str());
        if (next == nullptr) return false;
        list = next;
        return true;
    }
    bool empty() const { return list == nullptr; }
};

struct CurlOptions {
    CURL* handle = nullptr;
    bool ok = true;

    explicit CurlOptions(CURL* h) : handle(h) {}
    template <typename T>
    void set(CURLoption option, T value) {
        if (ok && curl_easy_setopt(handle, option, value) != CURLE_OK) ok = false;
    }
};

struct TransferContext {
    std::string body;
    std::string content_type;
    std::string location;
    long status = 0;
    std::size_t max_bytes = 0;
    bool too_large = false;
    bool discard_body = false;  // followable redirect with a Location: skip body
};

std::size_t write_callback(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    auto* ctx = static_cast<TransferContext*>(userdata);
    if (size != 0 && nmemb > (std::numeric_limits<std::size_t>::max() / size)) {
        ctx->too_large = true;
        return 0;
    }
    const std::size_t total = size * nmemb;
    if (ctx->discard_body) return total;
    if (total > ctx->max_bytes || ctx->body.size() > ctx->max_bytes - total) {
        ctx->too_large = true;
        return 0;  // abort the transfer; libcurl reports CURLE_WRITE_ERROR
    }
    ctx->body.append(ptr, total);
    return total;
}

// Captures the status line, Content-Type and Location of the final response.
// Proxy CONNECT replies and 1xx interim responses also arrive here; each new
// status line resets the captured state, so the last one wins.
std::size_t header_callback(char* buffer, std::size_t size, std::size_t nitems, void* userdata) {
    auto* ctx = static_cast<TransferContext*>(userdata);
    if (size != 0 && nitems > (std::numeric_limits<std::size_t>::max() / size)) return 0;
    const std::size_t total = size * nitems;
    std::string_view line(buffer, total);
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.remove_suffix(1);
    }
    if (line.empty()) return total;
    if (line.size() >= 5 && line.substr(0, 5) == "HTTP/") {
        ctx->status = 0;
        ctx->content_type.clear();
        ctx->location.clear();
        ctx->discard_body = false;
        const std::size_t space = line.find(' ');
        if (space != std::string_view::npos) {
            std::size_t i = space + 1;
            long code = 0;
            std::size_t digits = 0;
            while (i < line.size() && digits < 3 && line[i] >= '0' && line[i] <= '9') {
                code = code * 10 + static_cast<long>(line[i] - '0');
                ++i;
                ++digits;
            }
            if (digits == 3) ctx->status = code;
        }
        return total;
    }
    const std::size_t colon = line.find(':');
    if (colon == std::string_view::npos) return total;
    const std::string name = lower_ascii(line.substr(0, colon));
    if (name != "content-type" && name != "location") return total;
    const std::string value = trim_ascii(line.substr(colon + 1));
    if (name == "content-type") {
        ctx->content_type = value;
    } else {
        ctx->location = value;
        if (!value.empty() && is_followable_redirect(ctx->status)) ctx->discard_body = true;
    }
    return total;
}

std::string map_curl_error(CURLcode code) {
    switch (code) {
        case CURLE_OPERATION_TIMEDOUT:
            return "timeout";
        case CURLE_COULDNT_CONNECT:
        case CURLE_SSL_CONNECT_ERROR:
        case CURLE_PEER_FAILED_VERIFICATION:
        case CURLE_SSL_CERTPROBLEM:
        case CURLE_SSL_CIPHER:
        case CURLE_USE_SSL_FAILED:
            return "connect";
        case CURLE_COULDNT_RESOLVE_HOST:
        case CURLE_COULDNT_RESOLVE_PROXY:
            return "dns";
        case CURLE_SEND_ERROR:
        case CURLE_UPLOAD_FAILED:
            return "send";
        case CURLE_RECV_ERROR:
        case CURLE_PARTIAL_FILE:
        case CURLE_GOT_NOTHING:
        case CURLE_WRITE_ERROR:
            return "receive";
        default:
            return "receive";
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
    const ParsedUrl parsed = parse_url(url);
    if (!parsed.valid) return false;
    return resolve_effective_proxy(parsed, proxy).active;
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
    if (!parsed.valid) {
        response.error = "URL could not be parsed";
        response.error_code = "bad_url";
        return response;
    }
    const WebProxyConfig proxy = web_proxy_config(options.use_proxy);
    if (!proxy.error.empty()) {
        response.error = proxy.error;
        response.error_code = "bad_proxy";
        return response;
    }
    const EffectiveProxy effective = resolve_effective_proxy(parsed, proxy);
    if (!curl_global_ready()) {
        response.error = "libcurl global initialization failed";
        response.error_code = "connect";
        return response;
    }
    const int timeout = options.timeout_ms > 0 ? options.timeout_ms : 15000;
    const std::string url = build_canonical_url(parsed);

    CurlSlist resolve_list;
    if (!effective.active) {
        // SSRF peer pin: libcurl runs its own name lookup, so the shared
        // layer's validated addresses are made authoritative with
        // CURLOPT_RESOLVE. The shared validator is re-run here (it deny-checks
        // every address it returns) and exactly its addresses are pinned, so
        // the socket can only reach a deny-checked address and no DNS
        // rebinding window exists between validation and connect.
        const UrlValidation validation =
            validate_url_and_resolve_ip(url, options.allow_local_network);
        if (!validation.ok || validation.resolved_ips.empty()) {
            response.error_code = validation.ok ? "ssrf_blocked" : validation.error_code;
            response.error = validation.ok
                                 ? "no validated address is available to pin for host '" +
                                       parsed.host + "' (SSRF blocked)"
                                 : validation.error;
            response.blocked_by_ssrf = response.error_code == "ssrf_blocked";
            return response;
        }
        if (!is_ip_literal_host(parsed)) {
            // Literal IP targets never reach the resolver in libcurl, so only
            // host names need the pin.
            for (const std::string& ip : validation.resolved_ips) {
                std::string entry = parsed.host + ":" + std::to_string(parsed.port) + ":";
                if (ip.find(':') != std::string::npos) {
                    entry += "[" + ip + "]";
                } else {
                    entry += ip;
                }
                if (!resolve_list.append(entry)) {
                    response.error = "cannot allocate the pinned address list (SSRF blocked)";
                    response.error_code = "ssrf_blocked";
                    response.blocked_by_ssrf = true;
                    return response;
                }
            }
        }
    }

    CurlEasy easy;
    if (!easy.valid()) {
        response.error = "curl_easy_init failed";
        response.error_code = "connect";
        return response;
    }
    char error_buffer[CURL_ERROR_SIZE] = {};
    TransferContext context;
    context.max_bytes = options.max_bytes;

    CurlOptions opts(easy.handle);
    opts.set(CURLOPT_URL, url.c_str());
    opts.set(CURLOPT_NOSIGNAL, 1L);
    opts.set(CURLOPT_FOLLOWLOCATION, 0L);
    opts.set(CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(timeout));
    // One deadline per hop (connect, send, headers, body stream); the shared
    // layer already clamped timeout_ms to the remaining request budget (FIX-081).
    opts.set(CURLOPT_TIMEOUT_MS, static_cast<long>(timeout));
    opts.set(CURLOPT_LOW_SPEED_LIMIT, 1024L);
    opts.set(CURLOPT_LOW_SPEED_TIME, static_cast<long>((timeout + 999) / 1000 + 1));
    opts.set(CURLOPT_SSL_VERIFYPEER, 1L);
    opts.set(CURLOPT_SSL_VERIFYHOST, 2L);
    // TLS floor: 1.2, ceiling whatever the linked TLS library supports.
    opts.set(CURLOPT_SSLVERSION, static_cast<long>(CURL_SSLVERSION_TLSv1_2) |
                                     static_cast<long>(CURL_SSLVERSION_MAX_DEFAULT));
    // "" lets libcurl advertise and decode every encoding its build supports
    // (gzip/deflate always; br/zstd only when linked), never undecoded bytes.
    opts.set(CURLOPT_ACCEPT_ENCODING, "");
    opts.set(CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(options.max_bytes));
    opts.set(CURLOPT_ERRORBUFFER, error_buffer);
    opts.set(CURLOPT_WRITEFUNCTION, &write_callback);
    opts.set(CURLOPT_WRITEDATA, &context);
    opts.set(CURLOPT_HEADERFUNCTION, &header_callback);
    opts.set(CURLOPT_HEADERDATA, &context);
    opts.set(CURLOPT_USERAGENT, kHttpClientUserAgent);
    // Only host-name targets on the direct path carry a pin (see above).
    if (!resolve_list.empty()) opts.set(CURLOPT_RESOLVE, resolve_list.list);
    if (effective.active) {
        // The applicability verdict is proxy_applies_to_url()'s; libcurl must
        // not second-guess it with its own no_proxy parsing.
        opts.set(CURLOPT_PROXY, effective.url.c_str());
        opts.set(CURLOPT_NOPROXY, "");
        if (!effective.username.empty()) {
            opts.set(CURLOPT_PROXYUSERNAME, effective.username.c_str());
            opts.set(CURLOPT_PROXYPASSWORD, effective.password.c_str());
        }
    } else {
        // Direct path: disable every proxy source (including the environment)
        // so libcurl cannot route around the pinned addresses above.
        opts.set(CURLOPT_PROXY, "");
        opts.set(CURLOPT_NOPROXY, "*");
    }

    CurlSlist header_list;
    auto append_header = [&](const std::string& line) {
        if (header_list.append(line)) return true;
        response.error = "cannot allocate the HTTP request header list";
        response.error_code = "send";
        return false;
    };
    bool has_content_type = false;
    bool has_expect = false;
    for (const auto& kv : request.headers) {
        const std::string lower_name = lower_ascii(kv.first);
        std::string value = kv.second;
        if (lower_name == "accept-encoding") {
            value = strip_brotli_tokens(value);
            if (value.empty()) continue;
        }
        if (lower_name == "content-type") has_content_type = true;
        if (lower_name == "expect") has_expect = true;
        if (!append_header(kv.first + ": " + value)) return response;
    }

    std::string method = request.method.empty() ? std::string("GET") : request.method;
    for (char& c : method) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    const bool has_body = !request.body.empty();
    const bool body_method = method == "POST" || method == "PUT" || method == "PATCH";
    const bool send_body = has_body || body_method;
    if (method == "HEAD") {
        opts.set(CURLOPT_NOBODY, 1L);
    } else if (method == "GET" && !has_body) {
        opts.set(CURLOPT_HTTPGET, 1L);
    } else if (method == "POST") {
        opts.set(CURLOPT_POST, 1L);
    } else {
        opts.set(CURLOPT_CUSTOMREQUEST, method.c_str());
    }
    if (send_body) {
        // Size before data: COPYPOSTFIELDS copies exactly POSTFIELDSIZE bytes,
        // so a body containing NUL bytes survives intact.
        opts.set(CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(request.body.size()));
        opts.set(CURLOPT_COPYPOSTFIELDS, request.body.data());
        if (!has_content_type) {
            // "Name:" with no value removes a header libcurl would add itself
            // (the form-urlencoded default); WinHTTP never adds it.
            if (!append_header("Content-Type:")) return response;
        }
    }
    if (!has_expect) {
        // WinHTTP never generates "Expect: 100-continue"; suppress libcurl's.
        if (!append_header("Expect:")) return response;
    }
    if (!header_list.empty()) opts.set(CURLOPT_HTTPHEADER, header_list.list);

    if (!opts.ok) {
        response.error = "curl_easy_setopt rejected an HTTP transport option";
        response.error_code = "connect";
        return response;
    }
    const CURLcode perform_code = curl_easy_perform(easy.handle);
    if (perform_code != CURLE_OK) {
        if (context.too_large || perform_code == CURLE_FILESIZE_EXCEEDED) {
            response.error_code = "too_large";
            response.error = "response body exceeds the " + std::to_string(options.max_bytes) +
                             " byte download cap";
            return response;
        }
        response.error_code = map_curl_error(perform_code);
        response.error = "HTTP transport error: " +
                         std::string(curl_easy_strerror(perform_code)) + " (libcurl " +
                         std::to_string(static_cast<int>(perform_code)) + ")";
        if (error_buffer[0] != '\0') {
            response.error += std::string(" [") + error_buffer + "]";
        }
        return response;
    }

    if (!effective.active) {
        // Second line of defense behind CURLOPT_RESOLVE: verify the address
        // that actually completed the TCP handshake is not denied.
        char* primary_ip = nullptr;
        if (curl_easy_getinfo(easy.handle, CURLINFO_PRIMARY_IP, &primary_ip) == CURLE_OK &&
            primary_ip != nullptr && primary_ip[0] != '\0') {
            sockaddr_storage peer{};
            bool parsed_ip = false;
            sockaddr_in v4{};
            if (::inet_pton(AF_INET, primary_ip, &v4.sin_addr) == 1) {
                std::memcpy(&peer, &v4, sizeof(v4));
                parsed_ip = true;
            } else {
                sockaddr_in6 v6{};
                if (::inet_pton(AF_INET6, primary_ip, &v6.sin6_addr) == 1) {
                    std::memcpy(&peer, &v6, sizeof(v6));
                    parsed_ip = true;
                }
            }
            if (parsed_ip && sockaddr_is_denied(peer)) {
                response.error_code = "dns_rebinding";
                response.blocked_by_ssrf = true;
                response.error =
                    "connected peer is inside a denied private/loopback network (SSRF peer "
                    "verification)";
                return response;
            }
        }
    }

    long info_status = 0;
    if (curl_easy_getinfo(easy.handle, CURLINFO_RESPONSE_CODE, &info_status) != CURLE_OK) {
        info_status = 0;
    }
    const long status = info_status > 0 ? info_status : context.status;
    response.status = static_cast<int>(status);
    char* info_content_type = nullptr;
    if (curl_easy_getinfo(easy.handle, CURLINFO_CONTENT_TYPE, &info_content_type) == CURLE_OK &&
        info_content_type != nullptr && *info_content_type != '\0') {
        response.content_type = info_content_type;
    } else {
        response.content_type = context.content_type;
    }

    if (is_followable_redirect(status) && !context.location.empty()) {
        response.location = context.location;
        response.ok = true;
        return response;
    }

    std::string body = std::move(context.body);
    const std::string content_type = response.content_type;
    bool textual = is_textual_content_type(content_type);
    if (!textual && content_type.empty()) {
        // Servers occasionally omit Content-Type; sniff markup/JSON so a
        // legacy <meta charset> page is still normalized to UTF-8.
        std::size_t i = 0;
        while (i < body.size() && i < 64 &&
               (body[i] == ' ' || body[i] == '\t' || body[i] == '\r' || body[i] == '\n')) {
            ++i;
        }
        textual = i < body.size() && (body[i] == '<' || body[i] == '{');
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

#endif  // !_WIN32
