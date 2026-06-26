#include "main_window.h"
#include <commctrl.h>
#include <commdlg.h>
#include <gdiplus.h>
#include <shlobj.h>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <string>
#include <vector>
#include "../common/json.h"
#include "../common/log.h"
#include "../net/adb_transport.h"
#include "../net/discovery.h"
#include "../net/usb_tether.h"
#include "vcam_install.h"
#include "scrcpy_launch.h"

#pragma comment(lib, "Comctl32.lib")
#pragma comment(lib, "Comdlg32.lib")
#pragma comment(lib, "Gdiplus.lib")

namespace cumalica {

static const wchar_t* kMainClass = L"CumalicaMain";

// Control IDs.
enum : int {
    IDC_HOST = 1001, IDC_PORT, IDC_USB, IDC_CONNECT, IDC_CAMERA,
    IDC_TORCH, IDC_AUTOFOCUS, IDC_ZOOMIN, IDC_ZOOMOUT, IDC_ROTATE,
    IDC_MIRROR, IDC_RES, IDC_FPS,
    IDC_BRIGHT_DN, IDC_BRIGHT_UP, IDC_CONTRAST_DN, IDC_CONTRAST_UP,
    IDC_SAT_DN, IDC_SAT_UP, IDC_IMG_RESET, IDC_DISCOVER, IDC_JITTER,
    IDC_FOCUS_SLIDER, IDC_JITTER_SLIDER,
    IDC_PHONES, IDC_REMOVE, IDC_SET_HOTKEY, IDC_SCRCPY, IDC_ADD_PHOTO,
    IDC_MIRROR_HK, IDC_ROTATE_HK, IDC_FX_CLEAR, IDC_ADD_CAMERA, IDC_HK_TOGGLE,
    IDC_CAMERA_MENU_BASE = 1200   // popup menu item ids: base + camera index
};

// Resolution presets (label, width, height).
struct ResPreset { const wchar_t* label; int w; int h; };
static const ResPreset kResPresets[] = {
    {L"480p  (640x480)", 640, 480},
    {L"720p  (1280x720)", 1280, 720},
    {L"1080p (1920x1080)", 1920, 1080},
};

// Posted from session callback threads to update the UI on the main thread.
enum {
    WM_APP_READY = WM_APP + 1,     // wParam: 1 = ok, 0 = failed
    WM_APP_CAMERAS = WM_APP + 2,
    WM_APP_DISCONNECT = WM_APP + 3,
    WM_APP_DISCOVERED = WM_APP + 4,
    WM_APP_BATTERY = WM_APP + 5,    // wParam = ui_id; source's battery fields updated
    WM_APP_HOTKEY = WM_APP + 6,     // wParam = kind (0 src,1 mirror,2 rotate), lParam = ui_id
};

HHOOK MainWindow::s_hook_ = nullptr;
MainWindow* MainWindow::s_hook_self_ = nullptr;

static std::wstring widen(const std::string& s) { return std::wstring(s.begin(), s.end()); }

// Shorten a long device/file name with an ellipsis so the battery/hotkey columns in the
// list (and the status bar) stay aligned instead of being pushed off to the right.
static std::wstring elide(const std::wstring& s, size_t max = 18) {
    return s.size() <= max ? s : s.substr(0, max - 1) + L"…";
}

// Crops/scales a BGRA image for zoom/pan into the virtual-camera output frame (defined below).
static DecodedFrame crop_to_frame(const uint8_t* src, int pw, int ph,
                                  double zoom, double px, double py, int rotation);

// Human-readable hotkey, e.g. "Ctrl+Alt+1" or "F8". mods are MOD_* flags.
static std::wstring hotkey_string(UINT mods, UINT vk) {
    if (!vk) return L"none";
    std::wstring s;
    if (mods & MOD_CONTROL) s += L"Ctrl+";
    if (mods & MOD_ALT)     s += L"Alt+";
    if (mods & MOD_SHIFT)   s += L"Shift+";
    if (mods & MOD_WIN)     s += L"Win+";
    // Key name via the scan code (handles letters, digits, F-keys, etc.).
    UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    bool ext = (vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN ||
                vk == VK_PRIOR || vk == VK_NEXT || vk == VK_HOME || vk == VK_END ||
                vk == VK_INSERT || vk == VK_DELETE);
    LONG lparam = (LONG)(sc << 16) | (ext ? (1 << 24) : 0);
    wchar_t name[64] = L"";
    if (GetKeyNameTextW(lparam, name, 64) > 0) s += name;
    else { wchar_t b[8]; swprintf(b, 8, L"0x%02X", vk); s += b; }
    return s;
}
static std::string narrow(const std::wstring& s) {
    std::string r; r.reserve(s.size());
    for (wchar_t c : s) r.push_back(char(c));   // ASCII-only (IP/port); explicit cast
    return r;
}

static std::string edit_text(HWND edit) {
    wchar_t buf[256];
    GetWindowTextW(edit, buf, 256);
    return narrow(buf);
}

MainWindow::MainWindow() = default;

MainWindow::~MainWindow() {
    stop_key_hook();
    for (auto& s : sources_) {
        if (s->clip) s->clip->stop();
        if (s->session) s->session->set_callbacks({});
        if (s->session) s->session->stop();
        if (s->connect_thread.joinable()) s->connect_thread.join();
    }
    sources_.clear();
    if (font_) DeleteObject(font_);
    if (gdiplus_token_) Gdiplus::GdiplusShutdown(gdiplus_token_);
}

bool MainWindow::create(HINSTANCE hinst, int show) {
    hinst_ = hinst;
    Gdiplus::GdiplusStartupInput gdipIn;
    Gdiplus::GdiplusStartup(&gdiplus_token_, &gdipIn, nullptr);
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES | ICC_BAR_CLASSES};
    InitCommonControlsEx(&icc);

    WNDCLASSW wc{};
    wc.lpfnWndProc = &MainWindow::WndProc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = kMainClass;
    RegisterClassW(&wc);

    hwnd_ = CreateWindowExW(0, kMainClass, L"Cumalica by Animala",
                            WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                            1160, 960, nullptr, nullptr, hinst, this);
    if (!hwnd_) return false;

    font_ = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                        CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    build_controls();

    // Output pipeline: active source -> router (mirror/rotate/adjust) -> preview + vcam.
    // Each phone owns its own decoder + gate (created in start_source); the gate forwards
    // to this router only while its phone is the active one.
    router_.add(&preview_);
    router_.add(&vcam_);
    // Drag inside the preview to move the zoomed-in area (only while zoomed). Double-click
    // resets zoom/pan.
    preview_.set_drag_callback([this](double fdx, double fdy) { on_preview_drag(fdx, fdy); });
    preview_.set_drag_end_callback([this] { flush_pan(); });
    preview_.set_reset_callback([this] {
        zoom_ = 1.0; pan_x_ = 0.5; pan_y_ = 0.5;
        preview_.set_pannable(false);
        send_zoom_pan();            // phone: SetParams; photo/clip: re-render
        refresh_active_output();
        save_active_settings();
    });
    load_fx_hotkeys();   // restore remembered global mirror/rotate hotkeys
    start_key_hook();    // pass-through global hotkeys (keys still work in other apps)

    // First run / friend's PC: if the virtual-camera source isn't registered yet,
    // self-install it with one UAC prompt (no script needed). Then start it so other
    // apps (Zoom/Teams/OBS) can pick "Cumalica" as a webcam.
    if (VirtualCamera::available() && !vcam_is_registered())
        vcam_ensure_registered();
    bool vcam_ok = vcam_.start(1920, 1080, 30);
    const wchar_t* vtext = vcam_ok ? L" Virtual camera: ON (\"Cumalica Animala\")"
                          : VirtualCamera::available()
                                ? L" Virtual cam: needs one-time admin approval (reopen the app)"
                                : L" Virtual camera: not built";
    SetWindowTextW(vcam_label_, vtext);

    preview_.set_status(H264Decoder::available()
                            ? "Not connected"
                            : "Not connected  (built without decoder - video won't render)");

    ShowWindow(hwnd_, show);
    UpdateWindow(hwnd_);
    SetTimer(hwnd_, 1, 500, nullptr);
    restore_session();   // recreate the last setup (phones, photos/videos, cameras, settings)
    return true;
}

