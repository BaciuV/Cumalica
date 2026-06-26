// Plays a placeholder *animated* media file (video via Media Foundation, or animated GIF
// via GDI+) as a looping BGRA frame source. Static images don't use this — they load once
// into the source's photo buffer. A background playback thread decodes frames, loops at
// the end, and emits each frame through on_frame while *active points to true (so only the
// selected source feeds the virtual camera). Zoom/pan/mirror/rotate are applied downstream.
#pragma once
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <cstdint>

namespace cumalica {

class ClipSource {
public:
    using FrameFn = std::function<void(const uint8_t* bgra, int w, int h)>;

    ~ClipSource();

    // Begin looping playback of `path` on a background thread. `active` gates output:
    // frames are only emitted (via on_frame) while *active is true; otherwise the thread
    // idles. Returns false if the file couldn't be opened as video or GIF.
    bool start(const std::wstring& path, FrameFn on_frame, std::atomic<bool>* active);
    // Live PC camera / capture device, opened by its Media Foundation symbolic link.
    bool start_device(const std::wstring& symlink, FrameFn on_frame, std::atomic<bool>* active);
    void stop();

    // True once the first frame has been decoded (dimensions known).
    bool ready() const { return ready_.load(); }
    int width() const { return w_.load(); }
    int height() const { return h_.load(); }

    // Copy of the most recently decoded frame, so the UI can re-render it instantly when a
    // transform (e.g. rotation) changes instead of waiting for the next decoded frame.
    bool last_frame(std::vector<uint8_t>& out, int& w, int& h);

private:
    void run_video(std::wstring path);     // Media Foundation file backend
    void run_gif(std::wstring path);       // GDI+ animated-GIF backend
    void run_camera(std::wstring symlink); // Media Foundation live capture device
    static bool is_video_ext(const std::wstring& path);

    FrameFn on_frame_;
    std::atomic<bool>* active_ = nullptr;
    std::atomic<bool> stop_{false};
    std::atomic<bool> ready_{false};
    std::atomic<int> w_{0}, h_{0};
    std::mutex last_mtx_;
    std::vector<uint8_t> last_;        // last decoded frame (BGRA)
    int last_w_ = 0, last_h_ = 0;
    void cache_last(const uint8_t* bgra, int w, int h);
    std::thread thread_;
};

// Lists the PC's video capture devices as (friendly name, MF symbolic link), excluding
// Cumalica's own virtual camera (to avoid a feedback loop).
std::vector<std::pair<std::wstring, std::wstring>> list_cameras();

} // namespace cumalica
