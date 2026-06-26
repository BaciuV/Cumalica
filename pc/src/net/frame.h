// Wire frame definition — see docs/PROTOCOL.md §2 and §3.
#pragma once
#include <cstdint>
#include "../common/byte_buffer.h"

namespace cumalica {

// Message types (PROTOCOL.md §3).
enum class MsgType : uint8_t {
    Hello       = 0x01,
    HelloAck    = 0x02,
    CameraList  = 0x03,
    SetCamera   = 0x04,
    SetParams   = 0x05,
    Status      = 0x06,
    Error       = 0x07,
    Ping        = 0x08,
    Pong        = 0x09,
    Bye         = 0x0A,
    VideoConfig = 0x20,
    VideoFrame  = 0x21,
};

namespace frame_flags {
    constexpr uint8_t Keyframe = 0x01;
}

constexpr uint8_t  kMagic0 = 'P';
constexpr uint8_t  kMagic1 = 'C';
constexpr size_t   kHeaderSize = 12;
constexpr uint32_t kMaxPayload = 16u * 1024 * 1024; // 16 MiB cap (PROTOCOL.md §2)

struct FrameHeader {
    MsgType  type;
    uint8_t  flags = 0;
    uint32_t payload_len = 0;
    uint32_t stamp = 0;        // control: seq; video: pts ms

    bool keyframe() const { return (flags & frame_flags::Keyframe) != 0; }
};

// A fully parsed frame: header + payload bytes.
struct Frame {
    FrameHeader header;
    Bytes payload;
};

// Serializes header+payload into a contiguous buffer ready to send.
inline Bytes encode_frame(MsgType type, uint8_t flags, uint32_t stamp, const Bytes& payload) {
    Bytes out;
    out.reserve(kHeaderSize + payload.size());
    ByteWriter w(out);
    w.u8(kMagic0);
    w.u8(kMagic1);
    w.u8(static_cast<uint8_t>(type));
    w.u8(flags);
    w.u32(static_cast<uint32_t>(payload.size()));
    w.u32(stamp);
    w.raw(payload);
    return out;
}

} // namespace cumalica
