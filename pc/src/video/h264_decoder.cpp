#include "h264_decoder.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include "../common/log.h"

#ifdef CUMALICA_USE_FFMPEG
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}
#endif

namespace cumalica {

#ifdef CUMALICA_USE_FFMPEG

namespace {
// One queued encoded access unit awaiting decode.
struct EncodedAU {
    Bytes data;
    uint32_t pts_ms = 0;
    bool keyframe = false;
};
// If the decode thread falls behind (network burst after a stall, a slow consumer),
// frames pile up and would play in slow-motion minutes late. Cap the backlog and, when
// exceeded, drop everything before the most recent keyframe so decoding jumps to the
// freshest point it can cleanly restart from. Keeps end-to-end latency bounded.
//
// Sized to absorb normal Wi-Fi jitter (frames arriving in short bursts) WITHOUT dropping
// — dropping itself causes a visible stutter. ~12 frames ≈ 0.4 s at 30 fps: big enough
// to ride out jitter, small enough that latency stays low. Sustained backlog (the link
// genuinely can't keep up) still triggers a catch-up drop.
constexpr size_t kMaxQueued = 12;
}

struct H264Decoder::Impl {
    const AVCodec* codec = nullptr;
    AVCodecContext* ctx = nullptr;
    AVCodecParserContext* parser = nullptr;
    AVPacket* pkt = nullptr;
    AVFrame* frame = nullptr;
    SwsContext* sws = nullptr;
    int sws_w = 0, sws_h = 0;

    // Decode runs off the receive thread so the socket always drains instantly
    // (no TCP backpressure) and stale frames can be dropped to stay current.
    std::deque<EncodedAU> queue;
    std::mutex mtx;
    std::condition_variable cv;
    std::thread thread;
    std::atomic<bool> stop{false};
    IFrameConsumer* consumer = nullptr;

    // Jitter buffer (optional): pace decoded frames by their PTS so jittery network
    // delivery still displays at a steady cadence. atomics so the GUI can toggle live.
    std::atomic<bool> jitter_on{false};
    std::atomic<int> jitter_ms{120};
    bool clock_set = false;          // decode-thread-local playout clock state
    int64_t wall_start_us = 0;       // wall time of the playout origin
    uint32_t pts_start_ms = 0;       // PTS of the playout origin

    bool open() {
        codec = avcodec_find_decoder(AV_CODEC_ID_H264);
        if (!codec) return false;
        ctx = avcodec_alloc_context3(codec);
        parser = av_parser_init(codec->id);
        pkt = av_packet_alloc();
        frame = av_frame_alloc();
        if (!ctx || !parser || !pkt || !frame) return false;
        // Low-latency, low-CPU decode: frame-threading delays output by N frames and
        // costs extra cores; a single-threaded low-delay decoder emits each frame as
        // soon as it's decoded (our stream is single-slice, so threads wouldn't help
        // anyway). H.264 has no B-frames here, so there's no reordering to wait on.
        ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
        ctx->flags2 |= AV_CODEC_FLAG2_FAST;
        ctx->thread_count = 1;
        ctx->thread_type = FF_THREAD_SLICE;
        ctx->has_b_frames = 0;
        return avcodec_open2(ctx, codec, nullptr) == 0;
    }

    ~Impl() {
        stop.store(true);
        cv.notify_all();
        if (thread.joinable()) thread.join();
        if (sws) sws_freeContext(sws);
        if (frame) av_frame_free(&frame);
        if (pkt) av_packet_free(&pkt);
        if (parser) av_parser_close(parser);
        if (ctx) avcodec_free_context(&ctx);
    }

    void start_thread() { thread = std::thread([this] { run(); }); }

    // Drains the queue, decoding the freshest frames; blocks when idle.
    void run() {
        while (!stop.load()) {
            EncodedAU au;
            {
                std::unique_lock<std::mutex> lk(mtx);
                cv.wait(lk, [this] { return stop.load() || !queue.empty(); });
                if (stop.load()) break;
                au = std::move(queue.front());
                queue.pop_front();
            }
            decode_au(au);
        }
    }

