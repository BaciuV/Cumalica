// Cumalica console client — drives a DeviceSession against the phone:
// performs the handshake, prints the camera list, lets you switch cameras, and
// reports stream statistics. This is the integration/test harness for the
// communication layer (a GUI front-end can reuse DeviceSession unchanged).
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "../common/log.h"
#include "../net/adb_transport.h"
#include "../net/tcp_client.h"
#include "../session/device_session.h"
#include "../video/stats_sink.h"

using namespace cumalica;

#ifdef CUMALICA_USE_MEDIAFOUNDATION
#include <windows.h>
#include <mfidl.h>
#include <mfapi.h>
#include <mfreadwrite.h>
#include <mfvirtualcamera.h>
#include <ks.h>
#include <ksproxy.h>
#include "../vcam/vcam_contract.h"
static void save_bmp32(const char* path, const uint8_t* bgra, int w, int h) {
    FILE* f = std::fopen(path, "wb");
    if (!f) return;
    uint32_t imgSize = uint32_t(w) * h * 4;
    uint32_t fileSize = 54 + imgSize;
    uint8_t fh[14] = {'B','M', 0,0,0,0, 0,0,0,0, 54,0,0,0};
    std::memcpy(fh + 2, &fileSize, 4);
    uint8_t ih[40] = {40,0,0,0};
    int32_t W = w, Hneg = -h; uint16_t planes = 1, bpp = 32;
    std::memcpy(ih + 4, &W, 4); std::memcpy(ih + 8, &Hneg, 4);   // negative = top-down
    std::memcpy(ih + 12, &planes, 2); std::memcpy(ih + 14, &bpp, 2);
    std::memcpy(ih + 20, &imgSize, 4);
    std::fwrite(fh, 1, 14, f); std::fwrite(ih, 1, 40, f);
    std::fwrite(bgra, 1, imgSize, f);
    std::fclose(f);
}

static int grab_cumalica() {
    setvbuf(stdout, nullptr, _IONBF, 0);   // unbuffered so progress shows even if we hang
    std::printf("step: MFStartup\n");
    if (FAILED(MFStartup(MF_VERSION))) return 1;
    IMFAttributes* attrs = nullptr; MFCreateAttributes(&attrs, 1);
    attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    IMFActivate** devs = nullptr; UINT32 n = 0;
    MFEnumDeviceSources(attrs, &devs, &n);
    std::printf("step: enumerated %u devices\n", n);
    IMFMediaSource* source = nullptr;
    for (UINT32 i = 0; i < n; ++i) {
        wchar_t nm[256] = L""; UINT32 l = 0;
        devs[i]->GetString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, nm, 256, &l);
        if (!source && wcsstr(nm, L"Cumalica")) {
            std::printf("step: activating Cumalica...\n");
            HRESULT ah = devs[i]->ActivateObject(IID_PPV_ARGS(&source));
            std::printf("step: ActivateObject -> 0x%08lx\n", long(ah));
        }
        devs[i]->Release();
    }
    if (devs) CoTaskMemFree(devs);
    attrs->Release();
    if (!source) { std::printf("Cumalica source not found (is the app running?)\n"); return 1; }

    std::printf("step: creating source reader...\n");
    IMFSourceReader* reader = nullptr;
    HRESULT crh = MFCreateSourceReaderFromMediaSource(source, nullptr, &reader);
    std::printf("step: reader -> 0x%08lx\n", long(crh));
    IMFMediaType* mt = nullptr; MFCreateMediaType(&mt);
    mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    mt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);   // native: no converter inserted
    HRESULT smt = reader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, mt);
    std::printf("SetCurrentMediaType(NV12) -> 0x%08lx\n", long(smt));
    mt->Release();

    std::printf("step: reading samples...\n");
    IMFSample* sample = nullptr;
    for (int tries = 0; tries < 200 && !sample; ++tries) {
        DWORD sidx = 0, flags = 0; LONGLONG ts = 0;
        HRESULT rh = reader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
                                        &sidx, &flags, &ts, &sample);
        if (tries < 3 || sample) std::printf("  ReadSample[%d] hr=0x%08lx flags=0x%lx sample=%p\n",
                                             tries, long(rh), (unsigned long)flags, (void*)sample);
        if (FAILED(rh)) { std::printf("ReadSample failed 0x%08lx\n", long(rh)); break; }
        if (!sample) Sleep(10);
    }
    if (sample) {
        IMFMediaBuffer* buf = nullptr; sample->ConvertToContiguousBuffer(&buf);
        BYTE* d = nullptr; DWORD len = 0; buf->Lock(&d, nullptr, &len);
        const int W = 1280, H = 720;
        static std::vector<uint8_t> bgra(size_t(W) * H * 4);
        const uint8_t* yp = d; const uint8_t* uvp = d + W * H;
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                int Y = yp[y * W + x] - 16;
                int U = uvp[(y / 2) * W + (x & ~1)] - 128;
                int V = uvp[(y / 2) * W + (x & ~1) + 1] - 128;
                auto cl = [](int v) { return uint8_t(v < 0 ? 0 : (v > 255 ? 255 : v)); };
                uint8_t* px = &bgra[(size_t(y) * W + x) * 4];
                px[0] = cl((298 * Y + 516 * U + 128) >> 8);          // B
                px[1] = cl((298 * Y - 100 * U - 208 * V + 128) >> 8); // G
                px[2] = cl((298 * Y + 409 * V + 128) >> 8);          // R
                px[3] = 255;
            }
        save_bmp32("out\\cumalica_grab.bmp", bgra.data(), W, H);
        buf->Unlock();
        std::printf("Grabbed a frame from Cumalica -> out\\cumalica_grab.bmp (%lu bytes)\n", len);
        std::fflush(stdout);
        ExitProcess(0);   // skip blocking teardown of the live source
    }
    std::printf("No frame received from Cumalica.\n");
    std::fflush(stdout);
    ExitProcess(1);
}

