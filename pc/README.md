# Cumalica

Use your Android phone as a PC webcam (à la DroidCam), with the ability to switch
between the phone's physical lenses — **wide / main / macro / tele / front**.

* **PC app** (this repo, C++): connects to the phone, receives an H.264 stream,
  decodes it, and exposes it as a **virtual webcam** + a preview window.
* **Android app** (built separately in Android Studio): captures the camera,
  H.264-encodes it, and streams over Wi-Fi or USB. See
  [`docs/ANDROID_INTEGRATION.md`](docs/ANDROID_INTEGRATION.md).

The two halves talk over the protocol in [`docs/PROTOCOL.md`](docs/PROTOCOL.md).

## Status

| Area | State |
|------|-------|
| Wire protocol (framing, control, video) | ✅ defined + implemented |
| TCP transport — Wi-Fi | ✅ working |
| Wired USB via **USB tethering** (no USB debugging) | ✅ working (auto-detects phone IP) |
| Handshake, camera list, **lens switching** (wide/main/macro) | ✅ working (validated vs mock phone) |
| GUI app: preview, connect bar, lens dropdown | ✅ working |
| Controls: **flashlight, mirror**, zoom, autofocus, mic, rotate | ✅ working |
| **Resolution** (480/720/1080p) + **frame-rate** selectors | ✅ working |
| Keepalive (ping/pong), reconnect-safe teardown | ✅ working |
| Console client / test harness | ✅ working |
| H.264 decode (FFmpeg) | ✅ working (`-DCUMALICA_USE_FFMPEG=ON`); real video needs the phone |
| Virtual webcam (so Zoom/Teams see "Cumalica") | ✅ built (Win11 Media Foundation source DLL `cumalica_vcam.dll`); needs one-time admin registration — see below |
| Android phone app | ⬜ you build it — see `docs/ANDROID_INTEGRATION.md` |

## Architecture

```
        DeviceSession (session/)            video sink            consumers
  ┌───────────────────────────────┐    ┌──────────────┐     ┌────────────────┐
  │ TcpClient (net/)              ─┼──► │ H264Decoder  │ ──► │ VirtualCamera   │
  │   • frame codec (net/frame.h) │    │ (video/)     │     │ PreviewWindow   │
  │   • handshake / state machine │    └──────────────┘     │ (output/)       │
  │   • rx thread + keepalive     │     (or StreamStatsSink) └────────────────┘
  │ control msgs (protocol/)      │
  └───────────────────────────────┘
```

* `src/common/`  — byte buffers, logging, a tiny JSON impl (no external deps).
* `src/net/`     — Winsock TCP client, 12-byte frame codec, adb USB forwarding.
* `src/protocol/`— typed control messages ↔ JSON.
* `src/session/` — `DeviceSession`: the orchestrator (handshake, threads, switching).
* `src/video/`   — `IVideoSink`, H.264 decoder (FFmpeg-gated), stats sink.
* `src/output/`  — virtual camera + preview (`IFrameConsumer`).
* `src/app/`     — console client / test harness.
* `tools/mock_phone.py` — a fake phone that speaks the protocol, for testing the PC
  side without a device.

## Build

Requires CMake ≥ 3.10 and an MSVC toolchain (Visual Studio). The communication core
builds with **no external dependencies** (just Winsock).

```powershell
# From a Developer prompt (or after running vcvars64.bat):
cmake -S . -B out/build/dev -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build out/build/dev
```

Optional backends:

```powershell
# H.264 decode via FFmpeg (e.g. installed through vcpkg):
cmake -S . -B out/build/dev -G Ninja -DCUMALICA_USE_FFMPEG=ON
# Virtual camera via Media Foundation (Windows 11):
cmake -S . -B out/build/dev -G Ninja -DCUMALICA_USE_MEDIAFOUNDATION=ON
```

## Try it without a phone

```powershell
python tools/mock_phone.py            # terminal 1: fake phone on :4747
out/build/dev/src/cumalica.exe --host 127.0.0.1   # terminal 2: the client
```

Then type `list`, `use 2` (switch to the macro lens), `fps 24`, `quit`.

## Enable the virtual camera (so "Cumalica" appears in Zoom/Teams/OBS)

Build with both backends, then register the source DLL **once** as administrator:

```powershell
cmake -S . -B out/build/full -G Ninja -DCMAKE_BUILD_TYPE=Release `
      -DCUMALICA_USE_FFMPEG=ON -DCUMALICA_FFMPEG_ROOT=C:/cvcpkg/inst/x64-windows `
      -DCUMALICA_USE_MEDIAFOUNDATION=ON
cmake --build out/build/full

# one-time, elevated (writes the COM CLSID to HKLM):
powershell -ExecutionPolicy Bypass -File tools\register_vcam.ps1
```

After that, launch `out/build/full/src/cumalica_gui.exe` — it registers a live
**"Cumalica"** camera with the Windows Frame Server on startup (and removes it on exit).
Pick "Cumalica" as your webcam in Zoom/Teams/OBS/Discord. To remove the source:
`register_vcam.ps1 -Unregister` (admin). Requires **Windows 11**.

## Connect to a real phone

```powershell
cumalica --host 192.168.1.42          # Wi-Fi: phone's IP
cumalica --usb                         # USB: runs `adb forward` then localhost
```

> The legacy `CMakeProject1/` folder is the original VS template and is no longer
> built; it can be deleted.
