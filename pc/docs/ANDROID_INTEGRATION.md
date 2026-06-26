# Android App ↔ PC App Integration Guide

This is the contract your **Android Studio** app must follow to work with the
Cumalica PC app. The wire format is fully specified in [`PROTOCOL.md`](./PROTOCOL.md);
this document is the *implementation* guide for the phone side, including the part
you specifically need — **enumerating and switching between the wide / main / macro
lenses** with Camera2.

> TL;DR for the phone app:
> 1. Run a **TCP server** on port `4747` (`0.0.0.0`, so it's reachable over both
>    Wi-Fi and USB tethering).
> 2. On a client connection: read `HELLO`, reply `HELLO_ACK` with the **camera list**.
> 3. Open the requested camera, encode with **MediaCodec → H.264 Annex-B**, send each
>    access unit as a `VIDEO_FRAME` frame.
> 4. On `SET_CAMERA`, tear down the encoder/camera, reopen the new lens, send a new
>    `VIDEO_CONFIG` + keyframe.
> 5. On `SET_PARAMS`, apply torch/zoom/autofocus/resolution (see §4b).

### Wired USB — no USB debugging required

The phone app does **nothing special** for USB. The user enables **USB tethering**
(Settings → Network → Hotspot & tethering → USB tethering — a normal setting, *not*
developer options). That turns the cable into a network link; the PC finds the
phone's IP automatically and connects to your TCP server exactly like Wi-Fi. So:
just bind `0.0.0.0:4747` and you support both transports with one code path.

---

## 1. Components on the phone

```
┌──────────────────────────────────────────────────────────────┐
│ Foreground Service (keeps streaming alive)                     │
│                                                                │
│  TcpServer (ServerSocket :4747)                                │
│     └─ ClientHandler (one per connection)                      │
│          ├─ ControlReader  : parses frames, dispatches         │
│          ├─ FrameWriter    : serializes frames to the socket   │
│          ├─ CameraController: Camera2 open/switch              │
│          └─ VideoEncoder   : MediaCodec H.264 → Annex-B        │
└──────────────────────────────────────────────────────────────┘
```

Use a **foreground service** with a `camera` + `microphone`(optional) type so Android
doesn't kill the stream when the app is backgrounded. Request `CAMERA` and
`INTERNET` permissions (INTERNET is normal-level, granted at install).

---

## 2. The frame format (must match the PC byte-for-byte)

Header is 12 bytes, **big-endian**. In Java/Kotlin, `DataOutputStream` /
`ByteBuffer.order(ByteOrder.BIG_ENDIAN)` are already big-endian — good.

```kotlin
// Message types
object Msg {
    const val HELLO        = 0x01
    const val HELLO_ACK    = 0x02
    const val CAMERA_LIST  = 0x03
    const val SET_CAMERA   = 0x04
    const val SET_PARAMS   = 0x05
    const val STATUS       = 0x06
    const val ERROR        = 0x07
    const val PING         = 0x08
    const val PONG         = 0x09
    const val BYE          = 0x0A
    const val VIDEO_CONFIG  = 0x20
    const val VIDEO_FRAME   = 0x21
}
const val FLAG_KEYFRAME = 0x01

fun writeFrame(out: DataOutputStream, type: Int, flags: Int, stamp: Long, payload: ByteArray) {
    synchronized(out) {                 // serialize all writers onto one socket
        out.writeByte('P'.code)
        out.writeByte('C'.code)
        out.writeByte(type)
        out.writeByte(flags)
        out.writeInt(payload.size)      // u32 BE
        out.writeInt((stamp and 0xFFFFFFFFL).toInt()) // u32 BE
        out.write(payload)
        out.flush()
    }
}
```

Reading is the mirror image: read 12 bytes, validate magic == `'P','C'`, read
`payload_len`, then read exactly that many bytes.

> **All writes to a single socket must be synchronized** — the video thread and the
> control thread both write frames. Use one lock (as above) or a single writer queue.

---

## 3. Enumerating cameras → wide / main / macro / tele  ⭐ (the feature you asked for)

Android doesn't hand you a "macro" label directly. You **infer the lens type** from
`CameraCharacteristics`. The reliable signals are the **35mm-equivalent focal length**
and (on newer devices) the **minimum focus distance** (macro lenses focus very close).

### 3.1 List physical cameras

`CameraManager.getCameraIdList()` returns the *logical* cameras the system exposes.
Many phones hide the ultrawide/tele/macro behind a single logical "back camera". To
reach every physical lens, also walk **physical camera ids**:

