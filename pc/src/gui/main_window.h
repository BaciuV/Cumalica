// The main application window: connection bar, live video preview, lens switcher
// (wide/main/macro), and camera control buttons (flashlight, autofocus, zoom).
#pragma once
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <windows.h>

#include "../net/discovery.h"
#include "../output/frame_router.h"
#include "../output/preview_window.h"
#include "../output/virtual_camera.h"
#include "../session/device_session.h"
#include "../video/h264_decoder.h"
#include "source_manager.h"
#include "hotkey_store.h"

namespace cumalica {

class MainWindow {
public:
    MainWindow();
    ~MainWindow();

    bool create(HINSTANCE hinst, int show);
    int run();                       // standard message loop

private:
    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp);

    void build_controls();
    void layout();
    void on_connect_clicked();       // "Add phone"
    void on_camera_changed();
    void on_quality_changed();
    StreamParams desired_from_ui() const;
    void on_command(int id);
    void refresh_cameras();
    void set_connected_ui(bool connected);
    void update_status();
    void update_image_label();
    void on_discover_clicked();

    HWND hwnd_ = nullptr;
    HINSTANCE hinst_ = nullptr;

    // Child controls.
    HWND host_edit_ = nullptr, port_edit_ = nullptr, usb_check_ = nullptr,
         connect_btn_ = nullptr, camera_combo_ = nullptr, status_bar_ = nullptr,
         torch_btn_ = nullptr, af_btn_ = nullptr, zoom_in_btn_ = nullptr,
         zoom_out_btn_ = nullptr, rotate_btn_ = nullptr,
         mirror_btn_ = nullptr, vcam_label_ = nullptr,
         host_label_ = nullptr, port_label_ = nullptr, cam_label_ = nullptr,
         res_combo_ = nullptr, res_label_ = nullptr,
         bright_dn_btn_ = nullptr, bright_up_btn_ = nullptr,
         contrast_dn_btn_ = nullptr, contrast_up_btn_ = nullptr,
         sat_dn_btn_ = nullptr, sat_up_btn_ = nullptr,
         img_reset_btn_ = nullptr, img_label_ = nullptr,
         discover_btn_ = nullptr, jitter_check_ = nullptr,
         focus_slider_ = nullptr, focus_label_ = nullptr,
         jitter_slider_ = nullptr, jitter_label_ = nullptr,
         phones_combo_ = nullptr, phones_label_ = nullptr,
         remove_btn_ = nullptr, hotkey_btn_ = nullptr, scrcpy_btn_ = nullptr,
         add_photo_btn_ = nullptr, mirror_hk_btn_ = nullptr, rotate_hk_btn_ = nullptr,
         fx_clear_btn_ = nullptr, add_camera_btn_ = nullptr, hk_toggle_btn_ = nullptr;
    bool hotkeys_enabled_ = true;        // master on/off for all global hotkeys
    bool restoring_ = false;             // suppress session saves while restoring at startup
    HFONT font_ = nullptr;
    ULONG_PTR gdiplus_token_ = 0;        // GDI+ (for loading photo files)

    FrameRouter router_;            // active source -> (mirror) -> preview + virtual cam
    PreviewWindow preview_;
    VirtualCamera vcam_;

    // Multiple connected phones; only the active one feeds the router. See source_manager.h.
    std::vector<std::unique_ptr<PhoneSource>> sources_;
    int active_ = -1;               // index into sources_ (-1 = none)
    int next_ui_id_ = 1;            // monotonic token to identify sources in messages
    HotkeyStore hkstore_;