// Measures the virtual camera's actual delivered frame rate over a few seconds.
static int measure_cumalica() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (FAILED(MFStartup(MF_VERSION))) return 1;
    IMFAttributes* attrs = nullptr; MFCreateAttributes(&attrs, 1);
    attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    IMFActivate** devs = nullptr; UINT32 n = 0;
    MFEnumDeviceSources(attrs, &devs, &n);
    IMFMediaSource* source = nullptr;
    for (UINT32 i = 0; i < n; ++i) {
        wchar_t nm[256] = L""; UINT32 l = 0;
        devs[i]->GetString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, nm, 256, &l);
        if (!source && wcsstr(nm, L"Cumalica")) devs[i]->ActivateObject(IID_PPV_ARGS(&source));
        devs[i]->Release();
    }
    if (devs) CoTaskMemFree(devs);
    attrs->Release();
    if (!source) { std::printf("Cumalica not found (is the app running?)\n"); return 1; }

    IMFSourceReader* reader = nullptr;
    MFCreateSourceReaderFromMediaSource(source, nullptr, &reader);
    IMFMediaType* mt = nullptr; MFCreateMediaType(&mt);
    mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    mt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    reader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, mt);
    mt->Release();
    int frames = 0;
    ULONGLONG t0 = GetTickCount64(), now = t0;
    const ULONGLONG kRunMs = 3000;
    while ((now = GetTickCount64()) - t0 < kRunMs) {
        DWORD sidx = 0, flags = 0; LONGLONG ts = 0; IMFSample* s = nullptr;
        HRESULT rh = reader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
                                        &sidx, &flags, &ts, &s);
        if (FAILED(rh)) { Sleep(2); continue; }   // transient; keep timing the window
        if (s) { ++frames; s->Release(); }
    }
    double secs = (GetTickCount64() - t0) / 1000.0;
    std::printf("Cumalica delivered %d frames in %.2fs = %.1f fps\n", frames, secs, frames / secs);
    std::fflush(stdout);
    ExitProcess(0);
}