```kotlin
fun listCameras(cm: CameraManager): List<CameraInfoJson> {
    val result = mutableListOf<CameraInfoJson>()
    for (id in cm.cameraIdList) {
        val c = cm.getCameraCharacteristics(id)
        result += describe(cm, id, c)

        // Physical sub-cameras of a logical multi-camera (API 28+)
        if (Build.VERSION.SDK_INT >= 28) {
            val caps = c.get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES) ?: IntArray(0)
            if (caps.contains(
                  CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES_LOGICAL_MULTI_CAMERA)) {
                for (pid in c.physicalCameraIds) {
                    val pc = cm.getCameraCharacteristics(pid)
                    result += describe(cm, pid, pc)
                }
            }
        }
    }
    return result.distinctBy { it.id }
}
```

> Note: opening a **physical** sub-camera id directly requires the device to allow it
> (`CameraDevice` opened with that id, API 28+). If a given physical id can't be opened
> standalone on your device, fall back to opening the logical camera and selecting the
> physical stream via `OutputConfiguration.setPhysicalCameraId()`.

### 3.2 Classify each lens

```kotlin
fun classify(c: CameraCharacteristics): String {
    val facing = c.get(CameraCharacteristics.LENS_FACING)
    if (facing == CameraCharacteristics.LENS_FACING_FRONT) return "front"

    // 35mm-equivalent focal length = focalLength * (36mm / sensorWidthMm)
    val focals  = c.get(CameraCharacteristics.LENS_INFO_AVAILABLE_FOCAL_LENGTHS)
    val sensor  = c.get(CameraCharacteristics.SENSOR_INFO_PHYSICAL_SIZE)   // mm
    val minFocusDist = c.get(CameraCharacteristics.LENS_INFO_MINIMUM_FOCUS_DISTANCE) // diopters

    val eq = if (focals != null && sensor != null && sensor.width > 0)
                 focals[0] * (36f / sensor.width) else null

    // Macro lenses focus extremely close → large diopter value (e.g. > ~14 = <7cm)
    if (minFocusDist != null && minFocusDist > 14f) return "macro"

    return when {
        eq == null      -> "unknown"
        eq < 20f        -> "ultrawide"   // wide field of view
        eq < 45f        -> "main"        // ~24-28mm typical primary
        else            -> "tele"        // telephoto
    }
}
```

> These thresholds are heuristics — they're correct on most phones but expose the
> `focal_mm` and let the user rename in the PC UI if a device misreports. The PC treats
> `id` as the only authoritative token; `type`/`label` are for display.

### 3.3 Build the `CameraInfo` JSON (see PROTOCOL.md §6.3)

```kotlin
fun describe(cm: CameraManager, id: String, c: CameraCharacteristics): CameraInfoJson {
    val map = c.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)
    val maxSize = map?.getOutputSizes(MediaRecorder::class.java)?.maxByOrNull { it.width * it.height }
    val type = classify(c)
    return CameraInfoJson(
        id = id,
        label = labelFor(type, c),                 // e.g. "Back Ultra-Wide"
        facing = facingString(c),
        type = type,
        focal_mm = equiv35(c),
        has_flash = c.get(CameraCharacteristics.FLASH_INFO_AVAILABLE) ?: false,
        maxW = maxSize?.width ?: 1920,
        maxH = maxSize?.height ?: 1080,
        maxFps = 30
    )
}
```

Put this array into `HELLO_ACK.cameras`. That's what the PC shows in its
camera-switcher dropdown.

---

## 4. Handling `SET_CAMERA` (the switch)

```kotlin
fun onSetCamera(json: JSONObject) {
    val newId = json.getString("id")
    cameraExecutor.execute {
        encoder.stop()                       // flush + release MediaCodec
        camera.closeSession()                // close CameraCaptureSession + CameraDevice
        camera.open(newId)                   // open new lens
        encoder.start(width, height, fps, bitrate)
        sendVideoConfig(newId, width, height, fps)   // type 0x20
        encoder.requestKeyframe()            // force IDR so PC can start immediately
        sendStatus(ok = true, activeCamera = newId)  // type 0x06
    }
}
```

Always emit a fresh `VIDEO_CONFIG` and force a keyframe after a switch, so the PC
decoder re-initializes cleanly.

### 4b. Handling `SET_PARAMS` (torch / zoom / autofocus / resolution)

The PC sends `SET_PARAMS` for the camera-control buttons. Apply whichever fields are
present, then reply with `STATUS`. (Mirror is **not** here — the PC mirrors locally.)

