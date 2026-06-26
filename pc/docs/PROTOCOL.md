# Cumalica Wire Protocol (CPCP — Cumalica Phone Camera Protocol) v1

This document is the **single source of truth** for how the phone and the PC talk.
The PC app (this repo) implements the **client**; the Android app implements the
**server**. If you change anything here, change both sides.

---

## 1. Topology

```
            TCP (framed, binary)
  ┌─────────┐   connect    ┌──────────────┐
  │  PC app │ ───────────► │  Phone app   │
  │ (client)│ ◄─────────── │  (server)    │
  └─────────┘   stream     └──────────────┘
```

* **The phone is the TCP server.** It listens on a port (default **`4747`**).
* **The PC is the TCP client.** It connects to the phone.
* One TCP connection carries **both** control messages and the video stream,
  multiplexed by message type (see framing below). This keeps NAT/firewall and
  `adb forward` setup trivial (a single port).

### Transports

Both transports look identical to the protocol — only the address differs:

| Transport | PC connects to        | Phone listens on | Setup |
|-----------|-----------------------|------------------|-------|
| **Wi-Fi** | `phone_ip:4747`       | `0.0.0.0:4747`   | Same LAN. PC may discover the phone via UDP (§7) or the user types the IP. |
| **USB**   | `tether_gateway:4747` | `0.0.0.0:4747`   | User enables **USB tethering** in normal Android settings. **No USB debugging / developer options required.** |

**USB without USB debugging.** Wired mode uses **USB tethering (RNDIS)**, *not* adb.
When the user turns on "USB tethering," the cable becomes a network link: the PC
gets an IP from the phone (e.g. `192.168.42.x`) and the phone is the gateway
(e.g. `192.168.42.129`). The PC auto-detects that interface and connects to the
phone's IP over TCP — exactly like Wi-Fi. The phone code is **identical** for both
transports; it always just runs a TCP server.

> (An adb-based path also exists in the codebase but is not the default, since it
> would require USB debugging. Tethering is the DroidCam-like, no-setup option.)

---

## 2. Framing

Every message — control or video — is a **frame**: a fixed 12-byte header followed
by a payload. All multi-byte integers are **big-endian (network byte order)**.

```
 0      1      2      3      4      5      6      7      8      9     10     11
+------+------+------+------+------+------+------+------+------+------+------+------+
| 'P'  | 'C'  | type |flags |        payload_len (u32)      |      stamp (u32)     |
+------+------+------+------+------+------+------+------+------+------+------+------+
|                              payload (payload_len bytes)                        |
+--------------------------------------------------------------------------------+
```

| Field         | Size | Meaning |
|---------------|------|---------|
| `magic`       | 2    | Always `0x50 0x43` (`"PC"`). Used to resync after corruption. |
| `type`        | 1    | Message type (§3). |
| `flags`       | 1    | Bitfield. `bit0` = keyframe (video frames only). Others reserved = 0. |
| `payload_len` | 4    | Length of payload in bytes. `0` is allowed. Hard cap: **16 MiB**. |
| `stamp`       | 4    | Control msgs: monotonically increasing sequence number. Video frames: presentation timestamp in **milliseconds** (low 32 bits, wraps ~49 days). |

A receiver that loses sync should scan forward byte-by-byte for the next `0x50 0x43`
and re-validate `payload_len <= 16 MiB`.

---

## 3. Message types

| Value  | Name           | Dir       | Payload     | Purpose |
|--------|----------------|-----------|-------------|---------|
| `0x01` | `HELLO`        | PC→Phone  | JSON        | Open session, advertise PC capabilities + desired stream. |
| `0x02` | `HELLO_ACK`    | Phone→PC  | JSON        | Accept session, send device info, camera list, active stream params. |
| `0x03` | `CAMERA_LIST`  | Phone→PC  | JSON        | (Re)send the camera list, e.g. if it changes. |
| `0x04` | `SET_CAMERA`   | PC→Phone  | JSON        | Switch to a different camera by id. |
| `0x05` | `SET_PARAMS`   | PC→Phone  | JSON        | Change resolution/fps/bitrate/flash/orientation at runtime. |
| `0x06` | `STATUS`       | Phone→PC  | JSON        | Result of a SET_* request / general state update. |
| `0x07` | `ERROR`        | both      | JSON        | Non-fatal or fatal error description. |
| `0x08` | `PING`         | both      | empty       | Keepalive request. |
| `0x09` | `PONG`         | both      | empty       | Keepalive reply (echo `stamp`). |
| `0x0A` | `BYE`          | both      | empty       | Graceful shutdown of the session. |
| `0x20` | `VIDEO_CONFIG` | Phone→PC  | JSON        | Describes the (re)started video stream that follows. |
| `0x21` | `VIDEO_FRAME`  | Phone→PC  | H.264 bytes | One H.264 **Annex-B** access unit. `flags bit0` set on keyframes. |

Control payloads are **UTF-8 JSON objects**. Unknown JSON keys MUST be ignored
(forward compatibility). Unknown message `type`s MUST be skipped using `payload_len`.

---

## 4. Video stream format

* Codec: **H.264 (AVC)**, hardware-encoded on the phone (`MediaCodec`).
* Container: **Annex-B elementary stream** (NAL units prefixed with `00 00 00 01`).
* Each `VIDEO_FRAME` payload is exactly **one access unit** (one displayable frame).
* **SPS/PPS are sent inline**, immediately before every IDR/keyframe access unit,
  in the same `VIDEO_FRAME` payload. This means a decoder can start on any keyframe
  without out-of-band config — set `MediaFormat`/`MediaCodec` to prepend CSD, or
  re-inject SPS/PPS before each IDR. (FFmpeg on the PC decodes this directly.)
