// Where decoded/encoded video goes. The session pushes encoded H.264 access units
// here; an implementation decodes and forwards to the preview + virtual camera.
#pragma once
#include <cstdint>
#include "../common/byte_buffer.h"
#include "../protocol/messages.h"

namespace cumalica {

// A decoded frame in a GPU/CPU-friendly layout. For now NV12 or BGRA, described
// by `format`. The virtual camera / preview consume this.
enum class PixelFormat { Unknown, NV12, I420, BGRA };

struct DecodedFrame {
    PixelFormat format = PixelFormat::Unknown;
    int width = 0;
    int height = 0;
    uint32_t pts_ms = 0;
    Bytes data;          // tightly packed planes per `format`
};

// Consumes decoded frames (preview window, virtual camera).
class IFrameConsumer {
public:
    virtual ~IFrameConsumer() = default;
    virtual void on_decoded_frame(const DecodedFrame& frame) = 0;
};

// Consumes the encoded H.264 stream from the session and decodes it.
class IVideoSink {
public:
    virtual ~IVideoSink() = default;

    // Called when the stream (re)starts — e.g. after a camera switch.
    virtual void on_video_config(const VideoConfig& cfg) = 0;

    // Called for every encoded access unit (Annex-B). `keyframe` true on IDR.
    virtual void on_encoded_frame(const Bytes& annexb, uint32_t pts_ms, bool keyframe) = 0;

    // Stream stopped (disconnect / camera teardown).
    virtual void on_video_stopped() {}
};

} // namespace cumalica
