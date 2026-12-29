// VibeZoo native -- SSRF-hardened HTTP client (blueprint §5.5).
// WinHTTP backend on Windows (http_client_win32.cpp); compiling stub otherwise.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vibezoo::web {

inline constexpr const char* kHttpClientUserAgent = "VibeZoo/0.17.0";

struct HttpClientOptions {
    int timeout_ms = 15000;
    std::size_t max_bytes = 5u * 1024u * 1024u;  // 5 MiB download cap
    int max_redirects = 5;
    bool allow_local_network = false;
    bool use_proxy = false;  // opt-in AUTOMATIC_PROXY; disables peer rebinding verification
};

struct HttpResponse {
    bool ok = false;
    int status = 0;  // 0 on transport failure
    std::string body;
    std::string content_type;
    std::string location;  // raw Location header on 3xx responses
    std::string final_url;
    std::string error;
    std::string error_code;  // bad_url | ssrf_blocked | dns | dns_rebinding | timeout |
                             // connect | send | receive | too_large | too_many_redirects |
                             // bad_redirect | unsupported
    int redirects = 0;
    bool blocked_by_ssrf = false;
};

struct HttpRequest {
    std::string method = "GET";
    std::string url;
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
};

struct ParsedUrl {
    bool valid = false;
    std::string error;
    std::string scheme;  // "http" | "https"
    std::string host;    // lowercased; IPv6 literals without brackets
    bool is_ipv6_literal = false;
    int port = 0;
    std::string path_query;  // starts with '/'
};

struct UrlValidation {
    bool ok = false;
    std::string error;
    std::string error_code;
    ParsedUrl parsed;
    std::vector<std::string> resolved_ips;
};

ParsedUrl parse_url(std::string_view url);
bool is_ipv4_denied(const std::uint8_t ip[4]);
bool is_ipv6_denied(const std::uint8_t ip[16]);

// Scheme allowlist (http/https only), getaddrinfo resolution and the
// default-deny private/loopback/link-local IP filter over every result.
UrlValidation validate_url_and_resolve_ip(std::string_view url, bool allow_local_network = false);

// True when a proxy transport is configured (via VIBEZOO_WEB_PROXY or options.use_proxy).
bool proxy_transport_active(const HttpClientOptions& options);

// True when the given URL will actually be routed through a proxy (for
// VIBEZOO_WEB_PROXY=auto, checks system proxy / PAC and returns false on DIRECT).
bool proxy_applies_to_url(std::string_view url, const HttpClientOptions& options);

// Validates a URL for an upcoming request, skipping local DNS lookup only when
// the target URL actually routes through a proxy.
UrlValidation validate_url_for_request(std::string_view url, const HttpClientOptions& options);

// Validates the initial URL and every manual redirect hop, up to max_redirects.
HttpResponse http_request(const HttpRequest& request, const HttpClientOptions& options);
HttpResponse http_get(std::string_view url, const HttpClientOptions& options = {});
HttpResponse http_post(std::string_view url, std::string_view body,
                       std::string_view content_type, const HttpClientOptions& options = {});

// Resolves a Location header value against the URL that produced it.
std::string resolve_redirect_url(std::string_view base_url, std::string_view location);

// Single transport round-trip without redirect following; implemented in
// http_client_win32.cpp (WinHTTP) or http_client_posix.cpp (stub).
HttpResponse perform_http_once(const HttpRequest& request, const HttpClientOptions& options,
                               const ParsedUrl& parsed);

}  // namespace vibezoo::web