int MainWindow::run() {
    MSG msg;
    while (GetMessage(&msg, nullptr, 0, 0) > 0) {
        // While capturing a hotkey, don't let the dialog manager eat the keystroke.
        if (!capturing_hotkey_ && IsDialogMessage(hwnd_, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    return 0;
}

static HWND mk(const wchar_t* cls, const wchar_t* text, DWORD style,
               HWND parent, int id, HFONT font) {
    HWND h = CreateWindowExW(0, cls, text, style, 0, 0, 0, 0, parent,
                             (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(h, WM_SETFONT, (WPARAM)font, TRUE);
    return h;
}

void MainWindow::build_controls() {
    DWORD vis = WS_CHILD | WS_VISIBLE;
    host_label_ = mk(L"STATIC", L"Phone IP:", vis | SS_RIGHT, hwnd_, -1, font_);
    host_edit_ = mk(L"EDIT", L"127.0.0.1", vis | WS_BORDER | WS_TABSTOP, hwnd_, IDC_HOST, font_);
    port_label_ = mk(L"STATIC", L"Port:", vis | SS_RIGHT, hwnd_, -1, font_);
    port_edit_ = mk(L"EDIT", L"4747", vis | WS_BORDER | WS_TABSTOP, hwnd_, IDC_PORT, font_);
    usb_check_ = mk(L"BUTTON", L"USB cable", vis | BS_AUTOCHECKBOX | WS_TABSTOP, hwnd_, IDC_USB, font_);
    connect_btn_ = mk(L"BUTTON", L"Add phone", vis | BS_DEFPUSHBUTTON | WS_TABSTOP, hwnd_, IDC_CONNECT, font_);
    discover_btn_ = mk(L"BUTTON", L"Find phone", vis | WS_TABSTOP, hwnd_, IDC_DISCOVER, font_);
    scrcpy_btn_ = mk(L"BUTTON", L"Phone screen", vis | WS_TABSTOP, hwnd_, IDC_SCRCPY, font_);
    add_photo_btn_ = mk(L"BUTTON", L"Add media", vis | WS_TABSTOP, hwnd_, IDC_ADD_PHOTO, font_);
    add_camera_btn_ = mk(L"BUTTON", L"Add camera", vis | WS_TABSTOP, hwnd_, IDC_ADD_CAMERA, font_);
    hk_toggle_btn_ = mk(L"BUTTON", L"Hotkeys: On", vis | WS_TABSTOP, hwnd_, IDC_HK_TOGGLE, font_);

    // Connected phones + management (switch active, drop, assign hotkey).
    phones_label_ = mk(L"STATIC", L"Phones (active):", vis, hwnd_, -1, font_);
    phones_combo_ = mk(L"COMBOBOX", L"",
                       vis | CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, hwnd_, IDC_PHONES, font_);
    // Make the dropdown list wider than the closed box so the full
    // "name  85% (charging)  [Ctrl+Alt+1]" text is readable.
    SendMessage(phones_combo_, 0x0160 /*CB_SETDROPPEDWIDTH*/, 360, 0);
    remove_btn_ = mk(L"BUTTON", L"Drop phone", vis | WS_TABSTOP, hwnd_, IDC_REMOVE, font_);
    hotkey_btn_ = mk(L"BUTTON", L"Set switch hotkey", vis | WS_TABSTOP, hwnd_, IDC_SET_HOTKEY, font_);

    cam_label_ = mk(L"STATIC", L"Camera (lens):", vis, hwnd_, -1, font_);
    camera_combo_ = mk(L"COMBOBOX", L"",
                       vis | CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, hwnd_, IDC_CAMERA, font_);

    res_label_ = mk(L"STATIC", L"Resolution:", vis, hwnd_, -1, font_);
    res_combo_ = mk(L"COMBOBOX", L"", vis | CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, hwnd_, IDC_RES, font_);
    for (const auto& r : kResPresets)
        SendMessageW(res_combo_, CB_ADDSTRING, 0, (LPARAM)r.label);
    SendMessage(res_combo_, CB_SETCURSEL, 2, 0);   // default 1080p (Full HD)
    // Frame rate is fixed at 30 (matches the virtual camera) — no selector.
    torch_btn_ = mk(L"BUTTON", L"Flashlight: Off", vis | WS_TABSTOP, hwnd_, IDC_TORCH, font_);
    af_btn_ = mk(L"BUTTON", L"Autofocus: On", vis | WS_TABSTOP, hwnd_, IDC_AUTOFOCUS, font_);
    focus_label_ = mk(L"STATIC", L"Manual focus (autofocus off):", vis, hwnd_, -1, font_);
    focus_slider_ = mk(L"msctls_trackbar32", L"", vis | WS_TABSTOP | 0x0001 /*TBS_AUTOTICKS*/,
                       hwnd_, IDC_FOCUS_SLIDER, font_);
    SendMessage(focus_slider_, 0x0406 /*TBM_SETRANGE*/, TRUE, MAKELONG(0, 100));
    SendMessage(focus_slider_, 0x0405 /*TBM_SETPOS*/, TRUE, 0);
    zoom_out_btn_ = mk(L"BUTTON", L"Zoom -", vis | WS_TABSTOP, hwnd_, IDC_ZOOMOUT, font_);
    zoom_in_btn_ = mk(L"BUTTON", L"Zoom +", vis | WS_TABSTOP, hwnd_, IDC_ZOOMIN, font_);
    mirror_btn_ = mk(L"BUTTON", L"Mirror: Off", vis | WS_TABSTOP, hwnd_, IDC_MIRROR, font_);
    mirror_hk_btn_ = mk(L"BUTTON", L"Mirror hotkey: none", vis | WS_TABSTOP, hwnd_, IDC_MIRROR_HK, font_);
    rotate_btn_ = mk(L"BUTTON", L"Rotate 90", vis | WS_TABSTOP, hwnd_, IDC_ROTATE, font_);
    rotate_hk_btn_ = mk(L"BUTTON", L"Rotate hotkey: none", vis | WS_TABSTOP, hwnd_, IDC_ROTATE_HK, font_);
    fx_clear_btn_ = mk(L"BUTTON", L"Clear mirror/rotate hotkeys", vis | WS_TABSTOP, hwnd_, IDC_FX_CLEAR, font_);

    // Image adjustments (applied locally to preview + virtual camera).
    img_label_ = mk(L"STATIC", L"Image  B:0  C:100%  S:100%", vis | SS_LEFTNOWORDWRAP, hwnd_, -1, font_);
    bright_dn_btn_ = mk(L"BUTTON", L"Brightness -", vis | WS_TABSTOP, hwnd_, IDC_BRIGHT_DN, font_);
    bright_up_btn_ = mk(L"BUTTON", L"Brightness +", vis | WS_TABSTOP, hwnd_, IDC_BRIGHT_UP, font_);
    contrast_dn_btn_ = mk(L"BUTTON", L"Contrast -", vis | WS_TABSTOP, hwnd_, IDC_CONTRAST_DN, font_);
    contrast_up_btn_ = mk(L"BUTTON", L"Contrast +", vis | WS_TABSTOP, hwnd_, IDC_CONTRAST_UP, font_);
    sat_dn_btn_ = mk(L"BUTTON", L"Saturation -", vis | WS_TABSTOP, hwnd_, IDC_SAT_DN, font_);
    sat_up_btn_ = mk(L"BUTTON", L"Saturation +", vis | WS_TABSTOP, hwnd_, IDC_SAT_UP, font_);
    img_reset_btn_ = mk(L"BUTTON", L"Reset image", vis | WS_TABSTOP, hwnd_, IDC_IMG_RESET, font_);
    jitter_check_ = mk(L"BUTTON", L"Smooth (jitter buffer): Off",
                       vis | BS_AUTOCHECKBOX | WS_TABSTOP, hwnd_, IDC_JITTER, font_);
    jitter_label_ = mk(L"STATIC", L"Buffer: 120 ms", vis, hwnd_, -1, font_);
    jitter_slider_ = mk(L"msctls_trackbar32", L"", vis | WS_TABSTOP | 0x0001 /*TBS_AUTOTICKS*/,
                        hwnd_, IDC_JITTER_SLIDER, font_);
    SendMessage(jitter_slider_, 0x0406 /*TBM_SETRANGE*/, TRUE, MAKELONG(20, 500));   // 20..500 ms
    SendMessage(jitter_slider_, 0x0405 /*TBM_SETPOS*/, TRUE, 120);

    vcam_label_ = mk(L"STATIC", L" Virtual camera: ...", vis | SS_LEFTNOWORDWRAP, hwnd_, -1, font_);
    status_bar_ = mk(L"STATIC", L" Not connected.", vis | SS_LEFTNOWORDWRAP, hwnd_, -1, font_);

    preview_.create(hwnd_, 0, 0, 10, 10);
    set_connected_ui(false);
    layout();
}

void MainWindow::layout() {
    RECT rc; GetClientRect(hwnd_, &rc);
    int W = rc.right, H = rc.bottom;
    const int pad = 8, rowH = 26, panelW = 240, statusH = 24;

    auto place = [&](HWND h, int x, int y, int w, int hgt) {
        if (h) MoveWindow(h, x, y, w, hgt, TRUE);
    };

    // --- top connection bar ---
    int x = pad, y = pad;
    place(host_label_, x, y + 4, 62, rowH);
    place(host_edit_, x + 66, y, 150, rowH);
    place(port_label_, x + 66 + 150 + 8, y + 4, 38, rowH);
    place(port_edit_, x + 66 + 150 + 8 + 42, y, 60, rowH);
    place(usb_check_, x + 66 + 150 + 8 + 42 + 68, y + 2, 100, rowH);
    place(connect_btn_, x + 66 + 150 + 8 + 42 + 68 + 108, y, 100, rowH);
    place(discover_btn_, x + 66 + 150 + 8 + 42 + 68 + 108 + 108, y, 100, rowH);
    place(scrcpy_btn_, x + 658, y, 110, rowH);
    place(add_photo_btn_, x + 776, y, 96, rowH);
    place(add_camera_btn_, x + 882, y, 100, rowH);
    place(hk_toggle_btn_, x + 992, y, 110, rowH);

    // --- right control panel ---
    int px = W - panelW, py = pad + rowH + pad;
    int pw = panelW - pad;
    place(phones_label_, px, py, pw, 18); py += 20;
    place(phones_combo_, px, py, pw, 200); py += 30;
    place(remove_btn_, px, py, pw / 2 - 4, 26);
    place(hotkey_btn_, px + pw / 2 + 4, py, pw / 2 - 4, 26); py += 32;
    place(cam_label_, px, py, pw, 18); py += 20;
    place(camera_combo_, px, py, pw, 200); py += 30;
    place(res_label_, px, py, pw, 18); py += 20;
    place(res_combo_, px, py, pw, 200); py += 32;
    place(torch_btn_, px, py, pw, 30); py += 34;
    place(af_btn_, px, py, pw, 30); py += 32;
    place(focus_label_, px, py, pw, 16); py += 18;
    place(focus_slider_, px, py, pw, 28); py += 32;
    place(zoom_out_btn_, px, py, pw / 2 - 4, 30);
    place(zoom_in_btn_, px + pw / 2 + 4, py, pw / 2 - 4, 30); py += 34;
    place(mirror_btn_, px, py, pw, 30); py += 32;
    place(mirror_hk_btn_, px, py, pw, 24); py += 30;
    place(rotate_btn_, px, py, pw, 30); py += 32;
    place(rotate_hk_btn_, px, py, pw, 24); py += 30;
    place(fx_clear_btn_, px, py, pw, 24); py += 30;

    // Image adjustment controls (half-width -/+ pairs + reset).
    int half = pw / 2 - 4;
    place(img_label_, px, py, pw, 18); py += 20;
    place(bright_dn_btn_, px, py, half, 28);
    place(bright_up_btn_, px + pw / 2 + 4, py, half, 28); py += 30;
    place(contrast_dn_btn_, px, py, half, 28);
    place(contrast_up_btn_, px + pw / 2 + 4, py, half, 28); py += 30;
    place(sat_dn_btn_, px, py, half, 28);
    place(sat_up_btn_, px + pw / 2 + 4, py, half, 28); py += 30;
    place(img_reset_btn_, px, py, pw, 28); py += 30;
    place(jitter_check_, px, py, pw, 24); py += 26;
    place(jitter_label_, px, py, pw, 16); py += 18;
    place(jitter_slider_, px, py, pw, 28); py += 30;

    place(vcam_label_, px, H - statusH - 44, pw, 40);

    // --- preview fills the rest ---
    int prevX = pad, prevY = pad + rowH + pad;
    int prevW = W - panelW - pad - prevX;
    int prevH = H - prevY - statusH - pad;
    preview_.move(prevX, prevY, prevW > 10 ? prevW : 10, prevH > 10 ? prevH : 10);

    place(status_bar_, 0, H - statusH, W, statusH);
}

void MainWindow::set_connected_ui(bool connected) {
    connected_ = connected;   // "connected" here = the active source is streaming/ready
    auto* a = active_src();
    bool photo = a && a->is_photo;
    bool cam = connected && !photo;        // live-camera-only controls
    bool active = connected || photo;      // anything we can transform (incl. photos)
    EnableWindow(camera_combo_, cam);
    EnableWindow(res_combo_, !photo);
    for (HWND h : {torch_btn_, af_btn_}) EnableWindow(h, cam);
    // Zoom / rotate / mirror are applied PC-side, so they work for photos too.
    for (HWND h : {zoom_in_btn_, zoom_out_btn_, rotate_btn_, mirror_btn_}) EnableWindow(h, active);
    EnableWindow(focus_slider_, cam && !af_on_);   // manual focus only when AF off
}

int MainWindow::index_of_ui_id(int ui_id) const {
    for (size_t i = 0; i < sources_.size(); ++i)
        if (sources_[i]->ui_id == ui_id) return int(i);
    return -1;
}

// "Connect" now ADDS a phone (you can add several). USB enumerates adb devices and adds
// each on its own forwarded port; Wi-Fi adds the typed IP.
void MainWindow::on_connect_clicked() {
    bool usb = SendMessage(usb_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    if (usb) {
        auto serials = adb_list_serials();
        if (serials.empty()) {
            preview_.set_status("USB: no phone (enable USB debugging on the phone)");
            return;
        }
        int localPort = 4747;
        for (const auto& serial : serials) {
            // Skip if this serial is already added.
            bool dup = false;
            for (auto& s : sources_) if (s->usb && s->serial == serial) dup = true;
            if (dup) continue;
            while (true) {   // find a free local port
                bool used = false;
                for (auto& s : sources_) if (s->port == localPort) used = true;
                if (!used) break; ++localPort;
            }
            add_source("127.0.0.1", localPort++, true, serial);
        }
    } else {
        std::string host = edit_text(host_edit_);
        int port = std::atoi(edit_text(port_edit_).c_str());
        if (port <= 0) port = 4747;
        for (auto& s : sources_) if (!s->usb && s->host == host && s->port == port) {
            preview_.set_status("That phone is already added"); return;
        }
        add_source(host, port, false, "");
    }
}

void MainWindow::add_source(const std::string& host, int port, bool usb, const std::string& serial) {
    auto ps = std::make_unique<PhoneSource>();
    ps->ui_id = next_ui_id_++;
    ps->host = host; ps->port = port; ps->usb = usb; ps->serial = serial;
    ps->want_connected = true;
    ps->name = usb ? ("USB " + (serial.empty() ? std::string("phone") : serial))
                   : (host + ":" + std::to_string(port));
    PhoneSource* raw = ps.get();
    sources_.push_back(std::move(ps));
    if (active_ < 0) set_active(int(sources_.size()) - 1);
    refresh_phone_list();
    start_source(raw);
    save_session();
}

// Connect (or reconnect) one phone on its own thread. Each phone has its own session,
// decoder and gate; the gate forwards frames to the shared router only while active.
void MainWindow::start_source(PhoneSource* ps) {
    if (!ps || ps->connecting) return;
    if (ps->connect_thread.joinable()) ps->connect_thread.join();

    if (!ps->session) {
        ps->session = std::make_unique<DeviceSession>();
        ps->gate = std::make_unique<SourceGate>(&router_, &ps->active);
        ps->decoder = std::make_unique<H264Decoder>(ps->gate.get());
        ps->session->set_video_sink(ps->decoder.get());
        // Apply the current jitter-buffer setting to this new decoder.
        bool jon = SendMessage(jitter_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
        int jms = int(SendMessage(jitter_slider_, 0x0400, 0, 0));
        ps->decoder->set_jitter_buffer(jon, jms);

        int ui = ps->ui_id;
        SessionCallbacks cb;
        cb.on_ready = [this, ui](const HelloAck& ack) {
            // Stash identity + battery for the UI, then notify the UI thread.
            int idx = index_of_ui_id(ui);
            if (idx >= 0) {
                sources_[idx]->device_id = ack.device_id;
                if (!ack.device.empty()) sources_[idx]->name = ack.device;
                sources_[idx]->battery = ack.battery;
                sources_[idx]->charging = ack.charging;
            }
            PostMessage(hwnd_, WM_APP_READY, WPARAM(ui), 1);
        };
        cb.on_camera_list = [this, ui](const std::vector<CameraInfo>&) {
            PostMessage(hwnd_, WM_APP_CAMERAS, WPARAM(ui), 0);
        };
        cb.on_status = [this, ui](const Status& st) {
            // Periodic battery (and switch-confirm) updates from the phone.
            int idx = index_of_ui_id(ui);
            if (idx >= 0 && st.battery >= 0) {
                sources_[idx]->battery = st.battery;
                sources_[idx]->charging = st.charging;
                PostMessage(hwnd_, WM_APP_BATTERY, WPARAM(ui), 0);
            }
        };
        cb.on_disconnect = [this, ui] { PostMessage(hwnd_, WM_APP_DISCONNECT, WPARAM(ui), 0); };
        ps->session->set_callbacks(cb);
    }

    ps->session->set_desired(desired_from_ui());
    ps->connecting = true;
    preview_.set_status("Connecting to " + ps->name + "...");

    std::string host = ps->host; int port = ps->port; bool usb = ps->usb;
    std::string serial = ps->serial; int ui = ps->ui_id;
    DeviceSession* sess = ps->session.get();
    ps->connect_thread = std::thread([this, sess, host, port, usb, serial, ui] {
        std::string h = host;
        if (usb) {
            // App-managed adb forward (DroidCam-style), per device serial so multiple
            // phones can be forwarded to distinct local ports at once.
            if (!serial.empty()) adb_forward_serial(serial, uint16_t(port), 4747);
            else adb_forward(uint16_t(port), 4747);
            h = "127.0.0.1";
        }
        bool ok = sess->start(h, uint16_t(port));
        PostMessage(hwnd_, WM_APP_READY, WPARAM(ui), ok ? 1 : 0);
    });
}

void MainWindow::set_active(int index) {
    if (index < 0 || index >= (int)sources_.size()) return;
    if (active_ != index) save_active_settings();   // remember the phone we're leaving
    active_ = index;
    for (size_t i = 0; i < sources_.size(); ++i)
        sources_[i]->active.store(int(i) == index, std::memory_order_relaxed);
    apply_active_settings();                         // load this phone's settings into the UI
    refresh_cameras();                               // and its lens list
    SendMessage(phones_combo_, CB_SETCURSEL, index, 0);
}

// Capture the live UI / router state into the active phone (call before switching away).
void MainWindow::save_active_settings() {
    auto* s = active_src();
    if (!s) return;
    auto& g = s->settings;
    g.torch = torch_on_; g.af_continuous = af_on_;
    g.zoom = zoom_; g.pan_x = pan_x_; g.pan_y = pan_y_;
    g.rotation = orientation_; g.mirror = mirror_on_;
    g.brightness = router_.brightness(); g.contrast = router_.contrast(); g.saturation = router_.saturation();
    g.jitter_on = SendMessage(jitter_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    g.jitter_ms = int(SendMessage(jitter_slider_, 0x0400, 0, 0));
    g.focus = int(SendMessage(focus_slider_, 0x0400, 0, 0));
}

// Load the active phone's saved settings into the UI controls + the router (PC-side
// effects). Phone-side state (torch/zoom/etc.) lives on the phone, so we only update the
// UI to reflect it — no re-send here (resend_phone_settings handles reconnects).
void MainWindow::apply_active_settings() {
    auto* s = active_src();
    if (!s) return;
    const auto& g = s->settings;
    torch_on_ = g.torch; af_on_ = g.af_continuous;
    zoom_ = g.zoom; pan_x_ = g.pan_x; pan_y_ = g.pan_y;
    orientation_ = g.rotation; mirror_on_ = g.mirror;
    preview_.set_pannable(zoom_ > 1.01);   // match the restored zoom for this source
    // PC-side effects on the shared router.
    router_.set_mirror(g.mirror);
    router_.set_rotation(g.rotation);
    router_.set_brightness(g.brightness);
    router_.set_contrast(g.contrast);
    router_.set_saturation(g.saturation);
    // Control labels / states.
    SetWindowTextW(torch_btn_, g.torch ? L"Flashlight: On" : L"Flashlight: Off");
    SetWindowTextW(mirror_btn_, g.mirror ? L"Mirror: On" : L"Mirror: Off");
    SetWindowTextW(af_btn_, g.af_continuous ? L"Autofocus: On" : L"Autofocus: Off");
    EnableWindow(focus_slider_, s->connected && !g.af_continuous);
    SendMessage(focus_slider_, 0x0405 /*TBM_SETPOS*/, TRUE, g.focus);
    SendMessage(jitter_check_, BM_SETCHECK, g.jitter_on ? BST_CHECKED : BST_UNCHECKED, 0);
    SetWindowTextW(jitter_check_, g.jitter_on ? L"Smooth (jitter buffer): On"
                                              : L"Smooth (jitter buffer): Off");
    SendMessage(jitter_slider_, 0x0405, TRUE, g.jitter_ms);
    wchar_t jb[32]; swprintf(jb, 32, L"Buffer: %d ms", g.jitter_ms);
    SetWindowTextW(jitter_label_, jb);
    update_image_label();
    set_connected_ui(s->connected);   // photos enable zoom/rotate/mirror, not camera controls
    if (s->is_photo) render_active_photo();   // show the photo with its restored transforms
}

// After a phone (re)connects its camera resets to defaults, so push this phone's saved
// settings back to it (torch/zoom/pan/autofocus/focus) — keeps them sticky per phone.
void MainWindow::resend_phone_settings(PhoneSource* ps) {
    if (!ps || !ps->session) return;
    const auto& g = ps->settings;
    SetParams p;
    if (g.torch) p.torch = true;
    if (!g.af_continuous) { p.af_continuous = false; p.focus_distance = g.focus / 100.0; }
    if (g.zoom > 1.01 || g.pan_x != 0.5 || g.pan_y != 0.5) {
        p.zoom = g.zoom; p.pan_x = g.pan_x; p.pan_y = g.pan_y;
    }
    ps->session->set_params(p);
    if (ps->decoder) ps->decoder->set_jitter_buffer(g.jitter_on, g.jitter_ms);
}

void MainWindow::remove_source(int index) {
    if (index < 0 || index >= (int)sources_.size()) return;
    auto& ps = sources_[index];
    ps->want_connected = false;
    ps->hk_id = 0; ps->hk_vk = 0;
    if (ps->clip) ps->clip->stop();   // join the playback thread before the source dies
    if (ps->session) { ps->session->set_callbacks({}); ps->session->stop(); }
    if (ps->connect_thread.joinable()) ps->connect_thread.join();
    if (ps->usb) adb_remove_forward(uint16_t(ps->port));
    sources_.erase(sources_.begin() + index);
    if (sources_.empty()) active_ = -1;
    else if (active_ >= (int)sources_.size()) set_active(int(sources_.size()) - 1);
    else set_active(active_);
    rebuild_hk_table();
    refresh_phone_list();
    save_session();
}

void MainWindow::refresh_phone_list() {
    SendMessage(phones_combo_, CB_RESETCONTENT, 0, 0);
    for (auto& s : sources_) {
        std::wstring label = elide(widen(s->name));
        if (s->is_camera) label += L"  (camera)";
        else if (s->is_photo) label += s->clip ? L"  (video)" : L"  (photo)";
        if (s->battery >= 0) {
            wchar_t b[24];
            swprintf(b, 24, L"  %d%%%ls", s->battery, s->charging ? L" (charging)" : L"");
            label += b;
        }
        if (s->hk_vk) label += L"  [" + hotkey_string(s->hk_mods, s->hk_vk) + L"]";
        if (!s->is_photo && !s->connected) label += L"  (connecting)";
        SendMessageW(phones_combo_, CB_ADDSTRING, 0, (LPARAM)label.c_str());
    }
    if (active_ >= 0) SendMessage(phones_combo_, CB_SETCURSEL, active_, 0);
    set_connected_ui(active_src() && active_src()->connected);
}

// Broadcast a UDP discovery probe and auto-fill / connect to the phone that answers.
// No adb, no typing an IP — the DroidCam-style "it just finds the phone" path.
void MainWindow::on_discover_clicked() {
    if (discover_thread_.joinable()) discover_thread_.join();
    EnableWindow(discover_btn_, FALSE);
    SetWindowTextW(discover_btn_, L"Searching...");
    preview_.set_status("Looking for the phone (USB cable, then Wi-Fi)...");
    discover_thread_ = std::thread([this] {
        // Prefer a plugged-in USB cable (instant, DroidCam-style adb-forward).
        if (adb_device_present()) {
            PostMessage(hwnd_, WM_APP_DISCOVERED, 1, 0);   // wParam 1 = USB device present
            return;
        }
        // Otherwise broadcast on Wi-Fi.
        auto r = discover_phones(1500);
        { std::lock_guard<std::mutex> lk(discovered_mtx_); discovered_ = std::move(r); }
        PostMessage(hwnd_, WM_APP_DISCOVERED, 0, 0);
    });
}

// Assign a global hotkey to a phone and (re)register it system-wide. Persists it by
// device_id so the same phone gets the same hotkey after a restart.
void MainWindow::assign_hotkey(int index, UINT mods, UINT vk) {
    if (index < 0 || index >= (int)sources_.size()) return;
    auto& ps = sources_[index];
    ps->hk_mods = mods; ps->hk_vk = vk;     // modifiers optional; bare keys allowed
    ps->hk_id = vk ? (0xC000 + ps->ui_id) : 0;   // marker only; the hook matches by mods/vk
    if (vk && !ps->device_id.empty()) {
        HotkeyEntry e; e.mods = mods; e.vk = vk; e.host = ps->host; e.name = ps->name;
        hkstore_.set(ps->device_id, e);
    }
    rebuild_hk_table();
    refresh_phone_list();
    save_session();
}

void MainWindow::register_all_hotkeys() { rebuild_hk_table(); }

// ---- low-level keyboard hook (pass-through global hotkeys) ----

// Rebuild the snapshot the hook thread matches against. Called whenever any hotkey or the
// source list changes, so the hook never reads sources_ from another thread.
void MainWindow::rebuild_hk_table() {
    std::lock_guard<std::mutex> lk(hk_mutex_);
    hk_table_.clear();
    if (mfx_vk_) hk_table_.push_back({mfx_mods_, mfx_vk_, 1, 0});
    if (rfx_vk_) hk_table_.push_back({rfx_mods_, rfx_vk_, 2, 0});
    for (auto& s : sources_)
        if (s->hk_vk) hk_table_.push_back({s->hk_mods, s->hk_vk, 0, s->ui_id});
}

LRESULT CALLBACK MainWindow::LowLevelKbProc(int code, WPARAM wp, LPARAM lp) {
    // Trivial work only: detect + signal, then pass the key through. Never eats the key.
    if (code == HC_ACTION && (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN)) {
        auto* kb = reinterpret_cast<KBDLLHOOKSTRUCT*>(lp);
        UINT vk = kb->vkCode;
        UINT mods = 0;
        if (GetAsyncKeyState(VK_CONTROL) & 0x8000) mods |= MOD_CONTROL;
        if (GetAsyncKeyState(VK_SHIFT) & 0x8000)   mods |= MOD_SHIFT;
        if (GetAsyncKeyState(VK_MENU) & 0x8000)    mods |= MOD_ALT;
        if ((GetAsyncKeyState(VK_LWIN) & 0x8000) || (GetAsyncKeyState(VK_RWIN) & 0x8000)) mods |= MOD_WIN;
        if (s_hook_self_) s_hook_self_->on_hook_key(vk, mods);
    }
    return CallNextHookEx(nullptr, code, wp, lp);   // pass-through
}

// Runs on the hook thread. Matches against the snapshot and posts the action to the UI
// thread (so the hook callback returns immediately — no input latency).
void MainWindow::on_hook_key(UINT vk, UINT mods) {
    if (!hotkeys_enabled_ || capturing_hotkey_ || !vk) return;   // master off / assigning
    std::lock_guard<std::mutex> lk(hk_mutex_);
    for (const auto& b : hk_table_)
        if (b.vk == vk && b.mods == mods) {
            PostMessage(hwnd_, WM_APP_HOTKEY, (WPARAM)b.kind, (LPARAM)b.ui_id);
            return;
        }
}

void MainWindow::start_key_hook() {
    s_hook_self_ = this;
    hook_thread_ = std::thread([this] {
        hook_thread_id_ = GetCurrentThreadId();
        s_hook_ = SetWindowsHookExW(WH_KEYBOARD_LL, &LowLevelKbProc, GetModuleHandleW(nullptr), 0);
        MSG msg;
        while (GetMessage(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessage(&msg); }
        if (s_hook_) { UnhookWindowsHookEx(s_hook_); s_hook_ = nullptr; }
    });
}

void MainWindow::stop_key_hook() {
    if (hook_thread_.joinable()) {
        if (hook_thread_id_) PostThreadMessage(hook_thread_id_, WM_QUIT, 0, 0);
        hook_thread_.join();
    }
    s_hook_self_ = nullptr;
}

// Mirror/rotate act on the active source (instant, router-side). Reused by the buttons
// and the global hotkeys, so a hotkey works for whichever source is currently live.
void MainWindow::toggle_mirror() {
    mirror_on_ = !mirror_on_;
    router_.set_mirror(mirror_on_);
    SetWindowTextW(mirror_btn_, mirror_on_ ? L"Mirror: On" : L"Mirror: Off");
    save_active_settings();
    refresh_active_output();
}

void MainWindow::cycle_rotate() {
    orientation_ = (orientation_ + 90) % 360;
    router_.set_rotation(orientation_);
    save_active_settings();
    refresh_active_output();
}

void MainWindow::update_fx_hotkey_labels() {
    std::wstring m = L"Mirror hotkey: " + (mfx_vk_ ? hotkey_string(mfx_mods_, mfx_vk_) : std::wstring(L"none"));
    std::wstring r = L"Rotate hotkey: " + (rfx_vk_ ? hotkey_string(rfx_mods_, rfx_vk_) : std::wstring(L"none"));
    SetWindowTextW(mirror_hk_btn_, m.c_str());
    SetWindowTextW(rotate_hk_btn_, r.c_str());
}

void MainWindow::assign_mirror_hotkey(UINT mods, UINT vk) {
    mfx_mods_ = mods; mfx_vk_ = vk; mfx_id_ = vk ? 0xB001 : 0;
    HotkeyEntry e; e.mods = mods; e.vk = vk; e.name = "mirror";
    hkstore_.set("__fx_mirror__", e);
    rebuild_hk_table();
    update_fx_hotkey_labels();
}

void MainWindow::assign_rotate_hotkey(UINT mods, UINT vk) {
    rfx_mods_ = mods; rfx_vk_ = vk; rfx_id_ = vk ? 0xB002 : 0;
    HotkeyEntry e; e.mods = mods; e.vk = vk; e.name = "rotate";
    hkstore_.set("__fx_rotate__", e);
    rebuild_hk_table();
    update_fx_hotkey_labels();
}

void MainWindow::clear_fx_hotkeys() {
    assign_mirror_hotkey(0, 0);
    assign_rotate_hotkey(0, 0);
}

void MainWindow::load_fx_hotkeys() {
    HotkeyEntry e;
    if (hkstore_.get("__fx_mirror__", e) && e.vk) assign_mirror_hotkey(e.mods, e.vk);
    if (hkstore_.get("__fx_rotate__", e) && e.vk) assign_rotate_hotkey(e.mods, e.vk);
    update_fx_hotkey_labels();
}

void MainWindow::refresh_cameras() {
    auto* s = active_src();
    if (!s || !s->session) { SendMessage(camera_combo_, CB_RESETCONTENT, 0, 0); combo_ids_.clear(); return; }
    auto& session_ = *s->session;
    auto cams = session_.cameras();
    std::string active = session_.active_camera();
    SendMessage(camera_combo_, CB_RESETCONTENT, 0, 0);
    combo_ids_.clear();
    int sel = 0;
    for (size_t i = 0; i < cams.size(); ++i) {
        const auto& c = cams[i];
        std::string text = c.label + "  [" + c.type + "]";
        SendMessageW(camera_combo_, CB_ADDSTRING, 0, (LPARAM)widen(text).c_str());
        combo_ids_.push_back(c.id);
        if (c.id == active) sel = int(i);
    }
    SendMessage(camera_combo_, CB_SETCURSEL, sel, 0);
}

StreamParams MainWindow::desired_from_ui() const {
    StreamParams p;
    int ri = (int)SendMessage(res_combo_, CB_GETCURSEL, 0, 0);
    if (ri < 0 || ri >= (int)(sizeof(kResPresets) / sizeof(kResPresets[0]))) ri = 2;   // 1080p
    p.width = kResPresets[ri].w;
    p.height = kResPresets[ri].h;
    p.fps = 30;                          // fixed 30 fps (matches the virtual camera)
    // Scale bitrate with pixel-rate. ~0.07 bits/pixel keeps quality good while leaving
    // headroom for a phone-hotspot Wi-Fi link (the old 0.125 bpp / ~6 Mbps at 720p30
    // saturated marginal Wi-Fi and caused stutter). Clamped to a sane webcam range.
    long long bps = (long long)p.width * p.height * p.fps * 7 / 100;   // ~0.07 bpp, in bits
    int kbps = int(bps / 1000);
    if (kbps < 1500) kbps = 1500;
    if (kbps > 8000) kbps = 8000;
    p.bitrate_kbps = kbps;
    return p;
}

void MainWindow::on_quality_changed() {
    StreamParams q = desired_from_ui();
    auto* sess = asess();
    if (!sess) return;
    sess->set_desired(q);                    // used on next (re)connect
    if (sess->state() == SessionState::Streaming) {
        SetParams p;
        p.width = q.width; p.height = q.height; p.fps = q.fps; p.bitrate_kbps = q.bitrate_kbps;
        sess->set_params(p);                 // apply live to the active phone
    }
}

void MainWindow::on_camera_changed() {
    auto* sess = asess();
    int idx = (int)SendMessage(camera_combo_, CB_GETCURSEL, 0, 0);
    if (sess && idx >= 0 && idx < (int)combo_ids_.size()) {
        zoom_ = 1.0; pan_x_ = 0.5; pan_y_ = 0.5;   // reset zoom/pan on lens switch
        preview_.set_pannable(false);
        sess->switch_camera(combo_ids_[idx]);
        preview_.set_status("Switching lens...");
    }
}

void MainWindow::send_zoom_pan() {
    auto* s = active_src();
    if (!s) return;
    if (s->is_photo) { render_active_photo(); return; }   // PC-side crop for photos
    if (auto* sess = asess()) {
        SetParams p; p.zoom = zoom_; p.pan_x = pan_x_; p.pan_y = pan_y_;
        sess->set_params(p);
    }
}

// Re-push the active animated clip's most recent frame with the current zoom/pan/rotation,
// so a transform (especially rotation, which changes the frame's aspect) takes effect
// immediately instead of waiting ~1 frame for the playback thread — no black-bar flash.
void MainWindow::render_active_clip() {
    auto* s = active_src();
    if (!s || !s->clip) return;
    std::vector<uint8_t> buf; int w = 0, h = 0;
    if (!s->clip->last_frame(buf, w, h)) return;
    router_.on_decoded_frame(crop_to_frame(buf.data(), w, h, zoom_, pan_x_, pan_y_, orientation_));
}

void MainWindow::refresh_active_output() {
    auto* s = active_src();
    if (!s || !s->is_photo) return;
    if (s->clip) render_active_clip(); else render_active_photo();
}

// Runs on the clip/camera playback thread. When not zoomed, forward the frame as-is and let
// the router + virtual camera scale it (a cheap memcpy) — far faster than a per-frame 1080p
// bilinear rescale, so a live camera doesn't fall behind and lag.
void MainWindow::push_pc_frame(PhoneSource* ps, const uint8_t* bgra, int w, int h) {
    const auto& g = ps->settings;
    if (g.zoom <= 1.01 && g.pan_x == 0.5 && g.pan_y == 0.5) {
        DecodedFrame f;
        f.format = PixelFormat::BGRA; f.width = w; f.height = h;
        f.data.assign(bgra, bgra + (size_t)w * h * 4);
        router_.on_decoded_frame(f);
    } else {
        router_.on_decoded_frame(crop_to_frame(bgra, w, h, g.zoom, g.pan_x, g.pan_y, g.rotation));
    }
}

// Decode an image file (PNG/JPG/BMP) into a tightly-packed BGRA buffer via GDI+.
static bool load_image_bgra(const std::wstring& path, Bytes& out, int& w, int& h) {
    Gdiplus::Bitmap bmp(path.c_str());
    if (bmp.GetLastStatus() != Gdiplus::Ok) return false;
    w = int(bmp.GetWidth()); h = int(bmp.GetHeight());
    if (w <= 0 || h <= 0) return false;
    Gdiplus::Rect rc(0, 0, w, h);
    Gdiplus::BitmapData bd;
    if (bmp.LockBits(&rc, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &bd) != Gdiplus::Ok)
        return false;                       // 32bppARGB is B,G,R,A in memory = our BGRA
    out.resize(size_t(w) * h * 4);
    for (int y = 0; y < h; ++y)
        memcpy(out.data() + size_t(y) * w * 4,
               static_cast<uint8_t*>(bd.Scan0) + size_t(y) * bd.Stride, size_t(w) * 4);
    bmp.UnlockBits(&bd);
    return true;
}

// Crop a BGRA image for zoom/pan and bilinear-scale it into the output frame. The output
// targets the virtual camera's 16:9 (or 9:16 if the router will rotate it 90/270, so the
// rotated result is 16:9 and FILLS the camera). The base view at zoom 1 is the smallest
// target-aspect rect that contains the whole image — so its black margins are part of the
// scene and SHRINK as you zoom in (zoom enough and the picture fills, no black bars).
// Samples outside the image are black. Shared by still photos and animated clips.
static DecodedFrame crop_to_frame(const uint8_t* src, int pw, int ph,
                                  double zoom, double px, double py, int rotation) {
    const bool portrait = (rotation == 90 || rotation == 270);
    const int outW = portrait ? 1080 : 1920;     // Full HD (rotated -> router makes it 16:9)
    const int outH = portrait ? 1920 : 1080;
    const double outAspect = double(outW) / outH;

    const double imgAspect = double(pw) / ph;
    double baseW, baseH;                       // 16:9/9:16 rect containing the whole image
    if (imgAspect < outAspect) { baseW = ph * outAspect; baseH = ph; }   // pillarbox margins
    else                       { baseW = pw;             baseH = pw / outAspect; }

    const double z = zoom < 1.0 ? 1.0 : zoom;
    const double cw = baseW / z, ch = baseH / z;
    const double maxLeft = pw - cw, maxTop = ph - ch;
    // Pan only where there's room; if the crop is bigger than the image on an axis (black
    // margins present), center it on that axis.
    const double left = (maxLeft >= 0) ? px * maxLeft : maxLeft * 0.5;
    const double top  = (maxTop  >= 0) ? py * maxTop  : maxTop  * 0.5;

    DecodedFrame f;
    f.format = PixelFormat::BGRA;
    f.width = outW; f.height = outH;
    f.data.resize(size_t(outW) * outH * 4);
    uint8_t* dst = f.data.data();

    // Separable bilinear with precomputed per-column / per-row source offsets and 8-bit
    // fixed-point weights (0..256). This makes the inner loop pure integer math — fast
    // enough to scale a live 1080p camera in real time when zoomed.
    std::vector<int> cx0(outW), cx1(outW), cwx(outW); std::vector<char> cblk(outW);
    for (int ox = 0; ox < outW; ++ox) {
        double sx = left + (ox + 0.5) / outW * cw - 0.5;
        if (sx < -0.5 || sx > pw - 0.5) { cblk[ox] = 1; continue; }
        cblk[ox] = 0;
        if (sx < 0) sx = 0; else if (sx > pw - 1) sx = pw - 1;
        int x0 = int(sx); int x1 = (x0 + 1 < pw) ? x0 + 1 : x0;
        cx0[ox] = x0 * 4; cx1[ox] = x1 * 4; cwx[ox] = int((sx - x0) * 256.0 + 0.5);
    }
    std::vector<int> ry0(outH), ry1(outH), rwy(outH); std::vector<char> rblk(outH);
    for (int oy = 0; oy < outH; ++oy) {
        double sy = top + (oy + 0.5) / outH * ch - 0.5;
        if (sy < -0.5 || sy > ph - 0.5) { rblk[oy] = 1; continue; }
        rblk[oy] = 0;
        if (sy < 0) sy = 0; else if (sy > ph - 1) sy = ph - 1;
        int y0 = int(sy); int y1 = (y0 + 1 < ph) ? y0 + 1 : y0;
        ry0[oy] = y0; ry1[oy] = y1; rwy[oy] = int((sy - y0) * 256.0 + 0.5);
    }
    const size_t rowBytes = size_t(pw) * 4;
    for (int oy = 0; oy < outH; ++oy) {
        uint8_t* o = dst + size_t(oy) * outW * 4;
        if (rblk[oy]) { memset(o, 0, size_t(outW) * 4); continue; }
        const uint8_t* r0 = src + size_t(ry0[oy]) * rowBytes;
        const uint8_t* r1 = src + size_t(ry1[oy]) * rowBytes;
        const int wy = rwy[oy], wy1 = 256 - wy;
        for (int ox = 0; ox < outW; ++ox, o += 4) {
            if (cblk[ox]) { o[0] = o[1] = o[2] = o[3] = 0; continue; }
            const int x0 = cx0[ox], x1 = cx1[ox], wx = cwx[ox], wx1 = 256 - wx;
            const uint8_t* a0 = r0 + x0; const uint8_t* a1 = r0 + x1;
            const uint8_t* b0 = r1 + x0; const uint8_t* b1 = r1 + x1;
            for (int c = 0; c < 3; ++c) {
                int top_ = (a0[c] * wx1 + a1[c] * wx) >> 8;
                int bot_ = (b0[c] * wx1 + b1[c] * wx) >> 8;
                o[c] = uint8_t((top_ * wy1 + bot_ * wy) >> 8);
            }
            o[3] = 255;
        }
    }
    return f;
}

// Render the active STATIC photo (zoom/pan crop -> router -> preview + virtual camera).
// Animated clips (video/GIF) feed the router from their own playback thread instead.
void MainWindow::render_active_photo() {
    auto* s = active_src();
    if (!s || !s->is_photo || s->photo_bgra.empty()) return;
    router_.on_decoded_frame(crop_to_frame(s->photo_bgra.data(), s->photo_w, s->photo_h,
                                           zoom_, pan_x_, pan_y_, orientation_));
}

static const wchar_t* base_name(const wchar_t* path) {
    const wchar_t* b = path;
    for (const wchar_t* p = path; *p; ++p) if (*p == L'\\' || *p == L'/') b = p + 1;
    return b;
}

// ---- session persistence (remember the setup across restarts) ----

static std::string w2u8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}
static std::wstring u82w(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}
static std::string session_path() {
    wchar_t* base = nullptr; std::string dir = ".";
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &base))) {
        std::wstring d = std::wstring(base) + L"\\Cumalica"; CoTaskMemFree(base);
        CreateDirectoryW(d.c_str(), nullptr);
        dir = w2u8(d);
    }
    return dir + "\\session.json";
}

void MainWindow::save_session() {
    if (restoring_) return;                 // don't write while recreating the saved setup
    using json::Value;
    save_active_settings();                 // fold the active source's live state in first
    Value root = Value::make_object();
    root.set("active", active_);
    root.set("hotkeys_enabled", hotkeys_enabled_);
    json::Array arr;
    for (auto& s : sources_) {
        Value o = Value::make_object();
        const char* kind = s->is_camera ? "camera" : s->clip ? "clip"
                         : s->is_photo ? "photo" : "phone";
        o.set("kind", std::string(kind));
        o.set("name", s->name);
        if (!s->is_photo) {
            o.set("host", s->host); o.set("port", s->port);
            o.set("usb", s->usb); o.set("serial", s->serial);
            o.set("device_id", s->device_id);
        } else {
            o.set("path", w2u8(s->media_path));
        }
        o.set("hk_mods", (int)s->hk_mods); o.set("hk_vk", (int)s->hk_vk);
        const auto& st = s->settings;
        Value g = Value::make_object();
        g.set("torch", st.torch); g.set("af", st.af_continuous);
        g.set("zoom", st.zoom); g.set("pan_x", st.pan_x); g.set("pan_y", st.pan_y);
        g.set("focus", st.focus); g.set("rotation", st.rotation); g.set("mirror", st.mirror);
        g.set("brightness", st.brightness); g.set("contrast", st.contrast);
        g.set("saturation", st.saturation);
        g.set("jitter_on", st.jitter_on); g.set("jitter_ms", st.jitter_ms);
        o.set("settings", g);
        arr.push_back(o);
    }
    root.set("sources", Value(arr));
    std::string text = root.dump();
    if (FILE* f = std::fopen(session_path().c_str(), "wb")) {
        std::fwrite(text.data(), 1, text.size(), f);
        std::fclose(f);
    }
}

void MainWindow::restore_session() {
    FILE* f = std::fopen(session_path().c_str(), "rb");
    if (!f) return;
    restoring_ = true;
    struct Guard { bool& r; ~Guard() { r = false; } } guard{restoring_};
    std::string text; char buf[8192]; size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
    std::fclose(f);
    json::Value root;
    try { root = json::Value::parse(text); } catch (...) { return; }
    if (!root.is_object()) return;

    hotkeys_enabled_ = root["hotkeys_enabled"].as_bool(true);
    SetWindowTextW(hk_toggle_btn_, hotkeys_enabled_ ? L"Hotkeys: On" : L"Hotkeys: Off");

    for (const auto& o : root["sources"].as_array()) {
        std::string kind = o["kind"].as_string("phone");
        size_t before = sources_.size();
        if (kind == "phone")
            add_source(o["host"].as_string("127.0.0.1"), o["port"].as_int(4747),
                       o["usb"].as_bool(false), o["serial"].as_string());
        else if (kind == "camera")
            add_camera(u82w(o["path"].as_string()), widen(o["name"].as_string()));
        else
            add_media_path(u82w(o["path"].as_string()));   // photo or clip
        if (sources_.size() <= before) continue;           // failed to add (e.g. missing file)

        auto& s = sources_.back();
        if (kind == "phone") s->device_id = o["device_id"].as_string();
        const auto& g = o["settings"];
        auto& st = s->settings;
        st.torch = g["torch"].as_bool(); st.af_continuous = g["af"].as_bool(true);
        st.zoom = g["zoom"].as_number(1.0);
        st.pan_x = g["pan_x"].as_number(0.5); st.pan_y = g["pan_y"].as_number(0.5);
        st.focus = g["focus"].as_int(); st.rotation = g["rotation"].as_int();
        st.mirror = g["mirror"].as_bool();
        st.brightness = g["brightness"].as_int();
        st.contrast = g["contrast"].as_int(100); st.saturation = g["saturation"].as_int(100);
        st.jitter_on = g["jitter_on"].as_bool(); st.jitter_ms = g["jitter_ms"].as_int(120);
        UINT mods = (UINT)o["hk_mods"].as_int(), vk = (UINT)o["hk_vk"].as_int();
        if (vk) assign_hotkey((int)sources_.size() - 1, mods, vk);
    }
    int act = root["active"].as_int(-1);
    if (act >= 0 && act < (int)sources_.size()) set_active(act);
    refresh_phone_list();
}

// "Add media": pick an image, animated GIF, or video and add it as a source that lives
// alongside the phones — selectable, hotkey-switchable, with zoom/flip/rotate/adjust.
void MainWindow::add_photo() {
    wchar_t file[MAX_PATH] = {0};
    OPENFILENAMEW ofn{}; ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter =
        L"Media (images, GIFs, video)\0"
        L"*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.mp4;*.mov;*.m4v;*.avi;*.wmv;*.mkv;*.webm;*.flv;*.mpg;*.mpeg;*.3gp;*.ts\0"
        L"All files\0*.*\0";
    ofn.lpstrFile = file; ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    ofn.lpstrTitle = L"Choose a placeholder (image / GIF / video)";
    if (!GetOpenFileNameW(&ofn)) return;
    add_media_path(std::wstring(file));
}

// Add a media file (image / animated GIF / video) by path. Shared by the "Add media"
// button and session restore.
void MainWindow::add_media_path(const std::wstring& wf) {
    std::wstring name(base_name(wf.c_str()));
    std::wstring elow = wf; for (auto& c : elow) c = (wchar_t)towlower(c);
    auto ends = [&](const wchar_t* s) {
        size_t n = wcslen(s);
        return elow.size() >= n && elow.compare(elow.size() - n, n, s) == 0;
    };
    // Animated if it's a video, or a GIF (we let the clip engine loop it).
    bool animated = ends(L".gif") || ends(L".mp4") || ends(L".mov") || ends(L".m4v") ||
                    ends(L".avi") || ends(L".wmv") || ends(L".mkv") || ends(L".webm") ||
                    ends(L".flv") || ends(L".mpg") || ends(L".mpeg") || ends(L".3gp") ||
                    ends(L".ts") || ends(L".asf") || ends(L".mts") || ends(L".m2ts");

    auto ps = std::make_unique<PhoneSource>();
    ps->ui_id = next_ui_id_++;
    ps->is_photo = true;
    ps->connected = true;
    ps->name = std::string(name.begin(), name.end());
    PhoneSource* raw = ps.get();

    if (animated) {
        raw->clip = std::make_unique<ClipSource>();
        // The clip thread emits frames only while raw->active is true; crop for zoom/pan
        // here, then the router mirrors/rotates/adjusts and feeds preview + virtual camera.
        raw->clip->start(wf, [this, raw](const uint8_t* bgra, int w, int h) {
            push_pc_frame(raw, bgra, w, h);
        }, &raw->active);
    } else {
        Bytes bgra; int w = 0, h = 0;
        if (!load_image_bgra(wf, bgra, w, h)) { preview_.set_status("Could not load that file"); return; }
        raw->photo_bgra = std::move(bgra); raw->photo_w = w; raw->photo_h = h;
    }

    raw->media_path = wf;                  // remembered so the setup can be restored
    sources_.push_back(std::move(ps));
    set_active(int(sources_.size()) - 1);
    refresh_phone_list();
    preview_.set_status("Added: " + raw->name);
    save_session();
}

// "Add camera": pop up the list of PC cameras (excluding our own vcam) and add the chosen
// one as a live source with the same zoom/flip/rotate/adjust controls.
void MainWindow::add_camera_menu() {
    auto cams = list_cameras();
    if (cams.empty()) { preview_.set_status("No PC cameras found"); return; }
    HMENU menu = CreatePopupMenu();
    for (size_t i = 0; i < cams.size(); ++i)
        AppendMenuW(menu, MF_STRING, IDC_CAMERA_MENU_BASE + i, cams[i].first.c_str());
    POINT pt; GetCursorPos(&pt);
    int sel = (int)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN, pt.x, pt.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
    if (sel >= IDC_CAMERA_MENU_BASE) {
        size_t idx = (size_t)(sel - IDC_CAMERA_MENU_BASE);
        if (idx < cams.size()) add_camera(cams[idx].second, cams[idx].first);
    }
}

void MainWindow::add_camera(const std::wstring& symlink, const std::wstring& name) {
    for (auto& s : sources_)
        if (s->is_camera && s->media_path == symlink) { preview_.set_status("Camera already added"); return; }
    auto ps = std::make_unique<PhoneSource>();
    ps->ui_id = next_ui_id_++;
    ps->is_photo = true; ps->is_camera = true; ps->connected = true;
    ps->media_path = symlink;
    ps->name = std::string(name.begin(), name.end());
    PhoneSource* raw = ps.get();
    raw->clip = std::make_unique<ClipSource>();
    raw->clip->start_device(symlink, [this, raw](const uint8_t* bgra, int w, int h) {
        push_pc_frame(raw, bgra, w, h);
    }, &raw->active);
    sources_.push_back(std::move(ps));
    set_active(int(sources_.size()) - 1);
    refresh_phone_list();
    preview_.set_status("Added camera: " + raw->name);
    save_session();
}

// Drag on the preview to move the zoomed-in area. fdx/fdy are the drag delta as a
// fraction of the preview size. The pan range shrinks as zoom grows, so divide by
// (zoom-1); the image follows the cursor (grab metaphor).
void MainWindow::on_preview_drag(double fdx, double fdy) {
    if (zoom_ <= 1.01) return;                       // nothing to pan when not zoomed
    const double k = 1.0 / (zoom_ - 1.0);
    // The preview shows the source after mirror + rotation (router order: mirror, then
    // rotate). Map the on-screen drag back onto the source axes so the picture follows the
    // cursor regardless of flip/rotation. cm = how the crop window moves in source space.
    double cmx, cmy;
    switch (((orientation_ % 360) + 360) % 360) {
        case 90:  cmx = -fdy; cmy =  fdx; break;
        case 180: cmx =  fdx; cmy =  fdy; break;
        case 270: cmx =  fdy; cmy = -fdx; break;
        default:  cmx = -fdx; cmy = -fdy; break;     // 0
    }
    if (mirror_on_) cmx = -cmx;                       // undo the horizontal flip
    pan_x_ += cmx * k;
    pan_y_ += cmy * k;
    if (pan_x_ < 0) pan_x_ = 0; if (pan_x_ > 1) pan_x_ = 1;
    if (pan_y_ < 0) pan_y_ = 0; if (pan_y_ > 1) pan_y_ = 1;
    save_active_settings();
    // Throttle on-the-wire updates: a drag fires ~60 moves/sec and flooding the phone
    // with capture-request rebuilds stutters. The final position is flushed on release.
    unsigned long long now = GetTickCount64();
    if (now - last_pan_send_ >= 40) { last_pan_send_ = now; send_zoom_pan(); }
}

void MainWindow::flush_pan() { last_pan_send_ = GetTickCount64(); send_zoom_pan(); }

void MainWindow::on_command(int id) {
    // Mirror + rotation are applied locally in the frame router (instant, no phone
    // round-trip) and act on the active source — so the same action works for any source.
    if (id == IDC_MIRROR) { toggle_mirror(); return; }
    if (id == IDC_ROTATE) { cycle_rotate(); return; }

    // Global mirror/rotate hotkeys: capture a combo, or clear both.
    if (id == IDC_MIRROR_HK) {
        hk_capture_kind_ = 1; capturing_hotkey_ = true; suspend_hotkeys(); SetFocus(hwnd_);
        preview_.set_status("Press a key combo for MIRROR (works for all sources)... Esc cancels");
        return;
    }
    if (id == IDC_ROTATE_HK) {
        hk_capture_kind_ = 2; capturing_hotkey_ = true; suspend_hotkeys(); SetFocus(hwnd_);
        preview_.set_status("Press a key combo for ROTATE (works for all sources)... Esc cancels");
        return;
    }
    if (id == IDC_FX_CLEAR) { clear_fx_hotkeys(); preview_.set_status("Mirror/rotate hotkeys cleared"); return; }

    // Jitter buffer toggle — per active phone (each phone has its own decoder).
    if (id == IDC_JITTER) {
        bool on = SendMessage(jitter_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
        int ms = int(SendMessage(jitter_slider_, 0x0400 /*TBM_GETPOS*/, 0, 0));
        if (auto* s = active_src(); s && s->decoder) s->decoder->set_jitter_buffer(on, ms);
        SetWindowTextW(jitter_check_, on ? L"Smooth (jitter buffer): On"
                                         : L"Smooth (jitter buffer): Off");
        return;
    }

    // Phone management.
    if (id == IDC_ADD_PHOTO) { add_photo(); return; }
    if (id == IDC_ADD_CAMERA) { add_camera_menu(); return; }
    if (id == IDC_HK_TOGGLE) {
        hotkeys_enabled_ = !hotkeys_enabled_;
        SetWindowTextW(hk_toggle_btn_, hotkeys_enabled_ ? L"Hotkeys: On" : L"Hotkeys: Off");
        preview_.set_status(hotkeys_enabled_ ? "Hotkeys enabled" : "Hotkeys disabled");
        save_session();
        return;
    }
    if (id >= IDC_CAMERA_MENU_BASE) { /* handled in WM_COMMAND via menu */ return; }
    if (id == IDC_REMOVE) { if (active_ >= 0) remove_source(active_); return; }
    if (id == IDC_SET_HOTKEY) { on_set_hotkey_clicked(); return; }
    if (id == IDC_SCRCPY) {
        // Mirror + control the active phone's screen. Pick the adb serial for the phone
        // the user selected, so switching works the same over USB and Wi-Fi:
        //  - USB:   use this phone's stored adb serial.
        //  - Wi-Fi: match the phone's IP against wireless-debugging adb devices (ip:port).
        // Falls back to the first adb device if there's no match. Works even when the
        // Cumalica phone app isn't running — tap through scrcpy to open and Start it.
        auto serials = adb_list_serials();
        std::string serial;
        auto match_wifi = [&](const std::string& host) {
            for (const auto& sn : serials) if (sn.rfind(host + ":", 0) == 0) return sn;
            return std::string{};
        };
        if (auto* s = active_src(); s) {
            if (s->usb && !s->serial.empty()) {
                serial = s->serial;
            } else if (!s->host.empty()) {
                serial = match_wifi(s->host);                 // already wireless-connected?
                if (serial.empty()) {
                    // Not in adb yet — establish the wireless-debugging connection: first via
                    // adb's mDNS discovery (Android 11+ Wireless Debugging, once paired), then
                    // the legacy tcpip port 5555 (after a one-time `adb tcpip 5555` over USB).
                    preview_.set_status("Connecting to phone over wireless debugging...");
                    if (adb_connect_mdns(s->host) || adb_connect(s->host, 5555)) {
                        serials = adb_list_serials();
                        serial = match_wifi(s->host);
                    }
                }
            }
        }
        // Last-resort fallback only when it can't be the WRONG phone: exactly one adb device
        // and it isn't some other source's USB phone. (Never grab the wired phone for the
        // wireless one — that was the bug.)
        if (serial.empty() && serials.size() == 1) {
            bool other_phone = false;
            for (auto& src : sources_)
                if (src.get() != active_src() && src->usb && src->serial == serials[0]) other_phone = true;
            if (!other_phone) serial = serials[0];
        }
        if (serial.empty()) {
            auto* s = active_src();
            preview_.set_status((s && !s->usb)
                ? "Can't reach THIS phone in adb (it's a different device than your wired one). "
                  "Pair it via Wireless debugging, or once via USB run 'adb tcpip 5555', then retry."
                : "No phone in adb — connect USB (debugging) or wireless debugging");
        } else if (!launch_scrcpy(serial, adb_exe_path())) {
            preview_.set_status("scrcpy not found - put scrcpy.exe next to this app or on Desktop");
        } else {
            preview_.set_status("Opening phone screen (scrcpy)...");
        }
        return;
    }

    // Image adjustments — applied locally to the decoded frame (preview + vcam).
    switch (id) {
        case IDC_BRIGHT_DN:   router_.adjust_brightness(-8);  update_image_label(); return;
        case IDC_BRIGHT_UP:   router_.adjust_brightness(8);   update_image_label(); return;
        case IDC_CONTRAST_DN: router_.adjust_contrast(-8);    update_image_label(); return;
        case IDC_CONTRAST_UP: router_.adjust_contrast(8);     update_image_label(); return;
        case IDC_SAT_DN:      router_.adjust_saturation(-10); update_image_label(); return;
        case IDC_SAT_UP:      router_.adjust_saturation(10);  update_image_label(); return;
        case IDC_IMG_RESET:   router_.reset_image();          update_image_label(); return;
        default: break;
    }

    SetParams p;
    switch (id) {
        case IDC_TORCH:
            torch_on_ = !torch_on_;
            p.torch = torch_on_;
            SetWindowTextW(torch_btn_, torch_on_ ? L"Flashlight: On" : L"Flashlight: Off");
            break;
        case IDC_AUTOFOCUS:
            af_on_ = !af_on_;
            p.af_continuous = af_on_;
            SetWindowTextW(af_btn_, af_on_ ? L"Autofocus: On" : L"Autofocus: Off");
            EnableWindow(focus_slider_, !af_on_);   // manual focus only when AF off
            if (!af_on_) {
                // Apply the slider's current position as the starting manual focus.
                p.focus_distance =
                    SendMessage(focus_slider_, 0x0400 /*TBM_GETPOS*/, 0, 0) / 100.0;
            }
            break;
        case IDC_ZOOMIN:
            zoom_ = zoom_ + 0.5 > 8.0 ? 8.0 : zoom_ + 0.5;
            p.zoom = zoom_; p.pan_x = pan_x_; p.pan_y = pan_y_;
            break;
        case IDC_ZOOMOUT:
            zoom_ = zoom_ - 0.5 < 1.0 ? 1.0 : zoom_ - 0.5;
            if (zoom_ <= 1.0) { pan_x_ = 0.5; pan_y_ = 0.5; }   // recenter when un-zoomed
            p.zoom = zoom_; p.pan_x = pan_x_; p.pan_y = pan_y_;
            break;
        default:
            return;
    }
    if (auto* sess = asess()) sess->set_params(p);
    preview_.set_pannable(zoom_ > 1.01);   // drag-to-pan only makes sense when zoomed in
}

// Temporarily unregister every phone's global hotkey (keeping hk_mods/hk_vk) so that
// during capture the keys reach us as normal keystrokes — letting you reuse/replace a
// combo and stopping a hotkey press from switching phones mid-capture.
void MainWindow::suspend_hotkeys() {
    // No-op now: the low-level hook is gated by capturing_hotkey_, so the combo being
    // assigned reaches our WM_KEYDOWN without firing any action (and never gets eaten).
}

// Begin capturing the next key combo to (re)assign as the selected phone's switch
// hotkey. Pressing "Set hotkey" again re-enters this and overwrites the current one.
void MainWindow::on_set_hotkey_clicked() {
    if (active_ < 0) { preview_.set_status("Add/select a phone first"); return; }
    hotkey_target_ = active_;          // remember the phone, even if a key changes it
    suspend_hotkeys();                 // so the new combo isn't swallowed by an old hotkey
    capturing_hotkey_ = true;
    SetFocus(hwnd_);
    preview_.set_status("Press a key combo (e.g. Ctrl+Alt+1) to assign to this phone... Esc cancels");
}

void MainWindow::update_image_label() {
    wchar_t buf[64];
    swprintf(buf, 64, L"Image  B:%d  C:%d%%  S:%d%%",
             router_.brightness(), router_.contrast(), router_.saturation());
    SetWindowTextW(img_label_, buf);
}

void MainWindow::update_status() {
    // Per-phone auto-reconnect: each phone we want connected but isn't, and isn't already
    // mid-attempt, retries once its backoff elapses.
    unsigned long long now = GetTickCount64();
    for (auto& ps : sources_) {
        if (ps->want_connected && !ps->connected && !ps->connecting && now >= ps->retry_at)
            start_source(ps.get());
    }

    int frames = preview_.take_frame_count();
    double fps = frames / 0.5;   // timer is 500 ms

    int connectedCount = 0;
    for (auto& ps : sources_) if (ps->connected) ++connectedCount;

    std::wstring s = L" ";
    auto* a = active_src();
    if (a && a->session && a->session->state() == SessionState::Streaming) {
        auto sp = a->session->stream_params();
        wchar_t bat[32] = L"";
        if (a->battery >= 0)
            swprintf(bat, 32, L"  |  battery %d%%%ls", a->battery, a->charging ? L" (charging)" : L"");
        wchar_t buf[300];
        swprintf(buf, 300, L"%ls  |  %dx%d  |  %.0f fps  |  zoom %.1fx%ls  |  %d phone(s)",
                 elide(widen(a->name)).c_str(),
                 preview_.frame_width() ? preview_.frame_width() : sp.width,
                 preview_.frame_height() ? preview_.frame_height() : sp.height,
                 fps, zoom_, bat, (int)sources_.size());
        s += buf;
    } else if (a && a->is_photo) {
        render_active_photo();   // still image: keep the virtual camera fed (no-op for clips)
        int W = a->clip ? a->clip->width() : a->photo_w;
        int H = a->clip ? a->clip->height() : a->photo_h;
        wchar_t buf[260];
        swprintf(buf, 260, L"%ls  |  %ls %dx%d  |  zoom %.1fx  |  %d source(s)",
                 elide(widen(a->name)).c_str(),
                 a->is_camera ? L"camera" : a->clip ? L"video" : L"photo",
                 W, H, zoom_, (int)sources_.size());
        s += buf;
    } else if (a && a->connecting) {
        s += L"Connecting to " + elide(widen(a->name)) + L"...";
    } else if (sources_.empty()) {
        s += L"No phones. Click Add phone (USB) or enter an IP / Find phone (Wi-Fi).";
    } else {
        s += L"Selected phone not streaming.";
    }
    SetWindowTextW(status_bar_, s.c_str());
}

LRESULT MainWindow::handle(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SIZE:
            layout();
            return 0;
        case WM_TIMER:
            update_status();
            return 0;
        case WM_HSCROLL: {
            HWND bar = (HWND)lp;
            if (bar == focus_slider_) {
                auto* sess = asess();
                if (!af_on_ && sess && sess->state() == SessionState::Streaming) {
                    SetParams p;
                    p.focus_distance = SendMessage(focus_slider_, 0x0400, 0, 0) / 100.0;
                    sess->set_params(p);
                }
            } else if (bar == jitter_slider_) {
                int ms = int(SendMessage(jitter_slider_, 0x0400, 0, 0));
                wchar_t buf[32]; swprintf(buf, 32, L"Buffer: %d ms", ms);
                SetWindowTextW(jitter_label_, buf);
                if (SendMessage(jitter_check_, BM_GETCHECK, 0, 0) == BST_CHECKED)
                    if (auto* s = active_src(); s && s->decoder) s->decoder->set_jitter_buffer(true, ms);
            }
            save_active_settings();   // remember slider positions for the active phone
            refresh_active_output();
            return 0;
        }
        case WM_KEYDOWN: {
            // Hotkey capture: assign the pressed combo to the active phone.
            if (capturing_hotkey_) {
                UINT vk = (UINT)wp;
                if (vk == VK_ESCAPE) {
                    capturing_hotkey_ = false; hk_capture_kind_ = 0;
                    register_all_hotkeys();   // restore the ones we suspended
                    preview_.set_status("Hotkey unchanged");
                    return 0;
                }
                if (vk == VK_CONTROL || vk == VK_SHIFT || vk == VK_MENU ||
                    vk == VK_LWIN || vk == VK_RWIN) return 0;   // wait for the non-modifier key
                UINT mods = 0;
                if (GetKeyState(VK_CONTROL) & 0x8000) mods |= MOD_CONTROL;
                if (GetKeyState(VK_SHIFT) & 0x8000) mods |= MOD_SHIFT;
                if (GetKeyState(VK_MENU) & 0x8000) mods |= MOD_ALT;
                if ((GetKeyState(VK_LWIN) & 0x8000) || (GetKeyState(VK_RWIN) & 0x8000)) mods |= MOD_WIN;
                // Modifiers are optional — a bare key works too. Note: a no-modifier
                // global hotkey reserves that key system-wide while the app runs (you
                // won't be able to type it elsewhere), so a function key works best.
                capturing_hotkey_ = false;
                register_all_hotkeys();             // re-register the others we suspended
                if (hk_capture_kind_ == 1) {
                    assign_mirror_hotkey(mods, vk);
                    preview_.set_status("Mirror hotkey set");
                } else if (hk_capture_kind_ == 2) {
                    assign_rotate_hotkey(mods, vk);
                    preview_.set_status("Rotate hotkey set");
                } else {
                    assign_hotkey(hotkey_target_, mods, vk);   // set/replace this phone's
                    preview_.set_status("Hotkey assigned to this phone");
                }
                hk_capture_kind_ = 0;
            }
            return 0;
        }
        case WM_APP_HOTKEY: {
            // Posted from the keyboard-hook thread. kind: 1 = mirror, 2 = rotate, else switch
            // to the source with ui_id == lParam. These act on the active source.
            int kind = (int)wp;
            if (kind == 1) { toggle_mirror(); return 0; }
            if (kind == 2) { cycle_rotate(); return 0; }
            int idx = index_of_ui_id((int)lp);
            if (idx >= 0) set_active(idx);
            return 0;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp), code = HIWORD(wp);
            if (id == IDC_CONNECT && code == BN_CLICKED) on_connect_clicked();
            else if (id == IDC_DISCOVER && code == BN_CLICKED) on_discover_clicked();
            else if (id == IDC_CAMERA && code == CBN_SELCHANGE) on_camera_changed();
            else if (id == IDC_PHONES && code == CBN_SELCHANGE)
                set_active((int)SendMessage(phones_combo_, CB_GETCURSEL, 0, 0));
            else if (id == IDC_RES && code == CBN_SELCHANGE) on_quality_changed();
            else if (code == BN_CLICKED) {
                on_command(id);
                save_active_settings();   // keep the active phone's record in sync live
                refresh_active_output();  // re-render a photo with any new flip/rotate/adjust
            }
            return 0;
        }
        case WM_APP_READY: {   // wp = ui_id, lp = ok
            int idx = index_of_ui_id((int)wp);
            if (idx < 0) return 0;
            auto& ps = sources_[idx];
            ps->connecting = false;
            if (lp == 1 && ps->want_connected) {
                ps->connected = true;
                // Duplicate guard: the phone serves one PC client at a time, so the SAME
                // device added twice (e.g. the same phone reachable over both USB and Wi-Fi)
                // would have its two sources fight and reconnect forever. If another source
                // is the same device_id, drop one — prefer keeping the wireless connection
                // and removing the USB duplicate (same type: drop this newcomer).
                if (!ps->device_id.empty()) {
                    for (size_t j = 0; j < sources_.size(); ++j) {
                        if ((int)j == idx) continue;
                        if (sources_[j]->device_id != ps->device_id) continue;
                        int rm = (sources_[idx]->usb && !sources_[j]->usb) ? idx
                               : (!sources_[idx]->usb && sources_[j]->usb) ? (int)j : idx;
                        preview_.set_status(sources_[rm]->name +
                            ": already added on the other connection — dropped the duplicate");
                        remove_source(rm);
                        return 0;
                    }
                }
                // Restore a remembered hotkey for this device on first successful connect.
                if (!ps->hk_vk && !ps->device_id.empty()) {
                    HotkeyEntry e;
                    if (hkstore_.get(ps->device_id, e) && e.vk)
                        assign_hotkey(idx, e.mods, e.vk);
                }
                resend_phone_settings(ps.get());   // restore this phone's saved settings
                if (idx == active_) { set_connected_ui(true); refresh_cameras(); apply_active_settings(); }
                refresh_phone_list();
                preview_.set_status(ps->name + ": " + (H264Decoder::available()
                                    ? "streaming" : "connected (no decoder built)"));
            } else if (ps->want_connected) {
                ps->connected = false;
                ps->retry_at = GetTickCount64() + 2000;   // retry this phone shortly
                refresh_phone_list();
            }
            return 0;
        }
        case WM_APP_CAMERAS: {
            int idx = index_of_ui_id((int)wp);
            if (idx == active_) refresh_cameras();
            if (idx >= 0) { sources_[idx]->connected = true; refresh_phone_list(); }
            return 0;
        }
        case WM_APP_BATTERY:
            // Don't rebuild the list while the dropdown is open (would close it).
            if (!SendMessage(phones_combo_, CB_GETDROPPEDSTATE, 0, 0)) refresh_phone_list();
            return 0;
        case WM_APP_DISCONNECT: {
            int idx = index_of_ui_id((int)wp);
            if (idx < 0) return 0;
            auto& ps = sources_[idx];
            ps->connected = false;
            if (ps->want_connected) ps->retry_at = GetTickCount64() + 1500;   // auto-reconnect
            if (idx == active_) set_connected_ui(false);
            refresh_phone_list();
            return 0;
        }
        case WM_APP_DISCOVERED: {
            EnableWindow(discover_btn_, TRUE);
            SetWindowTextW(discover_btn_, L"Find phone");
            if (wp == 1) {                       // USB device(s) present
                SendMessage(usb_check_, BM_SETCHECK, BST_CHECKED, 0);
                on_connect_clicked();            // adds all connected USB phones
                return 0;
            }
            std::vector<DiscoveredPhone> phones;
            { std::lock_guard<std::mutex> lk(discovered_mtx_); phones = discovered_; }
            if (phones.empty()) {
                preview_.set_status("No phone found - check the phone app is running, same Wi-Fi");
            } else {
                SendMessage(usb_check_, BM_SETCHECK, BST_UNCHECKED, 0);
                for (const auto& p : phones) add_source(p.ip, p.port, false, "");
            }
            return 0;
        }
        case WM_DESTROY:
            save_session();        // remember the current setup for next launch
            stop_key_hook();
            KillTimer(hwnd_, 1);
            if (discover_thread_.joinable()) discover_thread_.join();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProc(hwnd_, msg, wp, lp);
}

LRESULT CALLBACK MainWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    MainWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCT*>(lp);
        self = reinterpret_cast<MainWindow*>(cs->lpCreateParams);
        SetWindowLongPtr(hwnd, GWLP_USERDATA, (LONG_PTR)self);
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<MainWindow*>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
    }
    if (self) return self->handle(msg, wp, lp);
    return DefWindowProc(hwnd, msg, wp, lp);
}

} // namespace cumalica
