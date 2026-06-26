package com.example.myapplication.cumalica

import android.Manifest
import android.annotation.SuppressLint
import android.content.Context
import android.content.pm.PackageManager
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraConstrainedHighSpeedCaptureSession
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CaptureRequest
import android.hardware.camera2.params.OutputConfiguration
import android.hardware.camera2.params.SessionConfiguration
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.util.Range
import android.util.Size
import android.view.Surface
import androidx.core.content.ContextCompat
import org.json.JSONObject
import java.util.concurrent.Executor

/**
 * Orchestrates Camera2 + [H264Encoder]: opens a lens, pipes its frames into the
 * encoder Surface, and applies runtime controls (torch / zoom / autofocus /
 * resolution). One client/session at a time.
 *
 * Camera callbacks run on a dedicated handler thread; all mutating calls
 * ([start], [switchCamera], [applyParams], [stop]) post onto it so the engine is
 * single-threaded internally.
 */
class StreamEngine(
    private val ctx: Context,
    private val listener: Listener,
) {
    interface Listener {
        /** A fresh stream is up — send VIDEO_CONFIG before frames flow. */
        fun onStreamStarted(cameraId: String, params: StreamParams)
        fun onVideoFrame(payload: ByteArray, keyframe: Boolean, ptsMs: Long)
        fun onError(message: String)
    }

    private val cm = ctx.getSystemService(Context.CAMERA_SERVICE) as CameraManager
    private val camThread = HandlerThread("cumalica-cam").apply { start() }
    private val camHandler = Handler(camThread.looper)

    private var device: CameraDevice? = null
    private var session: CameraCaptureSession? = null
    private var builder: CaptureRequest.Builder? = null
    private var encoder: H264Encoder? = null
    private var highSpeed = false                 // >30fps uses a constrained high-speed session
    private var hsFpsRange: Range<Int>? = null
    private var previewBound: Surface? = null     // preview surface in the current session

    // Rebuild the session when the on-screen preview surface appears/disappears (the
    // Activity coming to / leaving the foreground) so the preview attaches/detaches live.
    private val previewCb: () -> Unit = {
        camHandler.post {
            if (encoder != null && CameraPreview.surface !== previewBound) restart(activeCamera, params)
        }
        Unit
    }

    @Volatile var activeCamera: String = "0"; private set
    @Volatile var params: StreamParams = StreamParams(); private set

    fun start(cameraId: String, desired: StreamParams) {
        CameraPreview.register(previewCb)
        camHandler.post { restart(cameraId, desired) }
    }

    fun switchCamera(cameraId: String) {
        camHandler.post { restart(cameraId, params) }
    }

    /** Apply SET_PARAMS. Torch/zoom/AF apply live; resolution/fps restart the encoder. */
    fun applyParams(json: JSONObject) {
        camHandler.post {
            val needsRestart = (json.has("width") && json.optInt("width") != params.width) ||
                (json.has("height") && json.optInt("height") != params.height) ||
                (json.has("fps") && json.optInt("fps") != params.fps)
            if (needsRestart) {
                val next = params.copy(
                    width = json.optInt("width", params.width),
                    height = json.optInt("height", params.height),
                    fps = json.optInt("fps", params.fps),
                    bitrateKbps = json.optInt("bitrate_kbps", params.bitrateKbps),
                )
                restart(activeCamera, next)
                return@post
            }
            val b = builder ?: return@post
            val s = session ?: return@post
            try {
                if (json.has("torch")) {
                    b.set(CaptureRequest.FLASH_MODE,
                        if (json.getBoolean("torch")) CaptureRequest.FLASH_MODE_TORCH
                        else CaptureRequest.FLASH_MODE_OFF)
                }
                // Zoom + pan via a crop region (works on all API levels and lets the PC
                // move the zoomed-in area, not just zoom into the center).
                if (json.has("zoom") || json.has("pan_x") || json.has("pan_y")) {
                    applyZoomPan(b,
                        json.optDouble("zoom", 1.0).toFloat(),
                        json.optDouble("pan_x", 0.5).toFloat(),
                        json.optDouble("pan_y", 0.5).toFloat())
                }
                if (json.optBoolean("autofocus") && !highSpeed) {
                    // A bare AF_TRIGGER_START in a CONTINUOUS mode locks focus on the
                    // first result and never refocuses again. Cancel first (releasing any
                    // prior lock and resuming a scan), then trigger a fresh one-shot, so
                    // every tap actually refocuses. (Per-frame triggers aren't allowed in
                    // a high-speed session, so it's skipped there.)
                    b.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
                    b.set(CaptureRequest.CONTROL_AF_TRIGGER, CaptureRequest.CONTROL_AF_TRIGGER_CANCEL)
                    s.capture(b.build(), null, camHandler)
                    b.set(CaptureRequest.CONTROL_AF_TRIGGER, CaptureRequest.CONTROL_AF_TRIGGER_START)
                    s.capture(b.build(), null, camHandler)
                    b.set(CaptureRequest.CONTROL_AF_TRIGGER, CaptureRequest.CONTROL_AF_TRIGGER_IDLE)
                }
                // Continuous AF on/off toggle. ON = camera keeps focusing automatically;
                // OFF = manual focus (the focus_distance slider takes over).
                if (json.has("af_continuous") && !highSpeed) {
                    if (json.getBoolean("af_continuous")) {
                        b.set(CaptureRequest.CONTROL_AF_MODE,
                            CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
                        b.set(CaptureRequest.CONTROL_AF_TRIGGER, CaptureRequest.CONTROL_AF_TRIGGER_IDLE)
                    } else {
                        b.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_OFF)
                    }
                }
                // Manual focus: 0.0 (far/infinity) .. 1.0 (near). Maps onto the lens's
                // diopter range; requires AF off (sender turns it off first).
                if (json.has("focus_distance") && !highSpeed) {
                    val minDist = runCatching {
                        cm.getCameraCharacteristics(activeCamera)
                            .get(CameraCharacteristics.LENS_INFO_MINIMUM_FOCUS_DISTANCE)
                    }.getOrNull() ?: 10f   // diopters; fallback ~10cm closest
                    val t = json.getDouble("focus_distance").toFloat().coerceIn(0f, 1f)
                    b.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_OFF)
                    b.set(CaptureRequest.LENS_FOCUS_DISTANCE, t * minDist)
                }
                startRepeating(s, b.build())
            } catch (e: Exception) {
                listener.onError("set_params: ${e.message}")
            }
        }
    }

    fun stop() {
        camHandler.post { teardown() }
    }

    fun release() {
        CameraPreview.unregister(previewCb)
        camHandler.post { teardown() }
        camHandler.post { camThread.quitSafely() }
        // Block until teardown actually ran and the camera is closed, so the next
        // client can reopen it immediately (no "camera in use" on reconnect).
        runCatching { camThread.join(2500) }
    }

    // --- internals (always on camHandler) -----------------------------------

    @SuppressLint("MissingPermission")
    private fun restart(cameraId: String, desired: StreamParams) {
        teardown()
        if (ContextCompat.checkSelfPermission(ctx, Manifest.permission.CAMERA)
            != PackageManager.PERMISSION_GRANTED) {
            listener.onError("CAMERA permission not granted")
            return
        }
        val chars = runCatching { cm.getCameraCharacteristics(cameraId) }.getOrNull()
        if (chars == null) { listener.onError("unknown camera $cameraId"); return }

        // Resolve how to open this lens. Many phones hide the ultrawide / tele /
        // macro behind a logical "back camera" and don't let you open the physical
        // id standalone. If the requested id isn't in the openable list, open its
        // logical parent and bind the physical stream via OutputConfiguration
        // (API 28+) — the fallback recommended in ANDROID_INTEGRATION.md §3.1.
        val openableIds = runCatching { cm.cameraIdList.toList() }.getOrDefault(emptyList())
        val openId: String
        val physicalStreamId: String?
        when {
            cameraId in openableIds -> { openId = cameraId; physicalStreamId = null }
            Build.VERSION.SDK_INT >= Build.VERSION_CODES.P -> {
                val parent = findLogicalParent(cameraId, openableIds)
                if (parent == null) {
                    listener.onError("cannot open lens $cameraId (no logical parent found)")
                    return
                }
                openId = parent; physicalStreamId = cameraId
            }
            else -> {
                listener.onError("lens $cameraId can't be opened standalone (needs API 28+)")
                return
            }
        }

        // Capture-request tuning (fps range) comes from the device we actually
        // open — the logical parent when using the physical-stream fallback.
        val openChars = if (physicalStreamId != null)
            runCatching { cm.getCameraCharacteristics(openId) }.getOrNull() ?: chars else chars

        // >30fps isn't available from a normal capture session on most phones; it
        // needs a constrained high-speed session. Use one when the lens advertises a
        // high-speed config matching the request, otherwise fall back to ≤30fps.
        highSpeed = false
        hsFpsRange = null
        val chosen: StreamParams
        val hs = if (desired.fps > 30) pickHighSpeed(openChars, desired) else null
        if (hs != null) {
            highSpeed = true
            hsFpsRange = hs.second
            chosen = StreamParams(hs.first.width, hs.first.height, hs.second.upper,
                desired.bitrateKbps.coerceIn(500, 30_000))
        } else {
            chosen = negotiate(openChars, desired).let {
                if (desired.fps > 30) it.copy(fps = it.fps.coerceAtMost(30)) else it
            }
        }
        activeCamera = cameraId
        params = chosen
        android.util.Log.i("Cumalica",
            "restart req=${desired.width}x${desired.height}@${desired.fps} -> " +
                "chosen=${chosen.width}x${chosen.height}@${chosen.fps} highSpeed=$highSpeed " +
                "hsRange=$hsFpsRange")

        val enc = H264Encoder(chosen.width, chosen.height, chosen.fps, chosen.bitrateKbps,
            onFrame = { p, key, pts -> listener.onVideoFrame(p, key, pts) },
            onError = { listener.onError(it) })
        try {
            enc.start()
        } catch (e: Exception) {
            listener.onError("encoder start: ${e.message}"); return
        }
        encoder = enc
        openCameraWithRetry(openId, enc, openChars, physicalStreamId, attempt = 0)
    }

    /**
     * Open the camera, retrying briefly on failure. After a client reconnects, the
     * previous session's camera may not be fully released yet (the HAL frees it a
     * moment later), so a first open can fail with "camera in use"/device error — which
     * left the new client stuck on "Waiting for video". Retrying every 400ms recovers.
     */
    @SuppressLint("MissingPermission")
    private fun openCameraWithRetry(
        openId: String, enc: H264Encoder, openChars: CameraCharacteristics,
        physicalStreamId: String?, attempt: Int,
    ) {
        if (encoder !== enc) return   // a newer restart superseded this one
        val maxAttempts = 6
        try {
            cm.openCamera(openId, object : CameraDevice.StateCallback() {
                override fun onOpened(cd: CameraDevice) {
                    if (encoder !== enc) { cd.close(); return }
                    device = cd
                    configureSession(cd, enc, openChars, physicalStreamId)
                }
                override fun onDisconnected(cd: CameraDevice) {
                    cd.close(); if (device === cd) device = null
                }
                override fun onError(cd: CameraDevice, error: Int) {
                    cd.close()
                    if (attempt < maxAttempts && encoder === enc) {
                        listener.onError("camera open error $error, retrying (${attempt + 1})")
                        camHandler.postDelayed({
                            openCameraWithRetry(openId, enc, openChars, physicalStreamId, attempt + 1)
                        }, 400)
                    } else {
                        listener.onError("camera open failed (error $error)")
                    }
                }
            }, camHandler)
        } catch (e: Exception) {
            if (attempt < maxAttempts && encoder === enc) {
                camHandler.postDelayed({
                    openCameraWithRetry(openId, enc, openChars, physicalStreamId, attempt + 1)
                }, 400)
            } else {
                listener.onError("openCamera: ${e.message}")
            }
        }
    }

    /**
     * Enable video stabilization to kill the "jelly"/rolling-shutter wobble when the
     * camera moves. Prefers optical (OIS, no latency) and adds digital EIS when the
     * lens offers it. High-speed sessions don't allow these controls, so it's skipped
     * there. Logged so we can see what the device actually supports.
     */
    private fun applyStabilization(b: CaptureRequest.Builder, chars: CameraCharacteristics) {
        if (highSpeed) return
        val ois = chars.get(CameraCharacteristics.LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION)
            ?: IntArray(0)
        if (ois.contains(CameraCharacteristics.LENS_OPTICAL_STABILIZATION_MODE_ON)) {
            b.set(CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE,
                CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE_ON)
        }
        val eis = chars.get(CameraCharacteristics.CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES)
            ?: IntArray(0)
        if (eis.contains(CameraCharacteristics.CONTROL_VIDEO_STABILIZATION_MODE_ON)) {
            b.set(CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE,
                CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE_ON)
        }
        android.util.Log.i("Cumalica",
            "stabilization: ois=${ois.toList()} eis=${eis.toList()}")
    }

    /** Find the openable logical camera whose physical sub-cameras include [physicalId]. */
    private fun findLogicalParent(physicalId: String, openableIds: List<String>): String? {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.P) return null
        for (id in openableIds) {
            val c = runCatching { cm.getCameraCharacteristics(id) }.getOrNull() ?: continue
            if (runCatching { c.physicalCameraIds.contains(physicalId) }.getOrDefault(false)) return id
        }
        return null
    }

    @Suppress("DEPRECATION")
    private fun configureSession(
        cd: CameraDevice,
        enc: H264Encoder,
        chars: CameraCharacteristics,
        physicalStreamId: String?,
    ) {
        val surface = enc.inputSurface
        // On-screen preview: add the Activity's SurfaceView as a second camera target so
        // the phone shows what it's streaming. Only in the normal session path — Android
        // forbids extra targets on a constrained high-speed (120fps) session, and we keep
        // the physical-lens path single-target for reliability.
        val preview = if (!highSpeed && physicalStreamId == null) CameraPreview.surface else null
        previewBound = preview
        // Tell the UI how to size/rotate the preview for this lens (no stretch).
        val sensorOrientation = chars.get(CameraCharacteristics.SENSOR_ORIENTATION) ?: 90
        val front = chars.get(CameraCharacteristics.LENS_FACING) ==
            CameraCharacteristics.LENS_FACING_FRONT
        CameraPreview.setFormat(params.width, params.height, sensorOrientation, front)
        val cb = object : CameraCaptureSession.StateCallback() {
            override fun onConfigured(s: CameraCaptureSession) {
                session = s
                val b = cd.createCaptureRequest(CameraDevice.TEMPLATE_RECORD)
                b.addTarget(surface)
                if (preview != null && preview.isValid) b.addTarget(preview)
                b.set(CaptureRequest.CONTROL_AF_MODE, CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
                applyStabilization(b, chars)
                val fpsRange = if (highSpeed) hsFpsRange else chooseFpsRange(chars, params.fps)
                fpsRange?.let { b.set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, it) }
                builder = b
                // VIDEO_CONFIG must precede the first frame, so announce before
                // we start feeding the encoder Surface.
                listener.onStreamStarted(activeCamera, params)
                try {
                    startRepeating(s, b.build())
                    enc.requestKeyframe()
                } catch (e: Exception) {
                    listener.onError("repeating request: ${e.message}")
                }
            }
            override fun onConfigureFailed(s: CameraCaptureSession) {
                listener.onError("capture session config failed")
            }
        }
        try {
            when {
                highSpeed -> cd.createConstrainedHighSpeedCaptureSession(listOf(surface), cb, camHandler)
                physicalStreamId != null && Build.VERSION.SDK_INT >= Build.VERSION_CODES.P -> {
                    // Bind the chosen physical lens as the stream's source.
                    val oc = OutputConfiguration(surface).apply { setPhysicalCameraId(physicalStreamId) }
                    val executor = Executor { r -> camHandler.post(r) }
                    cd.createCaptureSession(
                        SessionConfiguration(SessionConfiguration.SESSION_REGULAR, listOf(oc), executor, cb)
                    )
                }
                else -> {
                    val targets = if (preview != null && preview.isValid)
                        listOf(surface, preview) else listOf(surface)
                    cd.createCaptureSession(targets, cb, camHandler)
                }
            }
        } catch (e: Exception) {
            listener.onError("createCaptureSession: ${e.message}")
        }
    }

    /** Drive the session: a high-speed session needs an expanded burst request list. */
    private fun startRepeating(s: CameraCaptureSession, request: CaptureRequest) {
        if (highSpeed && s is CameraConstrainedHighSpeedCaptureSession) {
            s.setRepeatingBurst(s.createHighSpeedRequestList(request), null, camHandler)
        } else {
            s.setRepeatingRequest(request, null, camHandler)
        }
    }

    /** Pick a high-speed size+fps range matching the request, or null if unsupported. */
    private fun pickHighSpeed(chars: CameraCharacteristics, desired: StreamParams): Pair<Size, Range<Int>>? {
        val map = chars.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP) ?: return null
        val sizes = map.highSpeedVideoSizes
        android.util.Log.i("Cumalica", "pickHighSpeed want=${desired.width}x${desired.height}@" +
            "${desired.fps} hsSizes=${sizes?.joinToString { "${it.width}x${it.height}" }}")
        if (sizes.isNullOrEmpty()) return null
        val target = desired.width.toLong() * desired.height
        // Prefer a size that supports a constant (lower==upper) range at the desired fps.
        val ordered = sizes.sortedBy { kotlin.math.abs(it.width.toLong() * it.height - target) }
        for (size in ordered) {
            val ranges = runCatching { map.getHighSpeedVideoFpsRangesFor(size) }.getOrNull() ?: continue
            val r = chooseHsRange(ranges, desired.fps)
            if (r != null) return size to r
        }
        return null
    }

    /**
     * Pick a CONSTANT-rate high-speed range matching the request exactly (e.g.
     * [120,120]). Variable ranges like [30,120] crash the high-speed session on this
     * hardware (camera error), so we require a constant rate. Returns null when the
     * device has no high-speed rate at the request (e.g. 60fps on a 30/120/240 sensor)
     * so the caller falls back to ≤30fps — which is also brighter in dim light, since
     * high-speed's short exposures go near-black without strong lighting.
     */
    private fun chooseHsRange(ranges: Array<Range<Int>>, fps: Int): Range<Int>? {
        return ranges.firstOrNull { it.lower == fps && it.upper == fps }
    }

    private fun teardown() {
        runCatching { session?.close() }; session = null
        builder = null
        runCatching { device?.close() }; device = null
        encoder?.stop(); encoder = null
        previewBound = null
    }

    // --- negotiation helpers ------------------------------------------------

    private fun negotiate(chars: CameraCharacteristics, desired: StreamParams) =
        Companion.negotiate(chars, desired)

    private fun chooseFpsRange(chars: CameraCharacteristics, fps: Int): Range<Int>? {
        val ranges = chars.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES)
            ?: return null
        return ranges.firstOrNull { it.lower == fps && it.upper == fps }
            ?: ranges.filter { it.upper == fps }.maxByOrNull { it.lower }
            ?: ranges.minByOrNull { kotlin.math.abs(it.upper - fps) }
    }

    private fun clampZoom(z: Float): Float {
        val chars = runCatching { cm.getCameraCharacteristics(activeCamera) }.getOrNull()
        val range = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R)
            chars?.get(CameraCharacteristics.CONTROL_ZOOM_RATIO_RANGE) else null
        return if (range != null) z.coerceIn(range.lower, range.upper) else z.coerceAtLeast(1f)
    }

    /**
     * Sets a crop region for zoom AND pan. zoom>=1; panX/panY in [0,1] (0.5 = center)
     * place the zoomed window within the sensor, so the PC can move the area it's
     * zoomed into. Uses SCALER_CROP_REGION (all API levels) with CONTROL_ZOOM_RATIO
     * reset to 1 on R+ so the crop is interpreted in full sensor coordinates.
     */
    private fun applyZoomPan(b: CaptureRequest.Builder, zoom: Float, panX: Float, panY: Float) {
        val chars = runCatching { cm.getCameraCharacteristics(activeCamera) }.getOrNull() ?: return
        val active = chars.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE) ?: return
        val maxZoom = chars.get(CameraCharacteristics.SCALER_AVAILABLE_MAX_DIGITAL_ZOOM) ?: 8f
        val z = zoom.coerceIn(1f, maxZoom)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R)
            b.set(CaptureRequest.CONTROL_ZOOM_RATIO, 1f)

        // The output stream is usually 16:9 but the sensor is ~4:3, so the camera already
        // crops the sensor to the output aspect. Crop a region of the SAME aspect as the
        // output, centered in the sensor, so zoom/pan match exactly what's on screen
        // (otherwise the camera re-crops top/bottom and the pan range is wrong).
        val outAspect = params.width.toFloat() / params.height.coerceAtLeast(1)
        val arrW = active.width().toFloat()
        val arrH = active.height().toFloat()
        var fovW = arrW
        var fovH = arrW / outAspect
        if (fovH > arrH) { fovH = arrH; fovW = arrH * outAspect }
        val fovLeft = active.left + (arrW - fovW) / 2f
        val fovTop = active.top + (arrH - fovH) / 2f

        val cropW = (fovW / z).coerceAtLeast(1f)
        val cropH = (fovH / z).coerceAtLeast(1f)
        val left = (fovLeft + panX.coerceIn(0f, 1f) * (fovW - cropW)).toInt()
        val top = (fovTop + panY.coerceIn(0f, 1f) * (fovH - cropH)).toInt()
        b.set(CaptureRequest.SCALER_CROP_REGION,
            android.graphics.Rect(left, top, left + cropW.toInt(), top + cropH.toInt()))
    }

    companion object {
        /** Clamp desired params to a size the camera can actually output. */
        fun negotiate(ctx: Context, cameraId: String, desired: StreamParams): StreamParams {
            val cm = ctx.getSystemService(Context.CAMERA_SERVICE) as CameraManager
            val chars = runCatching { cm.getCameraCharacteristics(cameraId) }.getOrNull()
                ?: return desired.copy()
            return negotiate(chars, desired)
        }

        fun negotiate(chars: CameraCharacteristics, desired: StreamParams): StreamParams {
            val map = chars.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)
            val sizes = map?.getOutputSizes(android.media.MediaCodec::class.java)
                ?: map?.getOutputSizes(android.graphics.SurfaceTexture::class.java)
            val size = chooseSize(sizes, desired.width, desired.height)
            return StreamParams(
                width = size.width,
                height = size.height,
                fps = desired.fps.coerceIn(1, 60),
                bitrateKbps = desired.bitrateKbps.coerceIn(500, 30_000),
            )
        }

        private fun chooseSize(sizes: Array<Size>?, w: Int, h: Int): Size {
            if (sizes.isNullOrEmpty()) return Size(w, h)
            val target = w.toLong() * h
            return sizes.minByOrNull { kotlin.math.abs(it.width.toLong() * it.height - target) }!!
        }
    }
}
