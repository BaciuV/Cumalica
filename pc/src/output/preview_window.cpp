#include "preview_window.h"
#include <windowsx.h>
#include <algorithm>

namespace cumalica {

static const wchar_t* kPreviewClass = L"CumalicaPreview";

PreviewWindow::~PreviewWindow() {
    if (hwnd_) DestroyWindow(hwnd_);
}

bool PreviewWindow::create(HWND parent, int x, int y, int w, int h) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc{};
        wc.style = CS_DBLCLKS;                  // deliver WM_LBUTTONDBLCLK
        wc.lpfnWndProc = &PreviewWindow::WndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
        wc.lpszClassName = kPreviewClass;
        RegisterClassW(&wc);
        registered = true;
    }
    hwnd_ = CreateWindowExW(0, kPreviewClass, L"", WS_CHILD | WS_VISIBLE | WS_BORDER,
                            x, y, w, h, parent, nullptr,
                            GetModuleHandleW(nullptr), this);
    return hwnd_ != nullptr;
}

void PreviewWindow::move(int x, int y, int w, int h) {
    if (hwnd_) MoveWindow(hwnd_, x, y, w, h, TRUE);
}

void PreviewWindow::set_status(const std::string& text) {
    {
        std::lock_guard<std::mutex> lk(mtx_);
        status_ = text;
        has_frame_ = false;
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void PreviewWindow::on_decoded_frame(const DecodedFrame& frame) {
    if (frame.format != PixelFormat::BGRA) return;   // preview expects BGRA
    {
        std::lock_guard<std::mutex> lk(mtx_);
        frame_ = frame.data;
        fw_ = frame.width;
        fh_ = frame.height;
        has_frame_ = true;
    }
    frame_count_.fetch_add(1);
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void PreviewWindow::paint(HDC hdc, const RECT& rc) {
    int cw = rc.right - rc.left, ch = rc.bottom - rc.top;

    std::lock_guard<std::mutex> lk(mtx_);
    if (!has_frame_ || frame_.empty()) {
        // Centered status text on black.
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(200, 200, 200));
        std::wstring w(status_.begin(), status_.end());
        RECT t = rc;
        DrawTextW(hdc, w.c_str(), -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        return;
    }

    // Aspect-preserving letterbox.
    double scale = std::min(double(cw) / fw_, double(ch) / fh_);
    int dw = std::max(1, int(fw_ * scale));
    int dh = std::max(1, int(fh_ * scale));
    int dx = (cw - dw) / 2, dy = (ch - dh) / 2;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = fw_;
    bmi.bmiHeader.biHeight = -fh_;          // negative = top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    SetStretchBltMode(hdc, HALFTONE);
    SetBrushOrgEx(hdc, 0, 0, nullptr);
    StretchDIBits(hdc, dx, dy, dw, dh, 0, 0, fw_, fh_,
                  frame_.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);
}

LRESULT CALLBACK PreviewWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCT*>(lp);
        SetWindowLongPtr(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
    }
    auto* self = reinterpret_cast<PreviewWindow*>(GetWindowLongPtr(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_SETCURSOR:
            // Show the move cursor only when zoomed in (panning available); otherwise the
            // normal arrow. (Only for the client area; let the frame use defaults.)
            if (self && LOWORD(lp) == HTCLIENT) {
                SetCursor(LoadCursor(nullptr, self->pannable_.load() ? IDC_SIZEALL : IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_LBUTTONDOWN:
            if (self && self->pannable_.load()) {   // only drag-to-pan while zoomed in
                self->dragging_ = true;
                self->drag_last_ = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                SetCapture(hwnd);
            }
            return 0;
        case WM_LBUTTONDBLCLK:
            if (self && self->on_reset_) self->on_reset_();   // reset zoom/pan
            return 0;
        case WM_MOUSEMOVE:
            if (self && self->dragging_ && self->pannable_.load() && self->on_drag_) {
                POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                RECT rc; GetClientRect(hwnd, &rc);
                int w = rc.right ? rc.right : 1, h = rc.bottom ? rc.bottom : 1;
                self->on_drag_(double(p.x - self->drag_last_.x) / w,
                               double(p.y - self->drag_last_.y) / h);
                self->drag_last_ = p;
            }
            return 0;
        case WM_LBUTTONUP:
            if (self && self->dragging_) {
                self->dragging_ = false;
                ReleaseCapture();
                if (self->on_drag_end_) self->on_drag_end_();   // flush final pan
            }
            return 0;
        case WM_ERASEBKGND:
            return 1;                       // avoid flicker; we paint everything
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc; GetClientRect(hwnd, &rc);
            // Double buffer to avoid flicker.
            HDC mem = CreateCompatibleDC(hdc);
            HBITMAP bmp = CreateCompatibleBitmap(hdc, rc.right, rc.bottom);
            HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
            FillRect(mem, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
            if (self) self->paint(mem, rc);
            BitBlt(hdc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteObject(bmp);
            DeleteDC(mem);
            EndPaint(hwnd, &ps);
            return 0;
        }
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

} // namespace cumalica
