// Blocking TCP client over Winsock, plus a framed reader/writer.
#pragma once
#include <atomic>
#include <mutex>
#include <string>
#include "frame.h"

namespace cumalica {

// One-time process-wide Winsock startup/cleanup (RAII).
class WinsockGuard {
public:
    WinsockGuard();
    ~WinsockGuard();
    WinsockGuard(const WinsockGuard&) = delete;
    WinsockGuard& operator=(const WinsockGuard&) = delete;
    bool ok() const { return ok_; }
private:
    bool ok_ = false;
};

// Blocking client socket. Sends are mutex-guarded so the control and video paths
// can both write the same connection safely. Reads happen on one thread only.
class TcpClient {
public:
    TcpClient() = default;
    ~TcpClient();
    TcpClient(const TcpClient&) = delete;
    TcpClient& operator=(const TcpClient&) = delete;

    // Connects to host:port. host may be a hostname or dotted IP. Returns false on failure.
    bool connect(const std::string& host, uint16_t port, int timeout_ms = 5000);

    // Sends an entire encoded frame. Thread-safe. Returns false on error/closed.
    bool send_frame(MsgType type, uint8_t flags, uint32_t stamp, const Bytes& payload);

    // Reads exactly one frame (blocking). Returns false on EOF/error.
    // Resynchronizes on the magic bytes if the stream is misaligned.
    bool read_frame(Frame& out);

    void close();
    bool is_open() const { return sock_ != kInvalid; }

private:
    bool read_exact(uint8_t* buf, size_t n);
    bool send_all(const uint8_t* buf, size_t n);

    // Underlying type is SOCKET (uintptr_t) but we avoid including winsock here.
    static constexpr uintptr_t kInvalid = ~uintptr_t(0);
    uintptr_t sock_ = kInvalid;
    std::mutex send_mtx_;
    std::atomic<bool> closing_{false};
};

} // namespace cumalica