static int list_cameras() {
    if (FAILED(MFStartup(MF_VERSION))) return 1;
    IMFAttributes* attrs = nullptr;
    MFCreateAttributes(&attrs, 1);
    attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                   MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    IMFActivate** devices = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFEnumDeviceSources(attrs, &devices, &count);
    std::printf("Video capture devices Windows sees (%u):\n", SUCCEEDED(hr) ? count : 0);
    for (UINT32 i = 0; i < count; ++i) {
        wchar_t name[256] = L"?"; UINT32 len = 0;
        devices[i]->GetString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, name, 256, &len);
        std::printf("  [%u] %ls\n", i, name);
        devices[i]->Release();
    }
    if (devices) CoTaskMemFree(devices);
    attrs->Release();
    MFShutdown();
    return 0;
}

static int vcam_selftest() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IUnknown* unk = nullptr;
    HRESULT hr = CoCreateInstance(cumalica::vcam::kCumalicaVCamCLSID, nullptr,
                                  CLSCTX_INPROC_SERVER, IID_IUnknown, (void**)&unk);
    std::printf("CoCreateInstance source: 0x%08lx\n", hr);
    if (FAILED(hr)) { CoUninitialize(); return 1; }
    auto check = [&](REFIID iid, const char* name) {
        void* p = nullptr;
        HRESULT h = unk->QueryInterface(iid, &p);
        std::printf("  QI %-30s 0x%08lx %s\n", name, h, SUCCEEDED(h) ? "OK" : "FAIL");
        if (p) ((IUnknown*)p)->Release();
    };
    check(__uuidof(IMFMediaSource), "IMFMediaSource");
    check(__uuidof(IMFMediaSourceEx), "IMFMediaSourceEx");
    check(__uuidof(IMFMediaEventGenerator), "IMFMediaEventGenerator");
    check(__uuidof(IMFGetService), "IMFGetService");
    check(__uuidof(IKsControl), "IKsControl");
    check(__uuidof(IMFSampleAllocatorControl), "IMFSampleAllocatorControl");
    unk->Release();
    CoUninitialize();
    return 0;
}
#endif

namespace {

constexpr uint16_t kDefaultPort = 4747;

void print_usage(const char* exe) {
    std::printf(
        "Cumalica PC client\n"
        "Usage: %s [options]\n"
        "  --host <ip>        Phone IP for Wi-Fi (default 127.0.0.1)\n"
        "  --port <n>         Port (default %u)\n"
        "  --usb              Use USB: run `adb forward` and connect to localhost\n"
        "  --width <n>        Desired width  (default 1280)\n"
        "  --height <n>       Desired height (default 720)\n"
        "  --fps <n>          Desired fps    (default 30)\n"
        "  --bitrate <kbps>   Desired bitrate (default 6000)\n"
        "  --verbose          Debug logging\n"
        "\nInteractive commands once connected:\n"
        "  list               Re-print the camera list\n"
        "  use <id>           Switch to camera <id> (wide/main/macro lens)\n"
        "  fps <n>            Change frame rate\n"
        "  quit               Disconnect and exit\n",
        exe, kDefaultPort);
}

void print_cameras(const std::vector<CameraInfo>& cams, const std::string& active) {
    std::printf("\n  %-4s %-14s %-8s %-10s %-7s %s\n",
                "id", "label", "facing", "type", "flash", "max");
    std::printf("  -------------------------------------------------------------\n");
    for (const auto& c : cams) {
        char dims[32];
        std::snprintf(dims, sizeof(dims), "%dx%d", c.max_width, c.max_height);
        std::printf("  %-4s %-14s %-8s %-10s %-7s %s%s\n",
                    c.id.c_str(), c.label.c_str(), c.facing.c_str(), c.type.c_str(),
                    c.has_flash ? "yes" : "no", dims,
                    c.id == active ? "  <-- active" : "");
    }
    std::printf("\n");
}

} // namespace