* `flags bit0` (keyframe) MUST be set for access units that contain an IDR slice.
* `stamp` = capture PTS in milliseconds. Used for pacing; need not start at 0.

`VIDEO_CONFIG` is informational/UI metadata; the decoder itself relies on the inline
SPS/PPS. The phone MUST send a fresh `VIDEO_CONFIG` + keyframe whenever the stream
restarts (startup, camera switch, resolution change).

---

## 5. Handshake & lifecycle

```
PC                                   Phone
│  ── TCP connect ──────────────────►│
│                                    │
│  ── HELLO ────────────────────────►│   PC capabilities + desired params
│                                    │
│ ◄──────────────────── HELLO_ACK ───│   device + camera list + chosen params
│                                    │
│ ◄─────────────────── VIDEO_CONFIG ─│   stream about to start
│ ◄─────────────────── VIDEO_FRAME ──│   (keyframe, flags bit0 = 1)
│ ◄─────────────────── VIDEO_FRAME ──│   ...
│                                    │
│  ── PING ─────────────────────────►│   (every ~5 s, either side)
│ ◄────────────────────────── PONG ──│
│                                    │
│  ── SET_CAMERA {"id":"2"} ────────►│   user picked the macro lens
│ ◄────── STATUS {"active_camera"} ──│
│ ◄─────────────────── VIDEO_CONFIG ─│   stream restarts on new camera
│ ◄─────────────────── VIDEO_FRAME ──│   (keyframe)
│                                    │
│  ── BYE ──────────────────────────►│   (or TCP close)
```

**Timeouts**

* If the PC sends `HELLO` and gets no `HELLO_ACK` within **5 s**, it aborts.
* Either side missing **3 consecutive** `PONG`s (≈15 s) considers the link dead.

---

## 6. JSON payload schemas

### 6.1 `HELLO` (PC → Phone)
```json
{
  "v": 1,
  "client": "Cumalica/0.1 (windows)",
  "decode": ["h264"],
  "desired": { "width": 1280, "height": 720, "fps": 30, "bitrate_kbps": 6000 }
}
```

### 6.2 `HELLO_ACK` (Phone → PC)
```json
{
  "v": 1,
  "device": "Pixel 7",
  "active_camera": "0",
  "stream": { "width": 1280, "height": 720, "fps": 30, "bitrate_kbps": 6000 },
  "cameras": [ /* array of CameraInfo, see §6.3 */ ]
}
```

### 6.3 `CameraInfo` object
```json
{
  "id": "0",                 // opaque Camera2 id string; PC treats as a token
  "label": "Back Main",      // human label for the UI
  "facing": "back",          // "back" | "front" | "external"
  "type": "main",            // "main"|"ultrawide"|"tele"|"macro"|"front"|"depth"|"unknown"
  "focal_mm": 24.0,          // 35mm-equivalent focal length if known, else null
  "has_flash": true,
  "max": { "width": 4080, "height": 3072, "fps": 30 }
}
```
See `ANDROID_INTEGRATION.md` §3 for how to derive `type` (wide/main/macro/…) from
the Camera2 characteristics.

### 6.4 `SET_CAMERA` (PC → Phone)
```json
{ "id": "2" }
```

### 6.5 `SET_PARAMS` (PC → Phone) — all fields optional
```json
{ "width": 1920, "height": 1080, "fps": 30, "bitrate_kbps": 8000,
  "orientation": 0,
  "zoom": 2.0,          // 1.0 = none, up to the camera's max zoom ratio
  "torch": true,        // continuous flashlight on/off
  "autofocus": true,    // true = trigger a one-shot refocus
  "mic": false,         // stream microphone audio on/off (audio is future work)
  "flash": false }      // capture flash (reserved)
```
The phone applies whichever fields are present and replies with `STATUS`.
Changing `width`/`height`/`fps` restarts the encoder, so the phone MUST send a fresh
`VIDEO_CONFIG` + keyframe afterward (same as a camera switch).

> **Mirroring** is handled entirely on the PC (it flips the decoded frame
> horizontally before display and before the virtual camera), so there is **no**
> mirror field in this message — the phone never needs to know.

### 6.6 `STATUS` (Phone → PC)
```json
{ "ok": true, "active_camera": "2",
  "stream": { "width": 1280, "height": 720, "fps": 30, "bitrate_kbps": 6000 },
  "message": "switched" }
```

### 6.7 `VIDEO_CONFIG` (Phone → PC)
```json
{ "codec": "h264", "width": 1280, "height": 720, "fps": 30,
  "orientation": 0, "camera_id": "0" }
```

### 6.8 `ERROR` (either)
```json
{ "code": "CAMERA_OPEN_FAILED", "fatal": false, "message": "Lens busy" }
```

---

## 7. Optional Wi-Fi discovery (UDP)

To avoid typing the IP, the PC MAY broadcast a discovery probe and the phone MAY
answer. This is optional; manual IP entry always works.

* PC broadcasts UDP to `255.255.255.255:4748` payload `CUMALICA-DISCOVER-1`.
* Phone replies (unicast) with JSON: `{"name":"Pixel 7","port":4747,"v":1}`.

---

## 8. Versioning

* `v` is the protocol major version. This document is `v = 1`.
* A side that receives a higher `v` than it supports SHOULD continue if it can parse
  the fields it knows, or send `ERROR {"code":"VERSION","fatal":true}` and close.
