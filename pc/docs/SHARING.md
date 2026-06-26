# Sharing Cumalica with friends

Two pieces: the **phone app** (Android APK) and the **PC app** (Windows). Below is
exactly what you send and what your friend does.

## 1. What to send

**Phone (Android):**
- `app-debug.apk` (the Cumalica Phone app).

**PC (Windows) — send the whole folder, not just the .exe:**
Zip up the PC build folder so these stay together:
- `cumalica_gui.exe`  ← the app
- `cumalica_vcam.dll`  ← the virtual-camera plugin (must sit next to the exe)
- `avcodec-*.dll`, `avutil-*.dll`, `swscale-*.dll`, `pkgconf-*.dll`  ← video decoder

> The exe needs `cumalica_vcam.dll` and the FFmpeg DLLs in the **same folder**. If you
> send only the .exe it won't decode video or offer the virtual camera.

## 2. What your friend does — Phone

1. Install `app-debug.apk` (Android will ask to allow installing from this source — OK).
2. Open **Cumalica Phone** → **Start server** → allow Camera.
3. For **Wi-Fi**: the app shows the phone's IP — both phone and PC on the same network.
4. For **USB cable**: enable **Developer options → USB debugging** once (Settings → About
   phone → tap "Build number" 7×, then Developer options → USB debugging).

## 3. What your friend does — PC

1. Unzip the folder anywhere and run **`cumalica_gui.exe`**.
2. **First launch only:** Windows shows a **UAC prompt** ("Do you want to allow…"). Click
   **Yes**. This one-time step installs and registers the **"Cumalica" virtual camera** so
   apps like Zoom/Teams/OBS can use it. (The app does this itself — no scripts.)
   - If they click **No**, the app still works for the live preview window, but the
     virtual camera won't appear in other apps until they reopen and accept.
   - Requires **Windows 11** for the virtual camera (the preview works on Windows 10).
3. Connect to the phone:
   - **Find phone** button (auto-detects over USB cable or Wi-Fi), or
   - type the phone's **IP** for Wi-Fi, or tick **USB cable** for wired.
4. In Zoom/Teams/OBS/Discord, pick **"Cumalica"** as the webcam.

## 4. Notes
- The virtual camera needs **Windows 11**.
- USB mode uses adb-forwarding which the app runs for you; it needs **USB debugging** on
  the phone (a one-time toggle). Wi-Fi needs no special phone setup.
- To remove the virtual camera later: run an elevated command prompt and
  `regsvr32 /u "C:\Program Files\Cumalica\cumalica_vcam.dll"`.