int main(int argc, char** argv) {
#ifdef CUMALICA_USE_MEDIAFOUNDATION
    if (argc > 1 && std::string(argv[1]) == "--vcam-selftest") return vcam_selftest();
    if (argc > 1 && std::string(argv[1]) == "--list-cameras") return list_cameras();
    if (argc > 1 && std::string(argv[1]) == "--grab-cumalica") return grab_cumalica();
    if (argc > 1 && std::string(argv[1]) == "--measure-cumalica") return measure_cumalica();
#endif
    std::string host = "127.0.0.1";
    uint16_t port = kDefaultPort;
    bool usb = false;
    StreamParams desired;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return (i + 1 < argc) ? argv[++i] : ""; };
        if (a == "--host") host = next();
        else if (a == "--port") port = uint16_t(std::stoi(next()));
        else if (a == "--usb") usb = true;
        else if (a == "--width") desired.width = std::stoi(next());
        else if (a == "--height") desired.height = std::stoi(next());
        else if (a == "--fps") desired.fps = std::stoi(next());
        else if (a == "--bitrate") desired.bitrate_kbps = std::stoi(next());
        else if (a == "--verbose") Log::level() = LogLevel::Debug;
        else if (a == "--help" || a == "-h") { print_usage(argv[0]); return 0; }
        else { std::fprintf(stderr, "unknown option: %s\n", a.c_str()); print_usage(argv[0]); return 1; }
    }

    WinsockGuard winsock;
    if (!winsock.ok()) return 1;

    if (usb) {
        if (!adb_device_present()) {
            std::fprintf(stderr, "No adb device found. Enable USB debugging and plug in the phone.\n");
            return 1;
        }
        if (!adb_forward(port, port)) return 1;
        host = "127.0.0.1";
    }

    StreamStatsSink stats;
    DeviceSession session;
    session.set_desired(desired);
    session.set_video_sink(&stats);

    SessionCallbacks cb;
    cb.on_ready = [](const HelloAck& ack) {
        std::printf("\nConnected to '%s' (protocol v%d)\n", ack.device.c_str(), ack.v);
    };
    cb.on_camera_list = [&](const std::vector<CameraInfo>& cams) {
        print_cameras(cams, session.active_camera());
    };
    cb.on_status = [](const Status& s) {
        std::printf("[status] %s active_camera=%s %s\n",
                    s.ok ? "ok" : "FAIL", s.active_camera.c_str(), s.message.c_str());
    };
    cb.on_error = [](const ErrorMsg& e) {
        std::fprintf(stderr, "[phone error] %s%s: %s\n",
                     e.code.c_str(), e.fatal ? " (fatal)" : "", e.message.c_str());
    };
    cb.on_disconnect = [] { std::printf("\nDisconnected.\n"); };
    session.set_callbacks(cb);

    std::printf("Connecting to %s:%u%s ...\n", host.c_str(), port, usb ? " (USB)" : "");
    if (!session.start(host, port)) {
        std::fprintf(stderr, "Failed to connect / handshake.\n");
        if (usb) adb_remove_forward(port);
        return 1;
    }

    std::printf("Type a command (list / use <id> / fps <n> / quit):\n");
    std::string line;
    while (session.state() != SessionState::Disconnected && std::getline(std::cin, line)) {
        // Strip a leading UTF-8 BOM and trailing CR/whitespace.
        if (line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();

        if (line == "quit" || line == "exit") break;
        if (line == "list") {
            print_cameras(session.cameras(), session.active_camera());
        } else if (line.rfind("use ", 0) == 0) {
            session.switch_camera(line.substr(4));
        } else if (line.rfind("fps ", 0) == 0) {
            SetParams p; p.fps = std::stoi(line.substr(4));
            session.set_params(p);
        } else if (!line.empty()) {
            std::printf("unknown command: %s\n", line.c_str());
        }
    }

    session.stop();
    if (usb) adb_remove_forward(port);
    return 0;
}
