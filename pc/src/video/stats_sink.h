// A no-decode IVideoSink that just measures the incoming stream. Lets you validate
// the phone-side encoder/transport before the FFmpeg decoder is wired up.
#pragma once
#include <atomic>
#include <chrono>
#include "../common/log.h"
#include "video_sink.h"

namespace cumalica {

class StreamStatsSink : public IVideoSink {
public:
    void on_video_config(const VideoConfig& cfg) override {
        LOGI("video", "stream config: %s %dx%d @%dfps (camera %s)",
             cfg.codec.c_str(), cfg.width, cfg.height, cfg.fps, cfg.camera_id.c_str());
        frames_ = 0;
        keyframes_ = 0;
        bytes_ = 0;
        start_ = std::chrono::steady_clock::now();
    }

    void on_encoded_frame(const Bytes& annexb, uint32_t /*pts_ms*/, bool keyframe) override {
        ++frames_;
        if (keyframe) ++keyframes_;
        bytes_ += annexb.size();

        auto now = std::chrono::steady_clock::now();
        double secs = std::chrono::duration<double>(now - start_).count();
        if (secs >= 2.0) {
            double fps = frames_ / secs;
            double mbps = (bytes_ * 8.0 / 1e6) / secs;
            LOGI("video", "%.1f fps, %.2f Mbps, %llu keyframes",
                 fps, mbps, (unsigned long long)keyframes_);
            frames_ = 0; keyframes_ = 0; bytes_ = 0; start_ = now;
        }
    }

    void on_video_stopped() override { LOGI("video", "stream stopped"); }

private:
    std::atomic<uint64_t> frames_{0}, keyframes_{0}, bytes_{0};
    std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
};

} // namespace cumalica
