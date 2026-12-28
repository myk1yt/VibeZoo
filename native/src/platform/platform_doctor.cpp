// VibeZoo native -- isolated loopback TCP probe used by `vibezoo doctor`.
// Winsock is initialized/cleaned up locally inside this TU so the stdio
// server never drags socket state around.
#include <cstdint>
#include <cstdio>

#ifdef _WIN32

#ifndef _WINSOCKAPI_
#define _WINSOCKAPI_
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

namespace vibezoo::platform {

bool probe_loopback_port(const char* host, std::uint16_t port, int timeout_ms) {
    WSADATA wsa{};
    if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;

    bool listening = false;
    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%u", static_cast<unsigned>(port));

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* info = nullptr;
    if (::getaddrinfo(host, port_str, &hints, &info) == 0 && info != nullptr) {
        SOCKET s = ::socket(info->ai_family, info->ai_socktype, info->ai_protocol);
        if (s != INVALID_SOCKET) {
            // non-blocking connect + select so the probe never stalls the doctor
            u_long nonblocking = 1;
            ::ioctlsocket(s, FIONBIO, &nonblocking);
            const int rc = ::connect(s, info->ai_addr, static_cast<int>(info->ai_addrlen));
            if (rc == 0) {
                listening = true;  // immediate connect
            } else if (::WSAGetLastError() == WSAEWOULDBLOCK) {
                fd_set wfds;
                FD_ZERO(&wfds);
                FD_SET(s, &wfds);
                timeval tv{};
                tv.tv_sec = timeout_ms / 1000;
                tv.tv_usec = (timeout_ms % 1000) * 1000;
                if (::select(0, nullptr, &wfds, nullptr, &tv) > 0) {
                    int err = 0;
                    int err_len = sizeof(err);
                    if (::getsockopt(s, SOL_SOCKET, SO_ERROR,
                                     reinterpret_cast<char*>(&err), &err_len) == 0 &&
                        err == 0) {
                        listening = true;
                    }
                }
            }
            ::closesocket(s);
        }
        ::freeaddrinfo(info);
    }

    ::WSACleanup();
    return listening;
}

}  // namespace vibezoo::platform

#else  // POSIX

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdio>

namespace vibezoo::platform {

bool probe_loopback_port(const char* host, std::uint16_t port, int timeout_ms) {
    bool listening = false;
    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%u", static_cast<unsigned>(port));

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* info = nullptr;
    if (::getaddrinfo(host, port_str, &hints, &info) == 0 && info != nullptr) {
        const int fd = ::socket(info->ai_family, info->ai_socktype, info->ai_protocol);
        if (fd >= 0) {
            const int flags = ::fcntl(fd, F_GETFL, 0);
            ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
            const int rc = ::connect(fd, info->ai_addr, info->ai_addrlen);
            if (rc == 0) {
                listening = true;
            } else {
                fd_set wfds;
                FD_ZERO(&wfds);
                FD_SET(fd, &wfds);
                timeval tv{};
                tv.tv_sec = timeout_ms / 1000;
                tv.tv_usec = (timeout_ms % 1000) * 1000;
                if (::select(fd + 1, nullptr, &wfds, nullptr, &tv) > 0) {
                    int err = 0;
                    socklen_t err_len = sizeof(err);
                    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &err_len) == 0 && err == 0) {
                        listening = true;
                    }
                }
            }
            ::close(fd);
        }
        ::freeaddrinfo(info);
    }
    return listening;
}

}  // namespace vibezoo::platform

#endif
