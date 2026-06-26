#include "tcp_client.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <cstring>
#include "../common/log.h"

#pragma comment(lib, "Ws2_32.lib")

namespace cumalica {

WinsockGuard::WinsockGuard() {
    WSADATA wsa;
    ok_ = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    if (!ok_) LOGE("net", "WSAStartup failed: %d", WSAGetLastError());
}

WinsockGuard::~WinsockGuard() {
    if (ok_) WSACleanup();
}

TcpClient::~TcpClient() { close(); }

bool TcpClient::connect(const std::string& host, uint16_t port, int timeout_ms) {
    close();
    closing_ = false;

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    char port_str[16];
    std::snprintf(port_str, sizeof(port_str), "%u", port);

    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), port_str, &hints, &res) != 0 || !res) {
        LOGE("net", "getaddrinfo(%s) failed: %d", host.c_str(), WSAGetLastError());
        return false;
    }

    SOCKET s = INVALID_SOCKET;
    for (addrinfo* ai = res; ai; ai = ai->ai_next) {
        s = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == INVALID_SOCKET) continue;

        // Connect with a timeout via non-blocking + select.
        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);
        int rc = ::connect(s, ai->ai_addr, int(ai->ai_addrlen));
        if (rc == 0) {
            // immediate success
        } else if (WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(s, &wfds);
            timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
            if (select(0, nullptr, &wfds, nullptr, &tv) <= 0) {
                closesocket(s);
                s = INVALID_SOCKET;
                continue;
            }
            int err = 0; int len = sizeof(err);
            getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len);
            if (err != 0) { closesocket(s); s = INVALID_SOCKET; continue; }
        } else {
            closesocket(s);
            s = INVALID_SOCKET;
            continue;
        }

        // Back to blocking mode for normal I/O.
        nb = 0;
        ioctlsocket(s, FIONBIO, &nb);
        break;
    }
    freeaddrinfo(res);

    if (s == INVALID_SOCKET) {
        LOGE("net", "connect to %s:%u failed", host.c_str(), port);
        return false;
    }

    // Low-latency: disable Nagle so small control frames go out immediately.
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
    // Roomy receive buffer so the kernel absorbs Wi-Fi jitter (bursty arrival) and the
    // rx thread gets a steady flow — smooths stutter without adding app-level latency.
    int rcvbuf = 1 << 20;   // 1 MiB
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcvbuf), sizeof(rcvbuf));

    sock_ = uintptr_t(s);
    LOGI("net", "connected to %s:%u", host.c_str(), port);
    return true;
}

void TcpClient::close() {
    closing_ = true;
    if (sock_ != kInvalid) {
        shutdown(SOCKET(sock_), SD_BOTH);
        closesocket(SOCKET(sock_));
        sock_ = kInvalid;
    }
}

bool TcpClient::send_all(const uint8_t* buf, size_t n) {
    size_t sent = 0;
    while (sent < n) {
        int r = ::send(SOCKET(sock_), reinterpret_cast<const char*>(buf + sent),
                       int(n - sent), 0);
        if (r == SOCKET_ERROR || r == 0) {
            if (!closing_) LOGW("net", "send failed: %d", WSAGetLastError());
            return false;
        }
        sent += size_t(r);
    }
    return true;
}

bool TcpClient::send_frame(MsgType type, uint8_t flags, uint32_t stamp, const Bytes& payload) {
    if (sock_ == kInvalid) return false;
    Bytes encoded = encode_frame(type, flags, stamp, payload);
    std::lock_guard<std::mutex> lk(send_mtx_);
    return send_all(encoded.data(), encoded.size());
}

bool TcpClient::read_exact(uint8_t* buf, size_t n) {
    size_t got = 0;
    while (got < n) {
        int r = ::recv(SOCKET(sock_), reinterpret_cast<char*>(buf + got), int(n - got), 0);
        if (r == 0) return false;                 // peer closed
        if (r == SOCKET_ERROR) {
            if (!closing_) LOGW("net", "recv failed: %d", WSAGetLastError());
            return false;
        }
        got += size_t(r);
    }
    return true;
}

bool TcpClient::read_frame(Frame& out) {
    if (sock_ == kInvalid) return false;

    // Resync on magic: read bytes until we see 'P''C'.
    uint8_t b0 = 0, b1 = 0;
    if (!read_exact(&b0, 1)) return false;
    while (true) {
        if (b0 == kMagic0) {
            if (!read_exact(&b1, 1)) return false;
            if (b1 == kMagic1) break;
            b0 = b1;            // shift and keep scanning
            continue;
        }
        if (!read_exact(&b0, 1)) return false;
    }

    uint8_t rest[kHeaderSize - 2];
    if (!read_exact(rest, sizeof(rest))) return false;

    ByteReader r(rest, sizeof(rest));
    out.header.type = static_cast<MsgType>(r.u8());
    out.header.flags = r.u8();
    out.header.payload_len = r.u32();
    out.header.stamp = r.u32();

    if (out.header.payload_len > kMaxPayload) {
        LOGE("net", "payload too large: %u", out.header.payload_len);
        return false;
    }

    out.payload.resize(out.header.payload_len);
    if (out.header.payload_len > 0 && !read_exact(out.payload.data(), out.header.payload_len))
        return false;

    return true;
}

} // namespace cumalica
