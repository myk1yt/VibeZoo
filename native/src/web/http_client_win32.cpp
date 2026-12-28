// VibeZoo native -- WinHTTP transport for the SSRF-hardened client (blueprint §5.5).
#ifdef _WIN32

#include <cstring>
#include <string>
#include <vector>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <schannel.h>
#include <winhttp.h>

#include "platform/platform.hpp"
#include "web/http_client.hpp"

namespace vibezoo::web {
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
    return false;
}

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

}  // namespace

HttpResponse perform_http_once(const HttpRequest& request, const HttpClientOptions& options,
                               const ParsedUrl& parsed) {
    HttpResponse response;
    const std::wstring user_agent = platform::utf8_to_utf16(kHttpClientUserAgent);
    // SSRF defense: the TCP peer must remain the target for the rebinding
    // check. VIBEZOO_WEB_PROXY explicitly opts into AUTOMATIC_PROXY and its
    // peer check is skipped for that session; the default stays direct.
    const DWORD access_type = (options.allow_local_network || options.use_proxy)
                                  ? WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
                                  : WINHTTP_ACCESS_TYPE_NO_PROXY;
    InternetHandle session(::WinHttpOpen(user_agent.c_str(), access_type,
                                         WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session.valid()) {
        response.error = win_error("WinHttpOpen", ::GetLastError());
        response.error_code = "connect";
        return response;
    }
    {
        DWORD decompression = WINHTTP_DECOMPRESSION_FLAG_ALL;
        ::WinHttpSetOption(session.handle, WINHTTP_OPTION_DECOMPRESSION, &decompression,
                           sizeof(decompression));
    }
    const int timeout = options.timeout_ms > 0 ? options.timeout_ms : 15000;
    ::WinHttpSetTimeouts(session.handle, timeout, timeout, timeout, timeout);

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
    InternetHandle handle(::WinHttpOpenRequest(connection.handle, method.c_str(), target.c_str(),
                                               nullptr, WINHTTP_NO_REFERER,
                                               WINHTTP_DEFAULT_ACCEPT_TYPES, flags));
    if (!handle.valid()) {
        response.error = win_error("WinHttpOpenRequest", ::GetLastError());
        response.error_code = "connect";
        return response;
    }
    {
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        ::WinHttpSetOption(handle.handle, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
    }
    std::wstring header_block;
    for (const auto& kv : request.headers) {
        header_block += platform::utf8_to_utf16(kv.first);
        header_block += L": ";
        header_block += platform::utf8_to_utf16(kv.second);
        header_block += L"\r\n";
    }
    if (!header_block.empty()) {
        ::WinHttpAddRequestHeaders(handle.handle, header_block.c_str(), static_cast<DWORD>(-1),
                                   WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }

    const DWORD body_len = static_cast<DWORD>(request.body.size());
    LPVOID optional = request.body.empty() ? WINHTTP_NO_REQUEST_DATA
                                            : const_cast<char*>(request.body.data());
    if (::WinHttpSendRequest(handle.handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0, optional, body_len,
                             body_len, 0) == 0) {
        const DWORD err = ::GetLastError();
        response.error_code = err == ERROR_WINHTTP_TIMEOUT ? "timeout" : "send";
        response.error = win_error("WinHttpSendRequest", err);
        return response;
    }
    if (::WinHttpReceiveResponse(handle.handle, nullptr) == 0) {
        const DWORD err = ::GetLastError();
        if (err == ERROR_WINHTTP_TIMEOUT) response.error_code = "timeout";
        else if (err == ERROR_WINHTTP_CANNOT_CONNECT) response.error_code = "connect";
        else response.error_code = "receive";
        response.error = win_error("WinHttpReceiveResponse", err);
        return response;
    }

    if (!options.allow_local_network && !options.use_proxy) {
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
    const bool redirect_status = response.status >= 300 && response.status < 400;
    if (redirect_status) {
        response.location = query_header(handle.handle, WINHTTP_QUERY_LOCATION);
        response.ok = true;
        return response;
    }

    std::string body;
    body.reserve(65536);
    char buffer[65536];
    while (true) {
        DWORD available = 0;
        if (::WinHttpQueryDataAvailable(handle.handle, &available) == 0) {
            if (body.empty()) {
                response.error_code = "receive";
                response.error = win_error("WinHttpQueryDataAvailable", ::GetLastError());
                return response;
            }
            break;
        }
        if (available == 0) break;
        const DWORD to_read = available < sizeof(buffer) ? available : static_cast<DWORD>(sizeof(buffer));
        DWORD got = 0;
        if (::WinHttpReadData(handle.handle, buffer, to_read, &got) == 0 || got == 0) break;
        if (body.size() + static_cast<std::size_t>(got) > options.max_bytes) {
            response.error_code = "too_large";
            response.error = "response body exceeds the " + std::to_string(options.max_bytes) +
                             " byte download cap";
            return response;
        }
        body.append(buffer, got);
    }
    response.body = std::move(body);
    response.ok = true;
    return response;
}

}  // namespace vibezoo::web

#endif  // _WIN32
