# Cumalica by Animala

Turn your Android phone(s) into a high‑quality **PC webcam** — and a lot more. Cumalica is a
Windows app that receives live video from the Cumalica phone app over **USB or Wi‑Fi** and
exposes it as a real **virtual camera** ("Cumalica Animala") that Zoom, Teams, OBS, Discord,
etc. can use. It also turns **photos, videos/GIFs, and PC webcams** into camera sources, with
instant hotkey switching, zoom/pan/flip/rotate, and per‑source memory.

> Two apps in this repo: **`pc/`** — the Windows app (C++/Win32 + Media Foundation), and
> **`android/`** — the phone app (Kotlin/Camera2 + MediaCodec H.264).

---

## ✨ Features

### Sources you can switch between
- **Multiple phones at once** — add several over USB and/or Wi‑Fi; every source decodes
  continuously so switching the active one is **instant**.
- **Photos** — any image (PNG/JPG/BMP) as a still camera source.
- **Videos & GIFs** — MP4/MOV/AVI/WMV/MKV/WEBM/… and animated GIFs, played in a **loop** at
  real‑time speed (Media Foundation for video, GDI+ for GIFs).
- **PC cameras** — pick any built‑in/USB webcam or capture device (its smoothest native mode
  is auto‑selected; runs low‑latency).
- A **duplicate guard** keeps the same physical phone from being added twice (USB + Wi‑Fi),
  which would otherwise fight over the single connection.

### The virtual camera
- Real **Full HD 1080p @ 30 fps** virtual camera (`Cumalica Animala`) via the Windows 11
  Media Foundation Frame Server — selectable in any app.
- **Self‑installs** on first run with a single Windows (UAC) approval — no scripts needed.

### Live image controls (work on every source)
- **Zoom** with **drag‑to‑pan** on the preview (only while zoomed; double‑click resets).
- Zoom **fills the frame** — black letterbox margins shrink as you zoom in, and it's
  **rotation‑aware** so rotated content fills too.
- **Mirror** (flip) and **Rotate** 90°, applied instantly.
- **Brightness / Contrast / Saturation** and a one‑click reset.
- Pan direction stays correct under any mirror/rotation combo.

### Phone‑camera controls (for phone sources)
- **Lens switching** (wide / main / tele / macro), **flashlight**, **autofocus on/off** with a
  **manual‑focus** slider, **zoom + pan** (on the sensor), **resolution** (480p/720p/1080p).
- **Battery %** and charging state shown per phone, live.
- **Jitter buffer** (toggle + adjustable ms) to smooth shaky Wi‑Fi.

### Hotkeys
- **Per‑source switch hotkeys** — assign a key/combo to each source; remembered across restarts.
- **Global Mirror and Rotate hotkeys** — act on whatever source is live.
- **Pass‑through, low‑latency** keyboard hook: a hotkey triggers Cumalica **and the key still
  works in your game / other apps** (no input lag — runs on its own thread).
- **Master Hotkeys On/Off** button, plus a "Clear mirror/rotate hotkeys".

### Phone screen mirroring (scrcpy)
- **"Phone screen"** button mirrors + controls the selected phone with bundled **scrcpy** —
  works even before the phone app is open (tap through to Start it).
- Picks the **correct** phone (USB serial or Wi‑Fi IP), and for Wi‑Fi it **auto‑establishes
  the wireless‑debugging adb connection** (mDNS or `adb connect :5555`).
- Uses the app's adb so wireless connections aren't dropped.

### Convenience
- **Remembers your whole setup** — all sources, their settings, hotkeys, and the active one
  are saved and **restored on the next launch**.
- **Auto‑reconnect** per phone with backoff; the phone keeps the server alive with wake/Wi‑Fi
  locks and a PING/PONG keepalive; "new connection always wins" so reconnects never hang.
- Long names are elided in the UI so battery/hotkey columns stay aligned.

---

## 🚀 Download & use (no building required)

Grab the **[latest release](../../releases/latest)**:
- **`Cumalica-by-Animala-Windows.zip`** — the Windows app (self‑contained: exe, virtual‑camera
  DLL, video decoder DLLs, bundled scrcpy, and a camera‑repair script).
- **`Cumalica-Phone.apk`** — the Android app.

### On the phone
1. Install `Cumalica-Phone.apk` (allow install from this source).
2. Open **Cumalica by Animala**, tap **Start server**, allow Camera.
   - **Wi‑Fi:** the app shows the phone's IP (phone + PC on the same network).
   - **USB:** enable Developer options → **USB debugging** once.

### On the PC (Windows 11)
1. Run `cumalica_gui.exe`. First time: click **Yes** on the UAC prompt (installs the virtual
   camera).
2. **Find phone** (auto USB/Wi‑Fi) or type the phone's IP / tick "USB cable", then **Add phone**.
3. In Zoom/Teams/OBS/Discord, pick **"Cumalica Animala"** as the webcam.

> If a friend ran an older version and sees a **test pattern**, run
> `Fix virtual camera (run as admin).bat` from the package once.

---

## 🛠️ Building from source

### PC app (`pc/`)
- **Requirements:** Windows 11, Visual Studio 2022 (MSVC, C++20), CMake, and FFmpeg
  (avcodec/avutil/swscale) via vcpkg. Media Foundation backend is Windows‑only.
- Configure with `-DCUMALICA_USE_MEDIAFOUNDATION=ON` (virtual camera) and
  `-DCUMALICA_USE_FFMPEG=ON -DCUMALICA_FFMPEG_ROOT=<vcpkg triplet dir>` (H.264 decode).
- Build target `cumalica_gui` (the app) and `cumalica_vcam` (the virtual‑camera source DLL).
  The DLL self‑registers from the app on first run.

### Android app (`android/`)
- Open in Android Studio, or `./gradlew :app:assembleDebug`. Output:
  `app/build/outputs/apk/debug/app-debug.apk`.

---

## 📡 Wireless debugging (for "Phone screen" over Wi‑Fi)

scrcpy needs the phone in **adb**, which Cumalica's Wi‑Fi link doesn't provide. Enable it once:
- **Wireless Debugging** (Developer options) → pair with the code, **or**
- one‑time over USB: `adb tcpip 5555`.

After that, "Phone screen" auto‑connects on Wi‑Fi. (A phone app can't enable adb itself — that's
an Android security boundary.)

---

## 🧱 How it works (brief)

- **Protocol:** CPCP v1 — framed TCP on port 4747 (JSON control + H.264 Annex‑B video), UDP
  discovery on 4748.
- **Phone:** Camera2 → MediaCodec H.264 (Surface input), foreground service.
- **PC:** FFmpeg decode → a router (mirror/rotate/adjust) → preview + virtual camera. Only the
  active source feeds the router; the virtual camera is a session‑0 Frame Server source backed
  by a file‑mapped shared frame buffer.

---

## License

Personal project shared as‑is. scrcpy is bundled under its own (Apache‑2.0) license.