    // Helpers operating on the active phone.
    PhoneSource* active_src() { return (active_ >= 0 && active_ < (int)sources_.size())
                                       ? sources_[active_].get() : nullptr; }
    DeviceSession* asess() { auto* s = active_src(); return s ? s->session.get() : nullptr; }
    int index_of_ui_id(int ui_id) const;
    void add_source(const std::string& host, int port, bool usb, const std::string& serial);
    void add_photo();                      // pick an image/gif/video file -> add as a source
    void add_media_path(const std::wstring& path);  // add a media file by path (also for restore)
    void add_camera_menu();                // popup of PC cameras -> add the chosen one
    void add_camera(const std::wstring& symlink, const std::wstring& name);
    void save_session();                   // persist the current sources + settings to disk
    void restore_session();                // recreate the saved setup on startup
    void render_active_photo();            // push the active photo (zoom/pan crop) to the router
    void render_active_clip();             // re-push the clip's last frame (instant transform)
    void refresh_active_output();          // re-render if the active source is a photo/clip
    // Push a live clip/camera frame to the router. At zoom 1 (no pan) it forwards the frame
    // as-is (cheap) instead of a full bilinear rescale, so the camera keeps up in real time.
    void push_pc_frame(PhoneSource* ps, const uint8_t* bgra, int w, int h);
    void start_source(PhoneSource* ps);
    void set_active(int index);
    void refresh_phone_list();
    void remove_source(int index);
    void assign_hotkey(int index, UINT mods, UINT vk);
    void register_all_hotkeys();
    void on_set_hotkey_clicked();

    std::thread discover_thread_;
    std::mutex discovered_mtx_;
    std::vector<DiscoveredPhone> discovered_;
    std::vector<std::string> combo_ids_;   // camera ids parallel to combo items
    bool capturing_hotkey_ = false;        // waiting for the user to press a combo
    int hotkey_target_ = -1;               // which phone we're (re)assigning a hotkey to
    int hk_capture_kind_ = 0;              // 0 = source switch, 1 = mirror fx, 2 = rotate fx
    void suspend_hotkeys();                // unregister all (during capture) without losing them

    // Global mirror/rotate hotkeys — toggle the active source's mirror/rotation (work for
    // whichever source is live). Persisted in config.ini under __fx_mirror__/__fx_rotate__.
    UINT mfx_mods_ = 0, mfx_vk_ = 0; int mfx_id_ = 0;   // mirror hotkey
    UINT rfx_mods_ = 0, rfx_vk_ = 0; int rfx_id_ = 0;   // rotate hotkey
    void toggle_mirror();
    void cycle_rotate();
    void assign_mirror_hotkey(UINT mods, UINT vk);
    void assign_rotate_hotkey(UINT mods, UINT vk);
    void clear_fx_hotkeys();
    void update_fx_hotkey_labels();
    void load_fx_hotkeys();

    // Global hotkeys use a low-level keyboard hook (pass-through): it observes the key,
    // fires the action, and lets the key continue to other apps (so e.g. W still works in
    // a game). A snapshot table (mutex-guarded) lets the hook thread match without touching
    // sources_ directly. kind: 0 = switch to source ui_id, 1 = mirror, 2 = rotate.
    struct HkBind { UINT mods; UINT vk; int kind; int ui_id; };
    std::mutex hk_mutex_;
    std::vector<HkBind> hk_table_;
    std::thread hook_thread_;
    DWORD hook_thread_id_ = 0;
    void start_key_hook();
    void stop_key_hook();
    void rebuild_hk_table();                 // refresh the hook's match table
    void on_hook_key(UINT vk, UINT mods);    // hook-thread match -> post action to UI
    static LRESULT CALLBACK LowLevelKbProc(int code, WPARAM wp, LPARAM lp);
    static HHOOK s_hook_;
    static MainWindow* s_hook_self_;

    bool connected_ = false;
    bool af_on_ = true;        // continuous autofocus on/off (manual focus when off)
    bool torch_on_ = false;
    bool mirror_on_ = false;
    double zoom_ = 1.0;
    double pan_x_ = 0.5, pan_y_ = 0.5;   // zoomed-area center (drag the preview to move it)
    unsigned long long last_pan_send_ = 0; // throttle pan updates during a drag
    int orientation_ = 0;
    void send_zoom_pan();                  // push zoom + pan to the active phone
    void on_preview_drag(double fdx, double fdy); // normalized preview drag -> move zoom area
    void flush_pan();                      // send final pan position (on drag release)
    void save_active_settings();           // live UI/router state -> active phone
    void apply_active_settings();          // active phone's saved settings -> UI/router
    void resend_phone_settings(PhoneSource* ps);  // re-push phone-side settings after connect
};

} // namespace cumalica
