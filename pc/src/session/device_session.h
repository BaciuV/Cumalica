// DeviceSession — owns one phone connection: handshake, receive loop, keepalive,
// camera switching. This is the central piece of the communication architecture.
#pragma once
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "../net/tcp_client.h"
#include "../protocol/messages.h"
#include "../video/video_sink.h"

namespace cumalica {

enum class SessionState { Idle, Connecting, Handshaking, Streaming, Disconnected };

// Callbacks fire on the session's internal receive thread. Keep handlers short;
// marshal to the UI thread as needed. All are optional.
struct SessionCallbacks {
    std::function<void(const HelloAck&)> on_ready;             // handshake complete
    std::function<void(const std::vector<CameraInfo>&)> on_camera_list;
    std::function<void(const Status&)> on_status;              // SET_* result / state
    std::function<void(const ErrorMsg&)> on_error;
    std::function<void(SessionState)> on_state;
    std::function<void()> on_disconnect;
};

class DeviceSession {
public:
    DeviceSession();
    ~DeviceSession();
    DeviceSession(const DeviceSession&) = delete;
    DeviceSession& operator=(const DeviceSession&) = delete;

    void set_callbacks(SessionCallbacks cb) { cb_ = std::move(cb); }

    // Encoded video is forwarded here (decoder lives behind the sink). May be null.
    void set_video_sink(IVideoSink* sink) { sink_ = sink; }

    // The stream parameters advertised to the phone in HELLO.
    void set_desired(const StreamParams& p) { desired_ = p; }

    // Connects and performs the handshake. Spawns receive + keepalive threads.
    // `host`/`port` per docs/PROTOCOL.md §1. Returns true once HELLO_ACK arrives.
    bool start(const std::string& host, uint16_t port);

    void stop();

    // ---- control commands (thread-safe, fire-and-forget over the socket) ----
    bool switch_camera(const std::string& camera_id);
    bool set_params(const SetParams& p);

    // ---- snapshot accessors ----
    SessionState state() const { return state_.load(); }
    std::vector<CameraInfo> cameras() const;
    std::string active_camera() const;
    StreamParams stream_params() const;

private:
    void receive_loop();
    void keepalive_loop();
    void set_state(SessionState s);
    void handle_frame(const Frame& f);

    TcpClient conn_;
    SessionCallbacks cb_;
    IVideoSink* sink_ = nullptr;
    StreamParams desired_;

    std::atomic<SessionState> state_{SessionState::Idle};
    std::thread rx_thread_;
    std::thread ka_thread_;
    std::atomic<bool> running_{false};
    std::atomic<uint32_t> seq_{0};
    std::atomic<uint32_t> pongs_missed_{0};

    mutable std::mutex state_mtx_;
    std::vector<CameraInfo> cameras_;
    std::string active_camera_;
    StreamParams stream_;
};

} // namespace cumalica
