// VibeZoo native -- POSIX transport stub for the HTTP client (WinHTTP is the
// only backend in this build; libcurl lands with a later platform track).
#include "web/http_client.hpp"

#if !defined(_WIN32)

namespace vibezoo::web {

HttpResponse perform_http_once(const HttpRequest&, const HttpClientOptions&,
                               const ParsedUrl& parsed) {
    HttpResponse response;
    response.error_code = "unsupported";
    response.error = "HTTP transport is not implemented on this platform build (target: " +
                     parsed.scheme + "://" + parsed.host + ")";
    return response;
}

}  // namespace vibezoo::web

#endif  // !_WIN32
