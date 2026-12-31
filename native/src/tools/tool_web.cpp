// VibeZoo native -- vz_web: Exa/DuckDuckGo search and SSRF-hardened page fetch
// with HTML-to-Markdown conversion (blueprint §5.1 #6, §5.5).
#include "tools/tool_web.hpp"
#include "tools/tool_common.hpp"

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <chrono>
#include <cstdarg>
#include <cstdlib>
#include <cstdio>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#endif

#include "mcp/tool_schemas.hpp"
#include "platform/platform.hpp"
#include "web/html_markdown.hpp"
#include "web/http_client.hpp"

namespace vibezoo::tools {
namespace {

using json = mcp::json;

// Remote documents (Exa/DuckDuckGo responses, fetched pages) are untrusted:
// dumping a deeply nested DOM recurses and overflows the stack.
constexpr std::size_t kMaxRemoteJsonDepth = 64;

bool web_proxy_opted_in() {
    web::HttpClientOptions opts;
    opts.use_proxy = false;
    return web::proxy_transport_active(opts);
}

bool system_proxy_configured() {
#ifdef _WIN32
    static const bool configured = [] {
        WINHTTP_CURRENT_USER_IE_PROXY_CONFIG config{};
        if (!::WinHttpGetIEProxyConfigForCurrentUser(&config)) return false;
        const bool result = config.fAutoDetect || (config.lpszProxy != nullptr && *config.lpszProxy != L'\0');
        if (config.lpszAutoConfigUrl != nullptr) ::GlobalFree(config.lpszAutoConfigUrl);
        if (config.lpszProxy != nullptr) ::GlobalFree(config.lpszProxy);
        if (config.lpszProxyBypass != nullptr) ::GlobalFree(config.lpszProxyBypass);
        return result;
    }();
    return configured;
#else
    return false;
#endif
}

// Reads settings::instance().web.accept_language on each call so hot-reload
// takes effect immediately (FUP-027).
std::string configured_accept_language() {
    static constexpr const char* kFallback = "en-US,en;q=0.9";
    std::string v = settings::instance().web.accept_language;
    for (char& c : v) {
        if (c == '\r' || c == '\n' || c == '\0') c = ' ';
    }
    std::size_t begin = 0;
    std::size_t end = v.size();
    while (begin < end && (v[begin] == ' ' || v[begin] == '\t')) ++begin;
    while (end > begin && (v[end - 1] == ' ' || v[end - 1] == '\t')) --end;
    v = v.substr(begin, end - begin);
    return v.empty() ? std::string(kFallback) : v;
}

bool explicit_url_scheme(const std::string& url, std::string& scheme) {
    if (url.empty() || !std::isalpha(static_cast<unsigned char>(url[0]))) return false;
    std::size_t i = 1;
    while (i < url.size()) {
        const char c = url[i];
        const bool scheme_char = std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '+' ||
                                 c == '-' || c == '.';
        if (!scheme_char) break;
        ++i;
    }
    if (i >= url.size() || url[i] != ':') return false;
    if (url.compare(i, 3, "://") == 0) {
        scheme = url.substr(0, i);
        for (char& sc : scheme) {
            sc = static_cast<char>(std::tolower(static_cast<unsigned char>(sc)));
        }
        return true;
    }
    // "host:8080/path" is a port, not a scheme: the remainder is all digits up
    // to the path separator.
    bool port_like = i + 1 < url.size();
    for (std::size_t k = i + 1; k < url.size() && url[k] != '/' && url[k] != '?' && url[k] != '#';
         ++k) {
        if (std::isdigit(static_cast<unsigned char>(url[k])) == 0) {
            port_like = false;
            break;
        }
    }
    if (port_like) return false;
    if (i == 1) return false;  // "c:/..." Windows drive letter, not a scheme
    scheme = url.substr(0, i);
    for (char& sc : scheme) {
        sc = static_cast<char>(std::tolower(static_cast<unsigned char>(sc)));
    }
    return true;
}

std::string format_str(const char* fmt, ...) {
    char buf[512];
    va_list args;
    va_start(args, fmt);
    const int n = std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (n <= 0) return std::string();
    if (static_cast<std::size_t>(n) < sizeof(buf)) {
        return std::string(buf, static_cast<std::size_t>(n));
    }
    std::string out(static_cast<std::size_t>(n) + 1, '\0');
    va_start(args, fmt);
    std::vsnprintf(out.data(), out.size(), fmt, args);
    va_end(args);
    out.resize(static_cast<std::size_t>(n));
    return out;
}

std::string to_lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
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

std::string one_line(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    bool last_space = true;
    for (const char c : s) {
        const bool space = c == '\n' || c == '\r' || c == '\t' || c == ' ';
        if (space) {
            if (!last_space) out.push_back(' ');
        } else {
            if (c == '[') out.push_back('(');
            else if (c == ']') out.push_back(')');
            else out.push_back(c);
        }
        last_space = space;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

std::string arg_string(const json& args, const char* key, const std::string& def = {}) {
    const auto it = args.find(key);
    if (it != args.end() && it->is_string()) return it->get<std::string>();
    return def;
}

int arg_int(const json& args, const char* key, int def) {
    const auto it = args.find(key);
    if (it == args.end()) return def;
    constexpr long long kMin = -1000000000LL;
    constexpr long long kMax = 1000000000LL;
    if (it->is_number()) {
        const double v = it->get<double>();
        if (v > static_cast<double>(kMax)) return static_cast<int>(kMax);
        if (v < static_cast<double>(kMin)) return static_cast<int>(kMin);
        return static_cast<int>(v);
    }
    if (it->is_string()) {
        const std::string s = it->get<std::string>();
        char* end = nullptr;
        errno = 0;
        const long long v = std::strtoll(s.c_str(), &end, 10);
        if (end != nullptr && *end == '\0' && end != s.c_str()) {
            if (errno == ERANGE || v > kMax) return static_cast<int>(kMax);
            if (v < kMin) return static_cast<int>(kMin);
            return static_cast<int>(v);
        }
    }
    return def;
}

mcp::ToolResult text_result(std::string text) {
    mcp::ToolResult result;
    result.text = std::move(text);
    return result;
}

mcp::ToolResult error_result(std::string text) {
    mcp::ToolResult result;
    result.text = std::move(text);
    result.is_error = true;
    return result;
}

std::string json_string_field(const json& obj, const char* key) {
    const auto it = obj.find(key);
    if (it != obj.end() && it->is_string()) return it->get<std::string>();
    return {};
}

web::HttpResponse request_with_retry(const std::string& method, const std::string& url,
                                     const std::string& body,
                                     const std::vector<std::pair<std::string, std::string>>& headers) {
    web::HttpClientOptions options;
    options.use_proxy = web_proxy_opted_in();
    const auto& configured = settings::instance().web;
    options.timeout_ms = static_cast<int>(configured.timeout_ms);
    options.max_redirects = static_cast<int>(configured.max_redirects);
    // Non-idempotent requests (POST search engines such as Exa) must never be
    // replayed automatically: a timeout after the server accepted the request
    // would double-bill and stall the tool for the full backoff window.
    const std::string upper_method = [&] {
        std::string m = method;
        for (char& c : m) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return m;
    }();
    const bool idempotent = upper_method == "GET" || upper_method == "HEAD" ||
                            upper_method == "PUT" || upper_method == "DELETE" ||
                            upper_method == "OPTIONS";
    static const int kBackoffMs[2] = {500, 1500};
    web::HttpRequest request;
    request.method = method;
    request.url = url;
    request.body = body;
    request.headers = headers;
    web::HttpResponse response;
    for (int attempt = 0; attempt <= 2; ++attempt) {
        response = web::http_request(request, options);
        bool retryable = false;
        if (!response.ok) {
            retryable = response.error_code == "timeout" || response.error_code == "connect" ||
                        response.error_code == "send" || response.error_code == "receive" ||
                        response.error_code == "dns";
        } else if (response.status >= 500) {
            retryable = true;
        }
        if (!idempotent || !retryable || attempt == 2) return response;
        std::this_thread::sleep_for(std::chrono::milliseconds(kBackoffMs[attempt]));
    }
    return response;
}

// ---------------------------------------------------------------------------
// search
// ---------------------------------------------------------------------------

std::vector<SearchHit> parse_exa_results(const json& parsed, int max_results) {
    if (parsed.is_discarded() || !parsed.is_object()) return {};
    const auto results_it = parsed.find("results");
    if (results_it == parsed.end() || !results_it->is_array()) return {};
    std::vector<SearchHit> hits;
    for (const auto& item : *results_it) {
        if (!item.is_object()) continue;
        if (static_cast<int>(hits.size()) >= max_results) break;
        SearchHit hit;
        hit.title = json_string_field(item, "title");
        hit.url = json_string_field(item, "url");
        if (hit.title.empty()) hit.title = hit.url;
        std::string snippet;
        if (const auto hl = item.find("highlights"); hl != item.end() && hl->is_array()) {
            for (const auto& h : *hl) {
                if (!h.is_string()) continue;
                if (!snippet.empty()) snippet += " ... ";
                snippet += h.get<std::string>();
            }
        }
        if (snippet.empty()) {
            std::string text = json_string_field(item, "summary");
            if (text.empty()) text = json_string_field(item, "text");
            if (text.size() > 400) text = text.substr(0, 400) + "...";
            snippet = text;
        }
        hit.snippet = snippet.empty() ? "No description available." : snippet;
        hits.push_back(std::move(hit));
    }
    return hits;
}

int hex_digit(char h) {
    if (h >= '0' && h <= '9') return h - '0';
    if (h >= 'a' && h <= 'f') return h - 'a' + 10;
    if (h >= 'A' && h <= 'F') return h - 'A' + 10;
    return -1;
}

std::string percent_decode(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '+') {
            out.push_back(' ');
            continue;
        }
        if (c == '%' && i + 2 < s.size()) {
            const int hi = hex_digit(s[i + 1]);
            const int lo = hex_digit(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(c);
    }
    return out;
}

std::string url_encode_component(const std::string& s) {
    std::string out;
    out.reserve(s.size() * 3);
    for (const unsigned char c : s) {
        if (std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out += format_str("%%%02X", static_cast<unsigned>(c));
        }
    }
    return out;
}

// DuckDuckGo wraps outbound links in a redirector
// (//duckduckgo.com/l/?uddg=<percent-encoded target>). Only that host may be
// unwrapped: a third-party URL that merely carries an "uddg=" query parameter
// is returned untouched, and only a real "?uddg=" or "&uddg=" boundary counts.
std::string decode_ddg_url(const std::string& raw) {
    const std::string decoded = web::decode_html_entities(raw);
    std::string host;
    if (decoded.rfind("//", 0) == 0) {
        const std::size_t start = 2;
        host = decoded.substr(start, decoded.find_first_of("/?#", start) - start);
    } else if (const std::size_t scheme = decoded.find("://");
               scheme != std::string::npos) {
        const std::size_t start = scheme + 3;
        host = decoded.substr(start, decoded.find_first_of("/?#", start) - start);
    }
    host = to_lower(host);
    const std::size_t colon = host.find(':');
    if (colon != std::string::npos) host = host.substr(0, colon);
    bool is_ddg = host == "duckduckgo.com" || host == "www.duckduckgo.com";
    if (!is_ddg && host.size() > 13 && host.compare(host.size() - 13, 13, ".duckduckgo.com") == 0) {
        is_ddg = true;
    }
    if (!is_ddg) return decoded;
    const std::size_t query = decoded.find('?');
    if (query == std::string::npos) return decoded;
    std::size_t uddg = decoded.find("uddg=", query + 1);
    while (uddg != std::string::npos && uddg > 0 && decoded[uddg - 1] != '?' &&
           decoded[uddg - 1] != '&') {
        uddg = decoded.find("uddg=", uddg + 1);
    }
    if (uddg == std::string::npos) return decoded;
    std::string encoded = decoded.substr(uddg + 5);
    const std::size_t amp = encoded.find('&');
    if (amp != std::string::npos) encoded = encoded.substr(0, amp);
    return percent_decode(encoded);
}

bool expand_template(const std::string& input, const std::string& query, int max_results,
                     bool url_context, std::string& out, std::string& error,
                     const std::string& exa_key_fallback = {}) {
    out.clear();
    error.clear();
    const std::string query_value = url_context ? url_encode_component(query) : query;
    const std::string max_value = std::to_string(max_results);
    std::size_t pos = 0;
    while (pos < input.size()) {
        const std::size_t open = input.find('{', pos);
        if (open == std::string::npos) {
            out.append(input, pos, std::string::npos);
            break;
        }
        out.append(input, pos, open - pos);
        const std::size_t close = input.find('}', open + 1);
        if (close == std::string::npos) {
            out.append(input, open, std::string::npos);
            break;
        }
        const std::string token = input.substr(open + 1, close - open - 1);
        if (token == "query") {
            out += query_value;
        } else if (token == "max_results") {
            out += max_value;
        } else if (token.starts_with("env:")) {
            const std::string name = token.substr(4);
            auto value = platform::getenv_utf8(name.c_str());
            if ((!value || value->empty()) && name == "EXA_API_KEY" && !exa_key_fallback.empty()) {
                value = exa_key_fallback;
            }
            if (name.empty() || !value || value->empty()) {
                error = "unresolved environment variable " +
                        (name.empty() ? std::string("<empty>") : name);
                return false;
            }
            out += url_context ? url_encode_component(*value) : *value;
        } else {
            out += input.substr(open, close - open + 1);
        }
        pos = close + 1;
    }
    return true;
}

json expand_json_value(const json& value, const std::string& query, int max_results,
                       bool& ok, std::string& error,
                       const std::string& exa_key_fallback = {}) {
    if (value.is_string()) {
        const std::string& raw = value.get_ref<const std::string&>();
        if (raw == "{max_results}") return json(max_results);
        std::string expanded;
        if (!expand_template(raw, query, max_results, false, expanded, error,
                             exa_key_fallback)) {
            ok = false;
            if (error.empty()) error = "failed to expand engine request template";
            return json();
        }
        return json(expanded);
    }
    if (value.is_array()) {
        json out = json::array();
        for (const auto& item : value) {
            out.push_back(expand_json_value(item, query, max_results, ok, error,
                                            exa_key_fallback));
            if (!ok) {
                if (error.empty()) error = "failed to expand engine request template";
                return json();
            }
        }
        return out;
    }
    if (value.is_object()) {
        json out = json::object();
        for (auto it = value.begin(); it != value.end(); ++it) {
            out[it.key()] = expand_json_value(it.value(), query, max_results, ok, error,
                                              exa_key_fallback);
            if (!ok) {
                if (error.empty()) error = "failed to expand engine request template";
                return json();
            }
        }
        return out;
    }
    return value;
}

std::string safe_url_validation_error(const web::UrlValidation& validation) {
    if (validation.error_code == "ssrf_blocked" || validation.error_code == "dns_rebinding") {
        return "engine URL rejected (ssrf_blocked): target address is denied";
    }
    if (validation.error_code == "dns") {
        return "engine URL rejected (dns): host resolution failed";
    }
    if (validation.error_code == "bad_url") {
        return "engine URL rejected (bad_url): invalid URL or denied scheme";
    }
    return "engine URL rejected (" + validation.error_code + ")";
}

bool prepare_engine_request(const settings::WebEngine& engine, const std::string& query,
                            int max_results, web::HttpRequest& request, std::string& error,
                            const std::string& exa_key_fallback = {}) {
    request = web::HttpRequest{};
    request.method = engine.method.empty() ? "GET" : engine.method;
    if (!expand_template(engine.url, query, max_results, true, request.url, error,
                         exa_key_fallback)) {
        return false;
    }
    for (const auto& [name, value] : engine.headers) {
        std::string expanded;
        if (!expand_template(value, query, max_results, false, expanded, error,
                             exa_key_fallback)) {
            return false;
        }
        // Header values must never carry CR/LF/NUL (CWE-113); the HTTP client
        // rejects them too, but sanitizing here keeps the error about the
        // engine config instead of a transport-level bad_header.
        for (char& c : expanded) {
            if (c == '\r' || c == '\n' || c == '\0') c = ' ';
        }
        request.headers.emplace_back(name, expanded);
    }
    if (!engine.body.is_null() && !engine.body.empty()) {
        bool ok = true;
        const json expanded =
            expand_json_value(engine.body, query, max_results, ok, error, exa_key_fallback);
        if (!ok) {
            if (error.empty()) error = "failed to expand engine request template";
            return false;
        }
        request.body = expanded.dump();
    }
    return true;
}

std::string attr_of_tag(std::string_view tag, std::string_view wanted) {
    const auto space = [](char c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r';
    };
    const std::size_t n = tag.size();
    std::size_t i = 0;
    while (i < n) {
        while (i < n && (space(tag[i]) || tag[i] == '<' || tag[i] == '/' || tag[i] == '>')) ++i;
        const std::size_t key_start = i;
        while (i < n && !space(tag[i]) && tag[i] != '=' && tag[i] != '>') ++i;
        const std::string_view key = tag.substr(key_start, i - key_start);
        while (i < n && space(tag[i])) ++i;
        std::string_view value;
        if (i < n && tag[i] == '=') {
            ++i;
            while (i < n && space(tag[i])) ++i;
            if (i < n && (tag[i] == '"' || tag[i] == '\'')) {
                const char q = tag[i++];
                const std::size_t v_start = i;
                while (i < n && tag[i] != q) ++i;
                value = tag.substr(v_start, i - v_start);
                if (i < n) ++i;
            } else {
                const std::size_t v_start = i;
                while (i < n && !space(tag[i]) && tag[i] != '>') ++i;
                value = tag.substr(v_start, i - v_start);
            }
        }
        if (!key.empty() && key.size() == wanted.size() && to_lower(std::string(key)) == wanted) {
            return std::string(value);
        }
    }
    return {};
}

struct HtmlNode {
    std::string tag;
    std::vector<std::string> classes;
    std::size_t parent = std::string::npos;
    std::size_t begin = 0;
    std::size_t end = 0;
    std::string href;
};

std::size_t html_tag_end(const std::string& html, std::size_t open) {
    char quote = 0;
    for (std::size_t i = open + 1; i < html.size(); ++i) {
        const char c = html[i];
        if (quote != 0) {
            if (c == quote) quote = 0;
        } else if (c == '\'' || c == '"') {
            quote = c;
        } else if (c == '>') {
            return i;
        }
    }
    return std::string::npos;
}

std::size_t find_ascii_ci(const std::string& haystack, const char* needle, std::size_t from) {
    const std::size_t needle_len = std::char_traits<char>::length(needle);
    if (needle_len == 0 || from >= haystack.size() || haystack.size() - from < needle_len) {
        return std::string::npos;
    }
    for (std::size_t i = from; i + needle_len <= haystack.size(); ++i) {
        std::size_t k = 0;
        while (k < needle_len &&
               std::tolower(static_cast<unsigned char>(haystack[i + k])) ==
                   std::tolower(static_cast<unsigned char>(needle[k]))) {
            ++k;
        }
        if (k == needle_len) return i;
    }
    return std::string::npos;
}

std::vector<HtmlNode> parse_html_nodes(const std::string& html) {
    constexpr std::size_t kMaxHtmlStackDepth = 256;
    constexpr std::size_t kMaxHtmlNodes = 200000;
    std::vector<HtmlNode> nodes;
    std::vector<std::size_t> stack;
    // Maps open tag name -> stack positions (LIFO) for O(1) unmatched closing
    // tag lookup and bounded linear time on deeply nested hostile HTML (FUP-027).
    std::unordered_map<std::string, std::vector<std::size_t>> open_by_tag;
    auto pop_to = [&](std::size_t new_size, std::size_t close_pos) {
        while (stack.size() > new_size) {
            const std::size_t idx = stack.back();
            nodes[idx].end = close_pos;
            auto it = open_by_tag.find(nodes[idx].tag);
            if (it != open_by_tag.end() && !it->second.empty()) it->second.pop_back();
            stack.pop_back();
        }
    };
    static const std::unordered_set<std::string> void_tags = {
        "area", "base", "br", "col", "embed", "hr", "img", "input", "link",
        "meta", "param", "source", "track", "wbr",
    };
    std::size_t pos = 0;
    while (pos < html.size() && nodes.size() < kMaxHtmlNodes) {
        const std::size_t open = html.find('<', pos);
        if (open == std::string::npos) break;
        if (html.compare(open, 4, "<!--") == 0) {
            const std::size_t end = html.find("-->", open + 4);
            pos = end == std::string::npos ? html.size() : end + 3;
            continue;
        }
        const std::size_t tag_end = html_tag_end(html, open);
        if (tag_end == std::string::npos) break;
        const std::string_view tag_text(html.data() + open + 1, tag_end - open - 1);
        if (tag_text.empty()) {
            pos = tag_end + 1;
            continue;
        }
        if (tag_text.front() == '!' || tag_text.front() == '?') {
            pos = tag_end + 1;
            continue;
        }
        const bool closing = tag_text.front() == '/';
        std::size_t name_start = closing ? 1 : 0;
        while (name_start < tag_text.size() &&
               std::isspace(static_cast<unsigned char>(tag_text[name_start]))) {
            ++name_start;
        }
        std::size_t name_end = name_start;
        while (name_end < tag_text.size() &&
               !std::isspace(static_cast<unsigned char>(tag_text[name_end])) &&
               tag_text[name_end] != '/' && tag_text[name_end] != '>') {
            ++name_end;
        }
        const std::string name = to_lower(std::string(tag_text.substr(name_start, name_end - name_start)));
        if (name.empty()) {
            pos = tag_end + 1;
            continue;
        }
        if (closing) {
            const auto it = open_by_tag.find(name);
            if (it != open_by_tag.end() && !it->second.empty()) {
                // Implicitly close every unclosed descendant still on the stack.
                pop_to(it->second.back(), open);
            }
            pos = tag_end + 1;
            continue;
        }
        bool self_closing = false;
        for (std::size_t i = tag_text.size(); i-- > 0;) {
            if (std::isspace(static_cast<unsigned char>(tag_text[i]))) continue;
            self_closing = tag_text[i] == '/';
            break;
        }
        const bool rawtext = name == "script" || name == "style";
        if (!rawtext) {
            // HTML5 implicit end tags: a new <li> closes an open <li> in the
            // same list, <td>/<th>/<tr> close the preceding cell/row, and a
            // block element closes an open <p>.
            const auto close_within = [&](const char* what,
                                          std::initializer_list<const char*> barriers) {
                for (std::size_t k = stack.size(); k-- > 0;) {
                    const std::string& t = nodes[stack[k]].tag;
                    if (t == what) {
                        pop_to(k, open);
                        return true;
                    }
                    for (const char* barrier : barriers) {
                        if (t == barrier) return false;
                    }
                }
                return false;
            };
            if (name == "li") {
                close_within("li", {"ul", "ol", "menu", "table"});
            } else if (name == "td" || name == "th") {
                if (!close_within(name == "td" ? "td" : "th", {"tr", "table"})) {
                    close_within(name == "td" ? "th" : "td", {"tr", "table"});
                }
            } else if (name == "tr") {
                close_within("tr", {"table"});
            } else if (name == "option") {
                close_within("option", {"select"});
            }
            static const std::unordered_set<std::string> p_closers = {
                "address", "article", "aside", "blockquote", "details", "div", "dl",
                "fieldset", "figcaption", "figure", "footer", "form", "h1", "h2", "h3",
                "h4", "h5", "h6", "header", "hgroup", "hr", "main", "menu", "nav", "ol",
                "p", "pre", "section", "table", "ul",
            };
            if (!stack.empty() && nodes[stack.back()].tag == "p" && p_closers.contains(name)) {
                pop_to(stack.size() - 1, open);
            }
        }
        HtmlNode node;
        node.tag = name;
        node.parent = stack.empty() ? std::string::npos : stack.back();
        node.begin = tag_end + 1;
        node.end = html.size();
        const std::string tag = html.substr(open, tag_end - open + 1);
        node.href = attr_of_tag(tag, "href");
        std::istringstream classes(attr_of_tag(tag, "class"));
        std::string class_name;
        while (classes >> class_name) node.classes.push_back(class_name);
        const std::size_t index = nodes.size();
        nodes.push_back(std::move(node));
        if (!self_closing && rawtext) {
            // RAWTEXT: markup inside <script>/<style> is data, not tags.
            const char* closer = name == "script" ? "</script" : "</style";
            const std::size_t close = find_ascii_ci(html, closer, tag_end + 1);
            const std::size_t content_end = close == std::string::npos ? html.size() : close;
            nodes[index].end = content_end;
            if (close == std::string::npos) {
                pos = html.size();
            } else {
                const std::size_t close_tag_end = html.find('>', close);
                pos = close_tag_end == std::string::npos ? html.size() : close_tag_end + 1;
            }
            continue;
        }
        if (!self_closing && !void_tags.contains(name) && stack.size() < kMaxHtmlStackDepth) {
            open_by_tag[name].push_back(stack.size());
            stack.push_back(index);
        } else {
            nodes[index].end = tag_end + 1;
        }
        pos = tag_end + 1;
    }
    return nodes;
}

struct SelectorPart {
    std::string tag;
    std::vector<std::string> classes;
};

std::vector<SelectorPart> parse_selector(const std::string& selector) {
    std::vector<SelectorPart> parts;
    std::istringstream stream(selector);
    std::string token;
    while (stream >> token) {
        SelectorPart part;
        const std::size_t first_dot = token.find('.');
        if (first_dot == std::string::npos) {
            part.tag = to_lower(token);
        } else {
            part.tag = to_lower(token.substr(0, first_dot));
            std::size_t pos = first_dot;
            while (pos < token.size() && token[pos] == '.') {
                const std::size_t end = token.find('.', pos + 1);
                const std::string name = token.substr(pos + 1, end == std::string::npos
                                                                   ? std::string::npos
                                                                   : end - pos - 1);
                if (!name.empty()) part.classes.push_back(name);
                if (end == std::string::npos) break;
                pos = end;
            }
        }
        if (!part.tag.empty() || !part.classes.empty()) parts.push_back(std::move(part));
    }
    return parts;
}

bool selector_part_matches(const HtmlNode& node, const SelectorPart& part) {
    if (!part.tag.empty() && node.tag != part.tag) return false;
    for (const auto& wanted : part.classes) {
        if (std::find(node.classes.begin(), node.classes.end(), wanted) == node.classes.end()) {
            return false;
        }
    }
    return true;
}

bool selector_matches(const std::vector<HtmlNode>& nodes, std::size_t index,
                      const std::vector<SelectorPart>& parts) {
    if (parts.empty() || index >= nodes.size()) return false;
    if (!selector_part_matches(nodes[index], parts.back())) return false;
    std::size_t parent = nodes[index].parent;
    for (std::size_t p = parts.size() - 1; p > 0; --p) {
        while (parent != std::string::npos && !selector_part_matches(nodes[parent], parts[p - 1])) {
            parent = nodes[parent].parent;
        }
        if (parent == std::string::npos) return false;
        parent = nodes[parent].parent;
    }
    return true;
}

std::size_t first_selector_match(const std::vector<HtmlNode>& nodes, std::size_t ancestor,
                                 const std::string& selector) {
    const auto parts = parse_selector(selector);
    if (parts.empty() || ancestor >= nodes.size()) return std::string::npos;
    const std::size_t end = nodes[ancestor].end;
    // The ancestor itself may satisfy the selector (e.g. title_selector ==
    // result_selector when the result element is the anchor).
    for (std::size_t i = ancestor; i < nodes.size() && nodes[i].begin <= end; ++i) {
        if (i != ancestor && nodes[i].begin >= end) break;
        if (selector_matches(nodes, i, parts)) return i;
    }
    return std::string::npos;
}

std::string html_node_text(const std::string& html, const std::vector<HtmlNode>& nodes,
                           std::size_t index) {
    if (index == std::string::npos || index >= nodes.size()) return {};
    const HtmlNode& node = nodes[index];
    if (node.end < node.begin) return {};
    return trim_copy(web::strip_html_tags(std::string_view(html).substr(node.begin, node.end - node.begin)));
}

std::vector<SearchHit> parse_html_scrape_impl(const std::string& html,
                                              const HtmlSelectors& selectors, int max_results,
                                              const std::string& base_url) {
    if (selectors.result.empty() || selectors.title.empty() || selectors.link.empty() ||
        max_results <= 0) {
        return {};
    }
    const auto nodes = parse_html_nodes(html);
    const auto result_parts = parse_selector(selectors.result);
    std::vector<SearchHit> hits;
    std::size_t last_result_end = 0;
    bool has_last_result = false;
    for (std::size_t i = 0; i < nodes.size() && static_cast<int>(hits.size()) < max_results; ++i) {
        if (!selector_matches(nodes, i, result_parts)) continue;
        if (has_last_result && nodes[i].begin < last_result_end) continue;
        has_last_result = true;
        last_result_end = nodes[i].end;
        const std::size_t title_node = first_selector_match(nodes, i, selectors.title);
        const std::size_t link_node = first_selector_match(nodes, i, selectors.link);
        const std::size_t snippet_node = first_selector_match(nodes, i, selectors.snippet);
        std::string url = link_node == std::string::npos
                              ? std::string()
                              : decode_ddg_url(nodes[link_node].href);
        if (url.empty()) continue;
        if (!base_url.empty()) {
            const std::string resolved = web::resolve_redirect_url(base_url, url);
            if (!resolved.empty()) url = resolved;
        }
        SearchHit hit;
        hit.url = url;
        hit.title = html_node_text(html, nodes, title_node);
        if (hit.title.empty()) hit.title = url;
        hit.snippet = html_node_text(html, nodes, snippet_node);
        if (hit.snippet.empty()) hit.snippet = "No description available.";
        hits.push_back(std::move(hit));
    }
    return hits;
}

const json* resolve_dot_path(const json& root, std::string_view path) {
    const json* current = &root;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t end = path.find('.', start);
        const std::string_view part = path.substr(start, end == std::string_view::npos
                                                         ? path.size() - start
                                                         : end - start);
        if (current->is_object()) {
            const auto it = current->find(std::string(part));
            if (it == current->end()) return nullptr;
            current = &*it;
        } else if (current->is_array()) {
            std::size_t index = 0;
            if (part.empty()) return nullptr;
            for (const char c : part) {
                if (c < '0' || c > '9') return nullptr;
                constexpr std::size_t max = std::numeric_limits<std::size_t>::max();
                if (index > (max - static_cast<std::size_t>(c - '0')) / 10) return nullptr;
                index = index * 10 + static_cast<std::size_t>(c - '0');
            }
            if (index >= current->size()) return nullptr;
            current = &(*current)[index];
        } else {
            return nullptr;
        }
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    return current;
}

std::string json_scalar_text(const json* value) {
    if (value == nullptr || value->is_null()) return {};
    if (value->is_string()) return value->get<std::string>();
    return value->dump();
}

std::vector<SearchHit> parse_json_api_results_impl(const json& document,
                                                   const JsonApiPaths& paths, int max_results) {
    if (paths.results.empty() || max_results <= 0) return {};
    const json* results = resolve_dot_path(document, paths.results);
    if (results == nullptr) return {};
    std::vector<SearchHit> hits;
    const auto append = [&](const json& item) {
        if (!item.is_object() || static_cast<int>(hits.size()) >= max_results) return;
        SearchHit hit;
        hit.title = json_scalar_text(resolve_dot_path(item, paths.title));
        hit.url = json_scalar_text(resolve_dot_path(item, paths.link));
        hit.snippet = paths.snippet.empty()
                          ? std::string()
                          : json_scalar_text(resolve_dot_path(item, paths.snippet));
        if (hit.url.empty()) return;
        if (hit.title.empty()) hit.title = hit.url;
        if (hit.snippet.empty()) hit.snippet = "No description available.";
        hits.push_back(std::move(hit));
    };
    if (results->is_array()) {
        for (const auto& item : *results) append(item);
    } else {
        append(*results);
    }
    return hits;
}

std::string ddg_empty_page_message_impl(const std::string& html) {
    const std::string lower = to_lower(html);
    // An explicit "no results" page is an ordinary empty result set even when
    // its boilerplate also mentions "challenge" or captcha copy elsewhere.
    if (lower.find("no results found") != std::string::npos ||
        lower.find("result--no-results") != std::string::npos ||
        lower.find("no-results") != std::string::npos) {
        return {};
    }
    if (lower.find("captcha") != std::string::npos || lower.find("anomaly") != std::string::npos ||
        lower.find("challenge") != std::string::npos) {
        return "DDG challenge page received; parser matched nothing (DDG markup may have changed)";
    }
    return "parser matched nothing (DDG markup may have changed)";
}

std::string resolve_exa_key();

settings::WebEngine effective_exa_engine(const settings::WebEngine& engine) {
    settings::WebEngine effective = engine;
    if (effective.url.empty()) effective.url = "https://api.exa.ai/search";
    if (effective.method.empty()) effective.method = "POST";
    if (effective.headers.empty()) {
        effective.headers = {{"x-api-key", "{env:EXA_API_KEY}"},
                             {"Content-Type", "application/json"},
                             {"Accept", "application/json"}};
    }
    if (effective.body.is_null() || effective.body.empty()) {
        effective.body = {{"query", "{query}"},
                          {"numResults", "{max_results}"},
                          {"contents", {{"highlights", true}}}};
    }
    return effective;
}

std::vector<SearchHit> execute_engine(const settings::WebEngine& engine,
                                      const std::string& query, int max_results,
                                      std::string& error) {
    error.clear();
    // Exa is billed per result and its documented mandate is exactly 10
    // results for engine=exa / auto; ddg and custom engines honor the caller.
    const int effective_max = engine.type == "exa" ? 10 : max_results;
    if (engine.type == "exa") {
        const settings::WebEngine effective = effective_exa_engine(engine);
        const std::string key = resolve_exa_key();
        web::HttpRequest request;
        if (!prepare_engine_request(effective, query, effective_max, request, error, key)) {
            if (error.find("EXA_API_KEY") != std::string::npos) {
                error =
                    "engine=exa requires EXA_API_KEY (environment variable or Windows credential "
                    "'VibeZoo:EXA_API_KEY'); use engine=ddg for DuckDuckGo";
            }
            return {};
        }
        web::HttpClientOptions validate_opts;
        validate_opts.allow_local_network = false;
        validate_opts.use_proxy = web_proxy_opted_in();
        const web::UrlValidation validation =
            web::validate_url_for_request(request.url, validate_opts);
        if (!validation.ok) {
            error = safe_url_validation_error(validation);
            return {};
        }
        const web::HttpResponse response =
            request_with_retry(request.method, request.url, request.body, request.headers);
        if (!response.ok) {
            error = with_system_proxy_hint(response.error, response.error_code,
                                           system_proxy_configured(), web_proxy_opted_in()) +
                    " (" + response.error_code + ")";
            return {};
        }
        if (response.status < 200 || response.status >= 300) {
            error = format_str("HTTP %d from engine %s", response.status, effective.name.c_str());
            return {};
        }
        const bool depth_ok = mcp::json_nesting_within(response.body, kMaxRemoteJsonDepth);
        const json parsed = depth_ok ? json::parse(response.body, nullptr, false)
                                     : json(json::value_t::discarded);
        if (parsed.is_discarded()) {
            error = depth_ok ? "invalid JSON response from engine " + effective.name
                             : "JSON response exceeds nesting cap from engine " + effective.name;
            return {};
        }
        return parse_exa_results(parsed, effective_max);
    }

    web::HttpRequest request;
    if (!prepare_engine_request(engine, query, max_results, request, error)) return {};
    web::HttpClientOptions validate_opts;
    validate_opts.allow_local_network = false;
    validate_opts.use_proxy = web_proxy_opted_in();
    const web::UrlValidation validation =
        web::validate_url_for_request(request.url, validate_opts);
    if (!validation.ok) {
        error = safe_url_validation_error(validation);
        return {};
    }
    if (engine.type == "html_scrape") {
        if (engine.result_selector.empty() || engine.title_selector.empty() ||
            engine.link_selector.empty()) {
            error = "html_scrape engine is missing required selectors";
            return {};
        }
    } else if (engine.type == "json_api") {
        if (engine.results_path.empty() || engine.title_path.empty() ||
            engine.link_path.empty()) {
            error = "json_api engine is missing required dot-paths";
            return {};
        }
    } else {
        error = "unsupported engine type: " + engine.type;
        return {};
    }

    const web::HttpResponse response =
        request_with_retry(request.method, request.url, request.body, request.headers);
    if (!response.ok) {
        error = with_system_proxy_hint(response.error, response.error_code,
                                       system_proxy_configured(), web_proxy_opted_in()) +
                " (" + response.error_code + ")";
        return {};
    }
    if (engine.type == "html_scrape" && engine.name == "ddg" && response.status == 202) {
        // DuckDuckGo answers bot-like traffic with 202 + an anomaly page.
        error = "DDG challenge page received (HTTP 202); parser matched nothing "
                "(DDG markup may have changed)";
        return {};
    }
    if (response.status < 200 || response.status >= 300) {
        error = format_str("HTTP %d from engine %s", response.status, engine.name.c_str());
        return {};
    }
    if (engine.type == "html_scrape") {
        const auto hits = parse_html_scrape_impl(
            response.body,
            {engine.result_selector, engine.title_selector, engine.link_selector,
             engine.snippet_selector},
            max_results, request.url);
        if (hits.empty() && engine.name == "ddg") {
            const std::string note = ddg_empty_page_message_impl(response.body);
            if (!note.empty()) error = note;
        }
        return hits;
    }

    const bool depth_ok = mcp::json_nesting_within(response.body, kMaxRemoteJsonDepth);
    const json parsed = depth_ok ? json::parse(response.body, nullptr, false)
                                 : json(json::value_t::discarded);
    if (parsed.is_discarded()) {
        error = depth_ok ? "invalid JSON response from engine " + engine.name
                         : "JSON response exceeds nesting cap from engine " + engine.name;
        return {};
    }
    return parse_json_api_results_impl(
        parsed, {engine.results_path, engine.title_path, engine.link_path, engine.snippet_path},
        max_results);
}

std::string resolve_exa_key() {
    if (const auto env = platform::getenv_utf8("EXA_API_KEY"); env && !env->empty()) return *env;
    if (const auto cred = platform::read_credential_exa_key(); cred && !cred->empty()) return *cred;
    return {};
}

mcp::ToolResult run_search(const json& args) {
    const std::string query = trim_copy(arg_string(args, "query"));
    if (query.empty()) return error_result("vz_web(search): 'query' is required");
    int max_results = arg_int(args, "max_results", 10);
    if (max_results < 1) max_results = 1;
    if (max_results > 10) max_results = 10;
    const std::string engine = to_lower(trim_copy(arg_string(args, "engine", "auto")));
    const settings::WebSettings& configured = settings::instance().web;

    const SearchPlanResult plan = run_search_plan(
        configured, engine, query, max_results,
        [&](const settings::WebEngine& selected, std::string& error) {
            return execute_engine(selected, query, max_results, error);
        });
    if (plan.unknown_engine) {
        std::string names = "auto";
        for (const auto& entry : configured.engines) {
            names += ", " + entry.name;
        }
        return error_result("vz_web(search): unknown engine '" + engine +
                            "' (configured: " + names + ")");
    }
    if (plan.all_failed) {
        std::string details;
        for (const auto& item : plan.errors) {
            if (!details.empty()) details += "; ";
            details += item;
        }
        return error_result("vz_web(search) failed: " + truncate_utf8(details, 6000));
    }
    return text_result(format_search_results(query, plan));
}

// ---------------------------------------------------------------------------
// fetch
// ---------------------------------------------------------------------------

bool looks_like_html(const std::string& body) {
    const std::size_t limit = std::min<std::size_t>(body.size(), 1024);
    const std::string head = to_lower(body.substr(0, limit));
    return head.find("<html") != std::string::npos ||
           head.find("<!doctype html") != std::string::npos ||
           head.find("<body") != std::string::npos ||
           head.find("<div") != std::string::npos || head.find("<p>") != std::string::npos;
}

mcp::ToolResult run_fetch(const json& args) {
    std::string url = trim_copy(arg_string(args, "url"));
    if (url.empty()) return error_result("vz_web(fetch): 'url' is required");
    std::string scheme;
    if (explicit_url_scheme(url, scheme)) {
        if (scheme != "http" && scheme != "https") {
            return error_result(format_str(
                "vz_web(fetch) blocked (bad_url): unsupported URL scheme '%s' (only http and "
                "https are allowed)",
                scheme.c_str()));
        }
    } else {
        url = "https://" + url;
    }
    int max_length = arg_int(args, "max_length", 50000);
    if (max_length < 256) max_length = 256;
    if (max_length > 2000000) max_length = 2000000;
    const std::size_t max_len = static_cast<std::size_t>(max_length);

    web::HttpClientOptions options;  // 5 MiB, local network denied
    const auto& configured = settings::instance().web;
    options.max_redirects = static_cast<int>(configured.max_redirects);
    options.timeout_ms = static_cast<int>(configured.timeout_ms);
    options.use_proxy = web_proxy_opted_in();
    web::HttpRequest request;
    request.method = "GET";
    request.url = url;
    request.headers.emplace_back(
        "Accept", "text/html,application/xhtml+xml,application/xml;q=0.9,text/plain;q=0.8,*/*;q=0.5");
    request.headers.emplace_back("Accept-Language", configured_accept_language());
    const web::HttpResponse response = web::http_request(request, options);
    if (!response.ok) {
        const std::string detail = with_system_proxy_hint(
            response.error, response.error_code, system_proxy_configured(), web_proxy_opted_in());
        if (response.blocked_by_ssrf) {
            return error_result(format_str("vz_web(fetch) blocked by SSRF defense (%s): %s",
                                           response.error_code.c_str(), detail.c_str()));
        }
        return error_result(format_str("vz_web(fetch) failed (%s): %s", response.error_code.c_str(),
                                       detail.c_str()));
    }
    if (response.status >= 400) {
        return error_result(format_str("vz_web(fetch) HTTP %d for %s", response.status,
                                       response.final_url.c_str()));
    }

    std::string md = "### Fetch: " + response.final_url + "\n";
    md += format_str("- Status: %d\n", response.status);
    if (!response.content_type.empty()) md += "- Content-Type: " + response.content_type + "\n";
    md += format_str("- Bytes: %zu\n", response.body.size());
    if (response.redirects > 0) {
        md += "- Redirects: " + std::to_string(response.redirects) + "\n";
    }
    md += "\n";

    const std::string content_type = to_lower(response.content_type);
    const bool is_json = content_type.find("application/json") != std::string::npos ||
                         content_type.find("+json") != std::string::npos;
    const bool is_html = content_type.find("text/html") != std::string::npos ||
                         content_type.find("application/xhtml") != std::string::npos ||
                         (content_type.empty() && looks_like_html(response.body));
    std::string body_md;
    if (is_json) {
        // String-aware pre-scan first: it rejects a hostile document before a
        // 20k-deep DOM exists at all (its recursive destructor can overflow
        // the stack just like dump()).
        const bool depth_ok = mcp::json_nesting_within(response.body, kMaxRemoteJsonDepth);
        const json parsed = depth_ok ? json::parse(response.body, nullptr, false)
                                     : json(json::value_t::discarded);
        if (parsed.is_discarded()) {
            if (!depth_ok) {
                body_md += format_str(
                    "- Remote JSON nesting exceeds the %zu-level display cap; body omitted.\n",
                    kMaxRemoteJsonDepth);
            } else {
                body_md += md_code_block("json", truncate_utf8(response.body, max_len)) + "\n";
            }
        } else if (!mcp::json_dom_depth_within(parsed, kMaxRemoteJsonDepth)) {
            // dump() recurses; a hostile remote document must not walk the
            // stack. Report the depth instead of formatting it.
            body_md += format_str(
                "- Remote JSON nesting exceeds the %zu-level display cap; body omitted.\n",
                kMaxRemoteJsonDepth);
        } else {
            std::string formatted;
            try {
                formatted = parsed.dump(2);
            } catch (const std::exception& e) {
                formatted = std::string("(JSON formatting failed: ") + e.what() + ")";
            }
            body_md += md_code_block("json", truncate_utf8(formatted, max_len)) + "\n";
        }
    } else if (is_html) {
        bool truncated = false;
        std::string markdown = web::html_to_markdown(response.body, max_len, &truncated);
        if (markdown.empty()) markdown = "(no readable text content extracted)";
        body_md += markdown + "\n";
        if (truncated) {
            body_md += "\n...[truncated at " + std::to_string(max_len) + " chars]\n";
        }
    } else {
        body_md += truncate_utf8(response.body, max_len) + "\n";
    }
    md += wrap_untrusted_content("web_fetch", body_md) + "\n";
    return text_result(md);
}

}  // namespace

std::vector<SearchHit> parse_html_scrape(const std::string& html, const HtmlSelectors& selectors,
                                         int max_results) {
    return parse_html_scrape_impl(html, selectors, max_results, {});
}

std::vector<SearchHit> parse_html_scrape_with_base(const std::string& html,
                                                   const HtmlSelectors& selectors, int max_results,
                                                   const std::string& base_url) {
    return parse_html_scrape_impl(html, selectors, max_results, base_url);
}

std::vector<SearchHit> parse_json_api_results(const mcp::json& document,
                                              const JsonApiPaths& paths, int max_results) {
    return parse_json_api_results_impl(document, paths, max_results);
}

bool prepare_json_api_request(const settings::WebEngine& engine, const std::string& query,
                              int max_results, web::HttpRequest& request, std::string& error) {
    return prepare_engine_request(engine, query, max_results, request, error);
}

bool validate_engine_url(const settings::WebEngine& engine, const std::string& query,
                         int max_results, std::string& error) {
    error.clear();
    std::string url;
    if (!expand_template(engine.url, query, max_results, true, url, error)) return false;
    web::HttpClientOptions validate_opts;
    validate_opts.allow_local_network = false;
    validate_opts.use_proxy = web_proxy_opted_in();
    const web::UrlValidation validation = web::validate_url_for_request(url, validate_opts);
    if (!validation.ok) {
        error = safe_url_validation_error(validation);
        return false;
    }
    return true;
}

SearchPlanResult run_search_plan(const settings::WebSettings& web, const std::string& engine,
                                 const std::string& query, int max_results,
                                 const SearchEngineExecutor& execute) {
    SearchPlanResult result;
    (void)query;
    (void)max_results;
    const std::string requested = to_lower(trim_copy(engine));
    const bool explicit_engine = !requested.empty() && requested != "auto";
    const auto find_engine = [&](std::string_view name) {
        const std::string folded = to_lower(std::string(name));
        return std::find_if(web.engines.begin(), web.engines.end(),
                            [&](const settings::WebEngine& entry) {
                                return to_lower(entry.name) == folded;
                            });
    };
    std::vector<std::string> order;
    if (!explicit_engine) {
        order = web.search_order;
        if (order.empty()) {
            for (const auto& entry : web.engines) order.push_back(entry.name);
        }
    } else {
        const auto found = find_engine(requested);
        if (found == web.engines.end()) {
            result.unknown_engine = true;
            return result;
        }
        order.push_back(found->name);
    }

    std::size_t attempted = 0;
    std::size_t failed = 0;
    std::string empty_engine;
    for (const auto& name : order) {
        const auto found = find_engine(name);
        if (found == web.engines.end()) {
            ++attempted;
            ++failed;
            result.errors.push_back("engine '" + name + "' is not configured");
            continue;
        }
        ++attempted;
        std::string error;
        auto hits = execute(*found, error);
        if (!error.empty()) {
            ++failed;
            result.errors.push_back(found->name + ": " + error);
            continue;
        }
        if (!hits.empty()) {
            result.engine = found->name;
            result.hits = std::move(hits);
            result.all_failed = false;
            return result;
        }
        if (empty_engine.empty()) empty_engine = found->name;
        if (!web.fallback_on_empty || explicit_engine) {
            result.engine = found->name;
            result.hits = std::move(hits);
            result.all_failed = false;
            return result;
        }
    }
    // No engine produced hits. If at least one engine answered cleanly with an
    // empty result set, that is a successful search that found nothing: name
    // it and keep the errors from the engines that actually failed before it.
    if (!empty_engine.empty()) {
        result.engine = empty_engine;
        result.all_failed = false;
        return result;
    }
    result.all_failed = attempted > 0 && failed == attempted;
    return result;
}

std::string format_search_results(const std::string& query, const SearchPlanResult& plan) {
    std::string md = "### Search Results: " + query + "\n";
    md += "- Engine: " + (plan.engine.empty() ? std::string("none") : plan.engine) + "\n";
    md += format_str("- Results: %zu\n\n", plan.hits.size());
    if (plan.hits.empty()) {
        md += "No results found.\n";
        return md;
    }
    const auto markdown_url = [](const std::string& url) {
        std::string out;
        out.reserve(url.size() + 16);
        for (const char c : url) {
            if (c == ')' || c == '(') {
                out += c == ')' ? "%29" : "%28";
            } else if (c == ' ') {
                out += "%20";
            } else if (c == '\n' || c == '\r') {
                out += "%0A";
            } else {
                out.push_back(c);
            }
        }
        return out;
    };
    std::string items;
    for (std::size_t i = 0; i < plan.hits.size(); ++i) {
        items += format_str("%zu. [%s](%s)\n", i + 1, one_line(plan.hits[i].title).c_str(),
                            markdown_url(plan.hits[i].url).c_str());
        items += "   - URL: " + plan.hits[i].url + "\n";
        items += "   - Summary: " + one_line(plan.hits[i].snippet) + "\n";
    }
    md += wrap_untrusted_content("web_search", items) + "\n";
    return md;
}

std::vector<SearchHit> parse_ddg_html(const std::string& html, int max_results) {
    // Delegate to the production scraper with the built-in DDG selectors; bare
    // anchors without the .result wrapper fall back to the anchor selector.
    static constexpr const char* kDdgBase = "https://html.duckduckgo.com/html/";
    auto hits = parse_html_scrape_impl(
        html, {".result", ".result__a", ".result__a", ".result__snippet"}, max_results, kDdgBase);
    if (hits.empty()) {
        hits = parse_html_scrape_impl(
            html, {".result__a", ".result__a", ".result__a", ".result__snippet"}, max_results,
            kDdgBase);
    }
    return hits;
}

std::string ddg_empty_page_message(const std::string& html) {
    return ddg_empty_page_message_impl(html);
}

std::string with_system_proxy_hint(const std::string& error, const std::string& error_code,
                                   bool proxy_configured, bool proxy_opted_in) {
    // Transport-neutral connect-failure marker: WinHTTP reports "WinHTTP error",
    // the libcurl backend reports "HTTP transport error".
    const bool transport_error = error.find("WinHTTP error") != std::string::npos ||
                                 error.find("HTTP transport error") != std::string::npos;
    if (proxy_configured && !proxy_opted_in && error_code == "connect" && transport_error) {
        return error + "; a system proxy is configured; VibeZoo uses direct connections for SSRF "
                      "protection — set VIBEZOO_WEB_PROXY=host:port to opt into proxy use";
    }
    return error;
}

mcp::ToolResult handle_web(const json& args, mcp::ServerContext& ctx) {
    (void)ctx;
    const std::string action = arg_string(args, "action");
    if (action == "search") return run_search(args);
    if (action == "fetch") return run_fetch(args);
    return error_result("vz_web: unknown action '" + action + "' (use search|fetch)");
}

namespace {

[[maybe_unused]] const bool kWebRegistered =
    mcp::ToolRegistry::instance().add("vz_web", &handle_web);

}  // namespace

}  // namespace vibezoo::tools