```kotlin
fun onSetParams(json: JSONObject) {
    val b = captureRequestBuilder ?: return
    if (json.has("torch"))
        b.set(CaptureRequest.FLASH_MODE,
              if (json.getBoolean("torch")) CaptureRequest.FLASH_MODE_TORCH
              else CaptureRequest.FLASH_MODE_OFF)

    if (json.has("zoom")) {
        // Prefer CONTROL_ZOOM_RATIO (API 30+); else crop SCALER_CROP_REGION.
        val z = json.getDouble("zoom").toFloat()
        if (Build.VERSION.SDK_INT >= 30) b.set(CaptureRequest.CONTROL_ZOOM_RATIO, z)
        else b.set(CaptureRequest.SCALER_CROP_REGION, cropForZoom(z))
    }

    if (json.optBoolean("autofocus")) {
        b.set(CaptureRequest.CONTROL_AF_TRIGGER, CaptureRequest.CONTROL_AF_TRIGGER_START)
        session.capture(b.build(), null, handler)            // one-shot
        b.set(CaptureRequest.CONTROL_AF_TRIGGER, CaptureRequest.CONTROL_AF_TRIGGER_IDLE)
    }

    session.setRepeatingRequest(b.build(), null, handler)     // apply torch/zoom

    if (json.has("width") || json.has("fps")) restartEncoder(json)  // then VIDEO_CONFIG + keyframe
    sendStatus(ok = true, activeCamera = currentCameraId)
}
```

* **torch** → `FLASH_MODE_TORCH` (continuous flashlight). Only on lenses where
  `FLASH_INFO_AVAILABLE` is true.
* **zoom** → `CONTROL_ZOOM_RATIO` (1.0 = none). Clamp to the lens's
  `CONTROL_ZOOM_RATIO_RANGE`.
* **autofocus** → a one-shot `CONTROL_AF_TRIGGER_START`.
* **mic** → start/stop an audio path (audio streaming is future work; ignore for now).

---

## 5. Encoding to H.264 Annex-B

Configure `MediaCodec` for an encoder that produces Annex-B start codes:

```kotlin
val format = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, width, height).apply {
    setInteger(MediaFormat.KEY_COLOR_FORMAT,
               MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)   // encode from camera Surface
    setInteger(MediaFormat.KEY_BIT_RATE, bitrateKbps * 1000)
    setInteger(MediaFormat.KEY_FRAME_RATE, fps)
    setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1)     // keyframe ~every second
    setInteger(MediaFormat.KEY_BITRATE_MODE,
               MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR)
}
```

In the output callback:

```kotlin
override fun onOutputBufferAvailable(codec: MediaCodec, idx: Int, info: MediaCodec.BufferInfo) {
    val buf = codec.getOutputBuffer(idx)!!
    val data = ByteArray(info.size).also { buf.get(it) }

    val isKey = (info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0
    val isCsd = (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0

    if (isCsd) {
        csd = data            // SPS+PPS (Annex-B). Cache and prepend before each keyframe.
    } else {
        val payload = if (isKey) csd!! + data else data   // inline SPS/PPS on keyframes
        writeFrame(out, Msg.VIDEO_FRAME,
                   if (isKey) FLAG_KEYFRAME else 0,
                   info.presentationTimeUs / 1000, payload)
    }
    codec.releaseOutputBuffer(idx, false)
}
```

> The MediaCodec AVC encoder emits Annex-B (`00 00 00 01` start codes) by default,
> which is exactly what the PC's FFmpeg decoder expects. Prepending the cached CSD
> (SPS+PPS) to every keyframe is what lets the PC start decoding on any keyframe.

---

## 6. Keepalive & teardown

* Reply to every `PING` with a `PONG` echoing the same `stamp`. Send your own `PING`
  every ~5 s; if 3 `PONG`s are missed, drop the connection and free the camera.
* On `BYE` or socket close: stop encoder, close camera, release the foreground service
  if no other client is connected.

---

## 7. Quick test without the full PC UI

The PC repo builds a console client (`cumalica` target). Run it pointing at your phone:

```
cumalica --host 192.168.1.42 --port 4747        # Wi-Fi
cumalica --usb                                   # does `adb forward` then localhost
```

It performs the handshake, prints the camera list it received, lets you type a camera
id to switch, and reports frame statistics — so you can validate the phone side before
the decoder/virtual-camera is wired up.

---

## 8. Checklist

- [ ] TCP server on `0.0.0.0:4747`, one `ClientHandler` per connection.
- [ ] All socket writes go through one synchronized writer.
- [ ] `HELLO_ACK` includes a correct `cameras` array (wide/main/macro classified).
- [ ] Video is H.264 Annex-B, one access unit per `VIDEO_FRAME`, SPS/PPS inline on keyframes.
- [ ] `keyframe` flag set on IDR access units.
- [ ] `SET_CAMERA` reopens the lens and forces a fresh `VIDEO_CONFIG` + keyframe.
- [ ] `PING`/`PONG` keepalive both directions.
- [ ] Foreground service so streaming survives backgrounding.