    static int64_t now_us() {
        return std::chrono::duration_cast<std::chrono::microseconds>(
                   std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    // If the jitter buffer is on, hold this frame until its scheduled playout time so
    // jittery arrival still renders at a steady cadence. Anchors a playout clock to the
    // first frame; resyncs if the stream restarts or the PTS jumps far from expected.
    void pace(uint32_t pts_ms) {
        if (!jitter_on.load()) { clock_set = false; return; }
        int delay = jitter_ms.load();
        int64_t nowu = now_us();
        if (!clock_set) {
            clock_set = true;
            wall_start_us = nowu;
            pts_start_ms = pts_ms;
        }
        int64_t target = wall_start_us + int64_t(int32_t(pts_ms - pts_start_ms)) * 1000
                         + int64_t(delay) * 1000;
        int64_t wait = target - nowu;
        // Resync if we're wildly off (camera switch, big stall, PTS wrap): re-anchor.
        if (wait < -500000 || wait > 2000000) {
            wall_start_us = nowu;
            pts_start_ms = pts_ms;
            return;
        }
        while (wait > 0 && jitter_on.load()) {
            int64_t chunk = wait > 20000 ? 20000 : wait;   // 20ms slices so toggle is responsive
            std::this_thread::sleep_for(std::chrono::microseconds(chunk));
            wait = target - now_us();
        }
    }

    // Decode one Annex-B access unit and forward the BGRA result to the consumer.
    void decode_au(const EncodedAU& au) {
        if (!ctx) return;
        const uint8_t* data = au.data.data();
        size_t size = au.data.size();
        while (size > 0) {
            int used = av_parser_parse2(parser, ctx, &pkt->data, &pkt->size,
                                        data, int(size), au.pts_ms, au.pts_ms, 0);
            if (used < 0) break;
            data += used;
            size -= size_t(used);
            if (pkt->size == 0) continue;
            if (avcodec_send_packet(ctx, pkt) < 0) continue;
            while (avcodec_receive_frame(ctx, frame) == 0) {
                int w = frame->width, h = frame->height;
                if (!sws || sws_w != w || sws_h != h) {
                    if (sws) sws_freeContext(sws);
                    sws = sws_getContext(w, h, AVPixelFormat(frame->format),
                                         w, h, AV_PIX_FMT_BGRA, SWS_POINT,
                                         nullptr, nullptr, nullptr);
                    sws_w = w; sws_h = h;
                }
                DecodedFrame out;
                out.format = PixelFormat::BGRA;
                out.width = w; out.height = h; out.pts_ms = au.pts_ms;
                out.data.resize(size_t(w) * h * 4);
                uint8_t* dst[4] = {out.data.data(), nullptr, nullptr, nullptr};
                int dst_stride[4] = {w * 4, 0, 0, 0};
                sws_scale(sws, frame->data, frame->linesize, 0, h, dst, dst_stride);
                pace(au.pts_ms);   // jitter buffer (no-op when disabled)
                if (consumer) consumer->on_decoded_frame(out);
            }
        }
    }
};

H264Decoder::H264Decoder(IFrameConsumer* consumer)
    : impl_(std::make_unique<Impl>()), consumer_(consumer) {
    impl_->consumer = consumer;
    if (!impl_->open()) { LOGE("decoder", "failed to open H.264 decoder"); return; }
    impl_->start_thread();
}

H264Decoder::~H264Decoder() = default;

bool H264Decoder::available() { return true; }

void H264Decoder::on_video_config(const VideoConfig& cfg) {
    LOGI("decoder", "config %dx%d", cfg.width, cfg.height);
}

void H264Decoder::set_jitter_buffer(bool enabled, int delay_ms) {
    if (!impl_) return;
    if (delay_ms < 0) delay_ms = 0;
    if (delay_ms > 1000) delay_ms = 1000;
    impl_->jitter_ms.store(delay_ms);
    impl_->jitter_on.store(enabled);
    LOGI("decoder", "jitter buffer %s (%d ms)", enabled ? "ON" : "OFF", delay_ms);
}

void H264Decoder::on_encoded_frame(const Bytes& annexb, uint32_t pts_ms, bool keyframe) {
    if (!impl_ || !impl_->ctx) return;
    std::lock_guard<std::mutex> lk(impl_->mtx);
    impl_->queue.push_back(EncodedAU{annexb, pts_ms, keyframe});
    // Behind? Drop everything before the newest keyframe so decode jumps to the
    // freshest clean restart point instead of replaying a stale backlog.
    if (impl_->queue.size() > kMaxQueued) {
        size_t lastKey = 0;
        bool found = false;
        for (size_t i = impl_->queue.size(); i-- > 0;) {
            if (impl_->queue[i].keyframe) { lastKey = i; found = true; break; }
        }
        if (found && lastKey > 0) {
            impl_->queue.erase(impl_->queue.begin(), impl_->queue.begin() + lastKey);
            LOGD("decoder", "dropped %zu stale frame(s) to catch up", lastKey);
        }
    }
    impl_->cv.notify_one();
}

void H264Decoder::on_video_stopped() {
    // Drop any queued frames; the next IDR keyframe resets the decoder cleanly, so no
    // explicit flush is needed (and flushing here would race the decode thread).
    if (impl_) {
        std::lock_guard<std::mutex> lk(impl_->mtx);
        impl_->queue.clear();
    }
}

#else // ---------------------- no FFmpeg backend ----------------------------

struct H264Decoder::Impl {};

H264Decoder::H264Decoder(IFrameConsumer* consumer) : consumer_(consumer) {
    LOGW("decoder", "built without FFmpeg; H.264 decoding disabled "
                    "(reconfigure with -DCUMALICA_USE_FFMPEG=ON)");
}
H264Decoder::~H264Decoder() = default;
bool H264Decoder::available() { return false; }
void H264Decoder::set_jitter_buffer(bool, int) {}
void H264Decoder::on_video_config(const VideoConfig&) {}
void H264Decoder::on_encoded_frame(const Bytes&, uint32_t, bool) {}
void H264Decoder::on_video_stopped() {}

#endif

} // namespace cumalica
