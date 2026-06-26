// Sits between the decoder and the outputs (preview + virtual camera). Applies
// optional mirroring (horizontal flip) and fans each frame out to all consumers.
#pragma once
#include <atomic>
#include <mutex>
#include <vector>
#include "../video/video_sink.h"

namespace cumalica {

class FrameRouter : public IFrameConsumer {
public:
    void add(IFrameConsumer* c) {
        std::lock_guard<std::mutex> lk(mtx_);
        consumers_.push_back(c);
    }

    void set_mirror(bool on) { mirror_.store(on); }
    bool mirror() const { return mirror_.load(); }

    // Rotation is applied locally (like mirror) so it's instant and consistent across
    // both the preview and the virtual camera. degrees is normalized to 0/90/180/270.
    void set_rotation(int degrees) { rotation_.store(((degrees % 360) + 360) % 360); }
    int rotation() const { return rotation_.load(); }

    // Image adjustments (applied to the decoded frame -> preview + virtual camera).
    // brightness: -100..100 (0 = none); contrast/saturation: percent, 100 = none.
    void adjust_brightness(int d) { brightness_.store(clampi(brightness_.load() + d, -100, 100)); }
    void adjust_contrast(int d)   { contrast_.store(clampi(contrast_.load() + d, 20, 300)); }
    void adjust_saturation(int d) { saturation_.store(clampi(saturation_.load() + d, 0, 300)); }
    void reset_image() { brightness_.store(0); contrast_.store(100); saturation_.store(100); }
    // Absolute setters (for restoring a phone's saved image settings).
    void set_brightness(int v) { brightness_.store(clampi(v, -100, 100)); }
    void set_contrast(int v)   { contrast_.store(clampi(v, 20, 300)); }
    void set_saturation(int v) { saturation_.store(clampi(v, 0, 300)); }
    int brightness() const { return brightness_.load(); }
    int contrast() const { return contrast_.load(); }
    int saturation() const { return saturation_.load(); }

    void on_decoded_frame(const DecodedFrame& frame) override {
        const DecodedFrame* out = &frame;
        DecodedFrame mirrored, rotated, adjusted;
        const bool bgra = frame.format == PixelFormat::BGRA && !frame.data.empty();
        if (mirror_.load() && bgra) {
            mirrored = mirror_bgra(*out);
            out = &mirrored;
        }
        const int rot = rotation_.load();
        if (rot != 0 && out->format == PixelFormat::BGRA && !out->data.empty()) {
            rotated = rotate_bgra(*out, rot);
            out = &rotated;
        }
        if (adjustments_active() && out->format == PixelFormat::BGRA && !out->data.empty()) {
            adjusted = adjust_bgra(*out);
            out = &adjusted;
        }
        std::lock_guard<std::mutex> lk(mtx_);
        for (auto* c : consumers_) c->on_decoded_frame(*out);
    }

private:
    static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
    bool adjustments_active() const {
        return brightness_.load() != 0 || contrast_.load() != 100 || saturation_.load() != 100;
    }

    // Apply brightness + contrast (per-channel LUT) and saturation (toward luma).
    DecodedFrame adjust_bgra(const DecodedFrame& f) const {
        DecodedFrame r;
        r.format = f.format; r.width = f.width; r.height = f.height; r.pts_ms = f.pts_ms;
        r.data = f.data;                      // copy, then transform in place
        const int bright = brightness_.load();
        const double c = contrast_.load() / 100.0;
        const double s = saturation_.load() / 100.0;
        const bool doSat = saturation_.load() != 100;
        uint8_t lut[256];
        for (int i = 0; i < 256; ++i) {
            int v = int((i - 128) * c + 128.0 + bright + 0.5);
            lut[i] = uint8_t(v < 0 ? 0 : (v > 255 ? 255 : v));
        }
        auto cl = [](int v) { return uint8_t(v < 0 ? 0 : (v > 255 ? 255 : v)); };
        uint8_t* p = r.data.data();
        const size_t n = size_t(f.width) * f.height;
        for (size_t i = 0; i < n; ++i) {
            uint8_t* px = p + i * 4;          // BGRA
            int b = lut[px[0]], g = lut[px[1]], rr = lut[px[2]];
            if (doSat) {
                int y = (29 * b + 150 * g + 77 * rr) >> 8;
                b = cl(int(y + (b - y) * s + 0.5));
                g = cl(int(y + (g - y) * s + 0.5));
                rr = cl(int(y + (rr - y) * s + 0.5));
            }
            px[0] = uint8_t(b); px[1] = uint8_t(g); px[2] = uint8_t(rr);
        }
        return r;
    }

    // Rotate a BGRA frame by 90/180/270 degrees clockwise. 90/270 swap width/height.
    static DecodedFrame rotate_bgra(const DecodedFrame& f, int deg) {
        DecodedFrame r;
        r.format = f.format;
        r.pts_ms = f.pts_ms;
        const int w = f.width, h = f.height;
        const uint32_t* src = reinterpret_cast<const uint32_t*>(f.data.data());
        if (deg == 180) {
            r.width = w; r.height = h;
            r.data.resize(f.data.size());
            uint32_t* dst = reinterpret_cast<uint32_t*>(r.data.data());
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    dst[size_t(y) * w + x] = src[size_t(h - 1 - y) * w + (w - 1 - x)];
            return r;
        }
        // 90 or 270: output is h x w.
        r.width = h; r.height = w;
        r.data.resize(f.data.size());
        uint32_t* dst = reinterpret_cast<uint32_t*>(r.data.data());
        const int dw = h;   // destination width (= source height)
        if (deg == 90) {            // clockwise: dst(dx,dy) = src(x=dy, y=h-1-dx)
            for (int dy = 0; dy < w; ++dy)
                for (int dx = 0; dx < h; ++dx)
                    dst[size_t(dy) * dw + dx] = src[size_t(h - 1 - dx) * w + dy];
        } else {                    // 270 clockwise: dst(dx,dy) = src(x=w-1-dy, y=dx)
            for (int dy = 0; dy < w; ++dy)
                for (int dx = 0; dx < h; ++dx)
                    dst[size_t(dy) * dw + dx] = src[size_t(dx) * w + (w - 1 - dy)];
        }
        return r;
    }

    static DecodedFrame mirror_bgra(const DecodedFrame& f) {
        DecodedFrame r;
        r.format = f.format;
        r.width = f.width;
        r.height = f.height;
        r.pts_ms = f.pts_ms;
        r.data.resize(f.data.size());
        const int w = f.width, h = f.height;
        const uint32_t* src = reinterpret_cast<const uint32_t*>(f.data.data());
        uint32_t* dst = reinterpret_cast<uint32_t*>(r.data.data());
        for (int y = 0; y < h; ++y) {
            const uint32_t* srow = src + size_t(y) * w;
            uint32_t* drow = dst + size_t(y) * w;
            for (int x = 0; x < w; ++x) drow[x] = srow[w - 1 - x];
        }
        return r;
    }

    std::mutex mtx_;
    std::vector<IFrameConsumer*> consumers_;
    std::atomic<bool> mirror_{false};
    std::atomic<int> rotation_{0};   // 0/90/180/270 degrees clockwise
    std::atomic<int> brightness_{0};     // -100..100
    std::atomic<int> contrast_{100};     // percent
    std::atomic<int> saturation_{100};   // percent
};

} // namespace cumalica
