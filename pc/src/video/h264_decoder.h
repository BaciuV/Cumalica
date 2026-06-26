// H.264 Annex-B decoder. Implemented with FFmpeg (libavcodec) when CUMALICA_USE_FFMPEG
// is defined; otherwise a stub that reports it is unavailable.
//
// It is an IVideoSink (receives encoded access units from the session) and forwards
// DecodedFrames to an IFrameConsumer (preview / virtual camera).
#pragma once
#include <memory>
#include "video_sink.h"

namespace cumalica {

class H264Decoder : public IVideoSink {
public:
    explicit H264Decoder(IFrameConsumer* consumer);
    ~H264Decoder() override;

    // True if a real decoder backend was compiled in.
    static bool available();

    // Jitter buffer: when enabled, decoded frames are held and played out at a steady
    // cadence (paced by their timestamps) to absorb network jitter — smoother picture
    // at the cost of `delay_ms` extra latency. Disabled = render immediately (lowest
    // latency, current default). Toggleable live.
    void set_jitter_buffer(bool enabled, int delay_ms = 120);

    void on_video_config(const VideoConfig& cfg) override;
    void on_encoded_frame(const Bytes& annexb, uint32_t pts_ms, bool keyframe) override;
    void on_video_stopped() override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    IFrameConsumer* consumer_;
};

} // namespace cumalica
