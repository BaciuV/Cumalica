#include "device_session.h"
#include <chrono>
#include <condition_variable>
#include "../common/json.h"
#include "../common/log.h"

namespace cumalica {

namespace {
// Coordinates start() blocking until HELLO_ACK (or failure) arrives on the rx thread.
struct Handshake {
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    bool ok = false;
};
Handshake* g_handshake = nullptr;   // valid only during start()
}

DeviceSession::DeviceSession() = default;

DeviceSession::~DeviceSession() { stop(); }

void DeviceSession::set_state(SessionState s) {
    state_.store(s);
    if (cb_.on_state) cb_.on_state(s);
}

bool DeviceSession::start(const std::string& host, uint16_t port) {
    stop();
    running_ = true;
    set_state(SessionState::Connecting);

    if (!conn_.connect(host, port)) {
        set_state(SessionState::Disconnected);
        running_ = false;
        return false;
    }

    set_state(SessionState::Handshaking);

    Handshake hs;
    g_handshake = &hs;

    rx_thread_ = std::thread([this] { receive_loop(); });

    // Send HELLO.
    Hello hello;
    hello.desired = desired_;
    conn_.send_frame(MsgType::Hello, 0, ++seq_, json_payload(hello.to_json()));

    // Wait for HELLO_ACK (or failure) up to 5 s.
    bool ok;
    {
        std::unique_lock<std::mutex> lk(hs.m);
        hs.cv.wait_for(lk, std::chrono::seconds(5), [&] { return hs.done; });
        ok = hs.done && hs.ok;
    }
    g_handshake = nullptr;

    if (!ok) {
        LOGE("session", "handshake failed/timed out");
        stop();
        return false;
    }

    pongs_missed_ = 0;
    ka_thread_ = std::thread([this] { keepalive_loop(); });
    return true;
}

void DeviceSession::stop() {
    bool was_running = running_.exchange(false);
    conn_.close();
    if (rx_thread_.joinable() && rx_thread_.get_id() != std::this_thread::get_id())
        rx_thread_.join();
    if (ka_thread_.joinable() && ka_thread_.get_id() != std::this_thread::get_id())
        ka_thread_.join();
    if (was_running) {
        set_state(SessionState::Disconnected);
        if (cb_.on_disconnect) cb_.on_disconnect();
    }
}

void DeviceSession::receive_loop() {
    Frame f;
    while (running_) {
        if (!conn_.read_frame(f)) break;
        try {
            handle_frame(f);
        } catch (const std::exception& e) {
            LOGW("session", "frame handling error: %s", e.what());
        }
    }
    running_ = false;
    if (sink_) sink_->on_video_stopped();
    set_state(SessionState::Disconnected);
    if (cb_.on_disconnect) cb_.on_disconnect();
}

void DeviceSession::handle_frame(const Frame& f) {
    auto parse_json = [&]() {
        std::string s(f.payload.begin(), f.payload.end());
        return json::Value::parse(s);
    };

    switch (f.header.type) {
        case MsgType::HelloAck: {
            HelloAck ack = HelloAck::from_json(parse_json());
            {
                std::lock_guard<std::mutex> lk(state_mtx_);
                cameras_ = ack.cameras;
                active_camera_ = ack.active_camera;
                stream_ = ack.stream;
            }
            set_state(SessionState::Streaming);
            if (cb_.on_ready) cb_.on_ready(ack);
            if (cb_.on_camera_list) cb_.on_camera_list(ack.cameras);
            if (g_handshake) {
                std::lock_guard<std::mutex> lk(g_handshake->m);
                g_handshake->done = true;
                g_handshake->ok = true;
                g_handshake->cv.notify_all();
            }
            break;
        }
        case MsgType::CameraList: {
            std::vector<CameraInfo> list;
            for (const auto& c : parse_json()["cameras"].as_array())
                list.push_back(CameraInfo::from_json(c));
            {
                std::lock_guard<std::mutex> lk(state_mtx_);
                cameras_ = list;
            }
            if (cb_.on_camera_list) cb_.on_camera_list(list);
            break;
        }
        case MsgType::Status: {
            Status st = Status::from_json(parse_json());
            {
                std::lock_guard<std::mutex> lk(state_mtx_);
                if (!st.active_camera.empty()) active_camera_ = st.active_camera;
                if (st.stream) stream_ = *st.stream;
            }
            if (cb_.on_status) cb_.on_status(st);
            break;
        }
        case MsgType::Error: {
            ErrorMsg e = ErrorMsg::from_json(parse_json());
            LOGW("session", "phone error [%s]: %s", e.code.c_str(), e.message.c_str());
            if (cb_.on_error) cb_.on_error(e);
            if (e.fatal) running_ = false;
            break;
        }
        case MsgType::Ping:
            conn_.send_frame(MsgType::Pong, 0, f.header.stamp, {});
            break;
        case MsgType::Pong:
            pongs_missed_ = 0;
            break;
        case MsgType::Bye:
            LOGI("session", "phone sent BYE");
            running_ = false;
            break;
        case MsgType::VideoConfig: {
            VideoConfig cfg = VideoConfig::from_json(parse_json());
            {
                std::lock_guard<std::mutex> lk(state_mtx_);
                stream_.width = cfg.width;
                stream_.height = cfg.height;
                stream_.fps = cfg.fps;
                if (!cfg.camera_id.empty()) active_camera_ = cfg.camera_id;
            }
            if (sink_) sink_->on_video_config(cfg);
            break;
        }
        case MsgType::VideoFrame:
            if (sink_)
                sink_->on_encoded_frame(f.payload, f.header.stamp, f.header.keyframe());
            break;
        default:
            LOGD("session", "ignoring unknown msg type 0x%02x",
                 unsigned(f.header.type));
            break;
    }
}

void DeviceSession::keepalive_loop() {
    using namespace std::chrono;
    auto next = steady_clock::now();
    while (running_) {
        next += seconds(5);
        std::this_thread::sleep_until(next);
        if (!running_) break;

        if (pongs_missed_.fetch_add(1) >= 3) {
            LOGW("session", "keepalive: phone unresponsive, dropping link");
            running_ = false;
            conn_.close();
            break;
        }
        conn_.send_frame(MsgType::Ping, 0, ++seq_, {});
    }
}

bool DeviceSession::switch_camera(const std::string& camera_id) {
    if (state_ != SessionState::Streaming) return false;
    SetCamera msg{camera_id};
    LOGI("session", "requesting camera switch -> %s", camera_id.c_str());
    return conn_.send_frame(MsgType::SetCamera, 0, ++seq_, json_payload(msg.to_json()));
}

bool DeviceSession::set_params(const SetParams& p) {
    if (state_ != SessionState::Streaming) return false;
    return conn_.send_frame(MsgType::SetParams, 0, ++seq_, json_payload(p.to_json()));
}

std::vector<CameraInfo> DeviceSession::cameras() const {
    std::lock_guard<std::mutex> lk(state_mtx_);
    return cameras_;
}

std::string DeviceSession::active_camera() const {
    std::lock_guard<std::mutex> lk(state_mtx_);
    return active_camera_;
}

StreamParams DeviceSession::stream_params() const {
    std::lock_guard<std::mutex> lk(state_mtx_);
    return stream_;
}

} // namespace cumalica
