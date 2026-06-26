// A Win32 child window that displays decoded BGRA frames (the live video panel).
// Implements IFrameConsumer so the decoder can push frames straight to it.
#pragma once
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <windows.h>
#include "../video/video_sink.h"

namespace cumalica {

class PreviewWindow : public IFrameConsumer {
public:
    PreviewWindow() = default;
    ~PreviewWindow() override;

    // Creates the child window inside `parent`. Returns false on failure.
    bool create(HWND parent, int x, int y, int w, int h);
    void move(int x, int y, int w, int h);
    HWND hwnd() const { return hwnd_; }

    // Text shown when there is no video yet (e.g. "Waiting for video…").
    void set_status(const std::string& text);

    // IFrameConsumer — called from the decoder/session thread.
    void on_decoded_frame(const DecodedFrame& frame) override;

    // Frames received since the last call (for an fps readout).
    int take_frame_count() { return frame_count_.exchange(0); }
    int frame_width() const { return fw_; }
    int frame_height() const { return fh_; }

    // Called while the user drags inside the preview, with the drag delta as a fraction
    // of the preview size (used to pan the zoomed-in area).
    void set_drag_callback(std::function<void(double, double)> cb) { on_drag_ = std::move(cb); }
    // Called once when the drag ends (to flush the final pan position).
    void set_drag_end_callback(std::function<void()> cb) { on_drag_end_ = std::move(cb); }
    // Called on double-click (used to reset zoom/pan).
    void set_reset_callback(std::function<void()> cb) { on_reset_ = std::move(cb); }
    // Panning (drag + the move cursor) is only enabled while zoomed in.
    void set_pannable(bool b) { pannable_.store(b); }

private:
    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
    void paint(HDC hdc, const RECT& rc);

    HWND hwnd_ = nullptr;
    std::function<void(double, double)> on_drag_;
    std::function<void()> on_drag_end_;
    std::function<void()> on_reset_;
    std::atomic<bool> pannable_{false};
    bool dragging_ = false;
    POINT drag_last_{};
    std::mutex mtx_;
    Bytes frame_;                 // latest BGRA frame
    int fw_ = 0, fh_ = 0;
    bool has_frame_ = false;
    std::string status_ = "Not connected";
    std::atomic<int> frame_count_{0};
};

} // namespace cumalica
