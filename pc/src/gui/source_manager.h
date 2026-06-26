// Manages multiple connected phones ("sources"). Every source decodes continuously
// (instant switching), but only the ACTIVE source's frames are forwarded to the shared
// FrameRouter (preview + virtual camera). A per-phone global hotkey selects the active
// source; the assignment is remembered per device_id across restarts (see HotkeyStore).
#pragma once
#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include <windows.h>

#include "../output/frame_router.h"
#include "../session/device_session.h"
#include "../video/h264_decoder.h"
#include "clip_source.h"

namespace cumalica {

// Sits between a source's decoder and the shared router: forwards decoded frames only
// while this source is the active one. Inactive sources keep decoding (so switching is
// instant) but their frames are dropped here.
class SourceGate : public IFrameConsumer {
public:
    SourceGate(FrameRouter* router, std::atomic<bool>* active)
        : router_(router), active_(active) {}
    void on_decoded_frame(const DecodedFrame& f) override {
        if (active_->load(std::memory_order_relaxed)) router_->on_decoded_frame(f);
    }
private:
    FrameRouter* router_;
    std::atomic<bool>* active_;
};

// One connected phone: its session, decoder, gate, identity and assigned hotkey.
struct PhoneSource {
    std::unique_ptr<DeviceSession> session;
    std::unique_ptr<H264Decoder> decoder;
    std::unique_ptr<SourceGate> gate;
    std::atomic<bool> active{false};

    std::string device_id;      // stable id from HELLO_ACK (may be empty on old phones)
    std::string name;           // friendly label for the UI
    std::string host;           // address it connected to (127.0.0.1 for USB)
    int port = 4747;            // local port (distinct per USB device)
    bool usb = false;
    std::string serial;         // adb serial (USB only), for per-device forwarding

    // Assigned global hotkey (0 = none). hk_id is the RegisterHotKey id.
    UINT hk_mods = 0;
    UINT hk_vk = 0;
    int hk_id = 0;

    // Per-source connection lifecycle (each phone reconnects independently).
    int ui_id = 0;              // token to identify this source in window messages
    bool want_connected = false;
    bool connecting = false;
    bool connected = false;     // handshake completed
    unsigned long long retry_at = 0;
    int battery = -1;           // 0..100 (-1 unknown), updated by periodic STATUS
    bool charging = false;

    // Placeholder source: a still image, animated GIF, or video shown like a phone. No
    // session/decoder — frames are rendered PC-side (zoom/pan as a crop; mirror/rotate/
    // adjust via the router). Static images use photo_bgra; GIFs/videos use `clip`.
    bool is_photo = false;      // any PC-side source (still photo, gif/video clip, or PC camera)
    bool is_camera = false;     // a physical PC webcam/capture device (clip in device mode)
    Bytes photo_bgra;           // static image, BGRA, photo_w x photo_h
    int photo_w = 0, photo_h = 0;
    std::wstring media_path;    // photo/clip file path, or camera symbolic link (for restore)
    std::unique_ptr<ClipSource> clip;   // animated gif/video or live camera, null for stills

    // Per-phone settings, restored into the UI when this phone becomes active.
    struct Settings {
        bool torch = false;
        bool af_continuous = true;
        double zoom = 1.0, pan_x = 0.5, pan_y = 0.5;
        int focus = 0;              // manual focus slider 0..100
        int rotation = 0;           // PC-side (router)
        bool mirror = false;        // PC-side
        int brightness = 0, contrast = 100, saturation = 100;   // PC-side (router)
        bool jitter_on = false; int jitter_ms = 120;            // this source's decoder
    } settings;

    std::thread connect_thread;

    ~PhoneSource() { if (connect_thread.joinable()) connect_thread.join(); }
};

} // namespace cumalica
