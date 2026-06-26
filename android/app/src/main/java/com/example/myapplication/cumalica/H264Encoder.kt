package com.example.myapplication.cumalica

import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.HandlerThread
import android.view.Surface

/**
 * Wraps a MediaCodec AVC encoder fed from a camera [inputSurface]. Emits one
 * H.264 Annex-B access unit per [onFrame] callback, with SPS/PPS (CSD) prepended
 * to every keyframe so the PC decoder can start on any IDR (ANDROID_INTEGRATION
 * §5). The MediaCodec AVC encoder already produces Annex-B start codes.
 */
class H264Encoder(
    private val width: Int,
    private val height: Int,
    private val fps: Int,
    private val bitrateKbps: Int,
    private val onFrame: (payload: ByteArray, keyframe: Boolean, ptsMs: Long) -> Unit,
    private val onError: (String) -> Unit,
) {
    /** Camera2 must target this Surface. Valid only between [start] and [stop]. */
    lateinit var inputSurface: Surface
        private set

    private var codec: MediaCodec? = null
    private var thread: HandlerThread? = null
    private var csd: ByteArray? = null   // cached SPS+PPS (Annex-B)

    fun start() {
        val format = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, width, height).apply {
            setInteger(MediaFormat.KEY_COLOR_FORMAT,
                MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)
            setInteger(MediaFormat.KEY_BIT_RATE, bitrateKbps * 1000)
            setInteger(MediaFormat.KEY_FRAME_RATE, fps)
            setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 2)   // keyframe ~every 2s (fewer bandwidth spikes -> smoother Wi-Fi)
            setInteger(MediaFormat.KEY_BITRATE_MODE,
                MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR)
            // Low-latency encode for live streaming. (KEY_PROFILE/KEY_OPERATING_RATE
            // were rejected by this encoder, so we stick to the widely-supported keys;
            // hardware AVC encoders in realtime surface mode already avoid B-frames.)
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
                setInteger(MediaFormat.KEY_PRIORITY, 0)               // 0 = realtime
            }
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                setInteger(MediaFormat.KEY_LATENCY, 1)               // emit within 1 frame
            }
        }

        val c = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_VIDEO_AVC)
        val ht = HandlerThread("cumalica-enc").apply { start() }
        thread = ht
        c.setCallback(object : MediaCodec.Callback() {
            override fun onInputBufferAvailable(codec: MediaCodec, index: Int) {
                // No-op: input comes from the camera Surface, not buffers.
            }

            override fun onOutputBufferAvailable(
                codec: MediaCodec, index: Int, info: MediaCodec.BufferInfo
            ) {
                try {
                    val buf = codec.getOutputBuffer(index)
                    if (buf != null && info.size > 0) {
                        val data = ByteArray(info.size)
                        buf.position(info.offset)
                        buf.limit(info.offset + info.size)
                        buf.get(data)

                        val isCsd = info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG != 0
                        val isKey = info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME != 0
                        if (isCsd) {
                            csd = data   // cache SPS/PPS, don't send standalone
                        } else {
                            val payload = if (isKey && csd != null) csd!! + data else data
                            onFrame(payload, isKey, info.presentationTimeUs / 1000)
                        }
                    }
                    codec.releaseOutputBuffer(index, false)
                } catch (e: Exception) {
                    onError("encoder output: ${e.message}")
                }
            }

            override fun onError(codec: MediaCodec, e: MediaCodec.CodecException) {
                onError("encoder: ${e.message}")
            }

            override fun onOutputFormatChanged(codec: MediaCodec, format: MediaFormat) {
                // CSD is also delivered via BUFFER_FLAG_CODEC_CONFIG; nothing to do.
            }
        }, Handler(ht.looper))

        c.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
        inputSurface = c.createInputSurface()
        c.start()
        codec = c
    }

    /** Force the next access unit to be an IDR (used after a camera/param switch). */
    fun requestKeyframe() {
        runCatching {
            codec?.setParameters(Bundle().apply {
                putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0)
            })
        }
    }

    fun stop() {
        runCatching { codec?.stop() }
        runCatching { codec?.release() }
        codec = null
        runCatching { thread?.quitSafely() }
        thread = null
        csd = null
    }
}
