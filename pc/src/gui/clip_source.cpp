#include "clip_source.h"

#include <windows.h>
#include <timeapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <gdiplus.h>
#include <gdiplusimaging.h>
#include <vector>
#include <algorithm>
#include <chrono>
#include <thread>
#include <cwctype>

#pragma comment(lib, "Mf.lib")
#pragma comment(lib, "Mfplat.lib")
#pragma comment(lib, "Mfreadwrite.lib")
#pragma comment(lib, "Mfuuid.lib")
#pragma comment(lib, "Ole32.lib")
#pragma comment(lib, "Gdiplus.lib")
#pragma comment(lib, "Winmm.lib")   // timeBeginPeriod for accurate frame pacing

namespace cumalica {

ClipSource::~ClipSource() { stop(); }

void ClipSource::cache_last(const uint8_t* bgra, int w, int h) {
    std::lock_guard<std::mutex> lk(last_mtx_);
    last_.assign(bgra, bgra + (size_t)w * h * 4);
    last_w_ = w; last_h_ = h;
}

bool ClipSource::last_frame(std::vector<uint8_t>& out, int& w, int& h) {
    std::lock_guard<std::mutex> lk(last_mtx_);
    if (last_.empty()) return false;
    out = last_; w = last_w_; h = last_h_;
    return true;
}

void ClipSource::stop() {
    stop_.store(true);
    if (thread_.joinable()) thread_.join();
}

bool ClipSource::is_video_ext(const std::wstring& path) {
    auto dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring e = path.substr(dot + 1);
    for (auto& c : e) c = (wchar_t)towlower(c);
    static const wchar_t* vids[] = {L"mp4", L"mov", L"m4v", L"avi", L"wmv", L"mkv",
                                    L"webm", L"flv", L"mpg", L"mpeg", L"ts", L"3gp",
                                    L"asf", L"mts", L"m2ts"};
    for (auto v : vids) if (e == v) return true;
    return false;
}

bool ClipSource::start(const std::wstring& path, FrameFn on_frame, std::atomic<bool>* active) {
    on_frame_ = std::move(on_frame);
    active_ = active;
    stop_.store(false);
    if (is_video_ext(path)) thread_ = std::thread(&ClipSource::run_video, this, path);
    else                    thread_ = std::thread(&ClipSource::run_gif, this, path);
    return true;
}

bool ClipSource::start_device(const std::wstring& symlink, FrameFn on_frame, std::atomic<bool>* active) {
    on_frame_ = std::move(on_frame);
    active_ = active;
    stop_.store(false);
    thread_ = std::thread(&ClipSource::run_camera, this, symlink);
    return true;
}

// Enumerate PC video capture devices (friendly name + symbolic link), skipping our vcam.
std::vector<std::pair<std::wstring, std::wstring>> list_cameras() {
    std::vector<std::pair<std::wstring, std::wstring>> out;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(MFStartup(MF_VERSION))) {
        IMFAttributes* attr = nullptr;
        if (SUCCEEDED(MFCreateAttributes(&attr, 1))) {
            attr->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                          MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
            IMFActivate** devs = nullptr; UINT32 count = 0;
            if (SUCCEEDED(MFEnumDeviceSources(attr, &devs, &count))) {
                for (UINT32 i = 0; i < count; ++i) {
                    wchar_t* name = nullptr; UINT32 nl = 0;
                    devs[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &nl);
                    wchar_t* link = nullptr; UINT32 ll = 0;
                    devs[i]->GetAllocatedString(
                        MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, &link, &ll);
                    std::wstring n = name ? name : L"Camera", s = link ? link : L"";
                    if (!s.empty() && n.find(L"Cumalica") == std::wstring::npos)
                        out.emplace_back(n, s);          // skip our own virtual camera
                    if (name) CoTaskMemFree(name);
                    if (link) CoTaskMemFree(link);
                    devs[i]->Release();
                }
                if (devs) CoTaskMemFree(devs);
            }
            attr->Release();
        }
        MFShutdown();
    }
    CoUninitialize();
    return out;
}

// Live PC camera via Media Foundation. Like run_video but reads from a capture device and
// never loops/EOFs — the camera itself paces frame delivery (ReadSample blocks).
void ClipSource::run_camera(std::wstring symlink) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(MFStartup(MF_VERSION))) { CoUninitialize(); return; }

    IMFAttributes* dattr = nullptr; MFCreateAttributes(&dattr, 2);
    dattr->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    dattr->SetString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, symlink.c_str());
    IMFMediaSource* dev = nullptr;
    HRESULT hr = MFCreateDeviceSource(dattr, &dev);
    if (dattr) dattr->Release();
    if (FAILED(hr) || !dev) { MFShutdown(); CoUninitialize(); return; }

    IMFAttributes* rattr = nullptr; MFCreateAttributes(&rattr, 2);
    rattr->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
    rattr->SetUINT32(MF_LOW_LATENCY, TRUE);   // minimize pipeline buffering (less delay)
    IMFSourceReader* reader = nullptr;
    hr = MFCreateSourceReaderFromMediaSource(dev, rattr, &reader);
    if (rattr) rattr->Release();
    if (FAILED(hr) || !reader) { dev->Release(); MFShutdown(); CoUninitialize(); return; }

    // Lock the camera to its smoothest native mode. If we only ask for RGB32, MF often
    // defaults to the camera's highest resolution at a low framerate (laggy ~10fps). So we
    // enumerate native modes and pick the highest framerate (cap 30) at a sensible size.
    {
        IMFMediaType* best = nullptr; double bestScore = -1;
        DWORD ni = 0; IMFMediaType* nt = nullptr;
        while (SUCCEEDED(reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, ni, &nt)) && nt) {
            UINT32 w = 0, h = 0; MFGetAttributeSize(nt, MF_MT_FRAME_SIZE, &w, &h);
            UINT32 num = 0, den = 0; MFGetAttributeRatio(nt, MF_MT_FRAME_RATE, &num, &den);
            double fps = den ? double(num) / den : 0;
            double capFps = fps > 30 ? 30 : fps;             // don't chase 60 over a good 30
            double res = double(w) * h; if (res > 1920.0 * 1080) res = 1920.0 * 1080;
            double score = capFps * 1e7 + res;               // framerate first, then resolution
            if (score > bestScore) { bestScore = score; if (best) best->Release(); best = nt; best->AddRef(); }
            nt->Release(); nt = nullptr; ++ni;
        }
        if (best) { reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, best); best->Release(); }
    }

    IMFMediaType* want = nullptr; MFCreateMediaType(&want);
    want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    want->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, want);
    if (want) want->Release();

    int W = 0, H = 0; LONG stride = 0;
    IMFMediaType* cur = nullptr;
    if (SUCCEEDED(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur)) && cur) {
        UINT32 w32 = 0, h32 = 0; MFGetAttributeSize(cur, MF_MT_FRAME_SIZE, &w32, &h32);
        W = (int)w32; H = (int)h32;
        UINT32 s = 0; stride = SUCCEEDED(cur->GetUINT32(MF_MT_DEFAULT_STRIDE, &s)) ? (LONG)s : (LONG)(W * 4);
        cur->Release();
    }
    if (W <= 0 || H <= 0) { reader->Release(); dev->Release(); MFShutdown(); CoUninitialize(); return; }
    w_.store(W); h_.store(H);
    const int astride = stride < 0 ? -stride : stride;
    const bool bottomUp = stride < 0;
    std::vector<uint8_t> bgra((size_t)W * H * 4);

    while (!stop_.load()) {
        if (active_ && !active_->load()) { Sleep(40); continue; }
        DWORD flags = 0; LONGLONG ts = 0; IMFSample* sample = nullptr;
        if (FAILED(reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr,
                                      &flags, &ts, &sample)))
            break;
        if (!sample) { Sleep(5); continue; }             // stream tick / no frame yet
        IMFMediaBuffer* buf = nullptr;
        if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf)) && buf) {
            BYTE* data = nullptr; DWORD len = 0;
            if (SUCCEEDED(buf->Lock(&data, nullptr, &len))) {
                for (int r = 0; r < H; ++r) {
                    const uint8_t* srow = bottomUp ? data + (size_t)(H - 1 - r) * astride
                                                   : data + (size_t)r * astride;
                    memcpy(bgra.data() + (size_t)r * W * 4, srow, (size_t)W * 4);
                }
                buf->Unlock();
                ready_.store(true);
                cache_last(bgra.data(), W, H);
                if (active_ && active_->load() && on_frame_) on_frame_(bgra.data(), W, H);
            }
            buf->Release();
        }
        sample->Release();                                // the camera paces delivery; no sleep
    }
    reader->Release();
    dev->Release();
    MFShutdown();
    CoUninitialize();
}

// ---- Video via Media Foundation (decodes mp4/mov/avi/wmv/... to RGB32) ----
void ClipSource::run_video(std::wstring path) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(MFStartup(MF_VERSION))) { CoUninitialize(); return; }

    IMFAttributes* attr = nullptr;
    IMFSourceReader* reader = nullptr;
    if (SUCCEEDED(MFCreateAttributes(&attr, 1)))
        attr->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
    HRESULT hr = MFCreateSourceReaderFromURL(path.c_str(), attr, &reader);
    if (attr) attr->Release();
    if (FAILED(hr) || !reader) { MFShutdown(); CoUninitialize(); return; }

    reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
    reader->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);

    IMFMediaType* want = nullptr;
    MFCreateMediaType(&want);
    want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    want->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    hr = reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, want);
    if (want) want->Release();
    if (FAILED(hr)) { reader->Release(); MFShutdown(); CoUninitialize(); return; }

    int W = 0, H = 0; LONG stride = 0;
    IMFMediaType* cur = nullptr;
    if (SUCCEEDED(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur)) && cur) {
        UINT32 w32 = 0, h32 = 0;
        MFGetAttributeSize(cur, MF_MT_FRAME_SIZE, &w32, &h32);
        W = (int)w32; H = (int)h32;
        UINT32 s = 0;
        stride = (SUCCEEDED(cur->GetUINT32(MF_MT_DEFAULT_STRIDE, &s))) ? (LONG)s : (LONG)(W * 4);
        cur->Release();
    }
    if (W <= 0 || H <= 0) { reader->Release(); MFShutdown(); CoUninitialize(); return; }
    w_.store(W); h_.store(H);

    const int astride = stride < 0 ? -stride : stride;
    const bool bottomUp = stride < 0;
    std::vector<uint8_t> bgra((size_t)W * H * 4);

    timeBeginPeriod(1);                                   // 1ms timer for accurate pacing
    auto next = std::chrono::steady_clock::now();         // when the next frame is due
    while (!stop_.load()) {
        if (active_ && !active_->load()) {                // paused: idle, don't accumulate time
            Sleep(40); next = std::chrono::steady_clock::now(); continue;
        }
        DWORD flags = 0; LONGLONG ts = 0; IMFSample* sample = nullptr;
        if (FAILED(reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr,
                                      &flags, &ts, &sample)))
            break;
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {        // loop back to the start
            if (sample) sample->Release();
            PROPVARIANT pos; PropVariantInit(&pos); pos.vt = VT_I8; pos.hVal.QuadPart = 0;
            reader->SetCurrentPosition(GUID_NULL, pos);
            PropVariantClear(&pos);
            continue;
        }
        if (!sample) continue;
        IMFMediaBuffer* buf = nullptr;
        if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf)) && buf) {
            BYTE* data = nullptr; DWORD len = 0;
            if (SUCCEEDED(buf->Lock(&data, nullptr, &len))) {
                for (int r = 0; r < H; ++r) {
                    const uint8_t* srow = bottomUp ? data + (size_t)(H - 1 - r) * astride
                                                   : data + (size_t)r * astride;
                    memcpy(bgra.data() + (size_t)r * W * 4, srow, (size_t)W * 4);
                }
                buf->Unlock();
                ready_.store(true);
                cache_last(bgra.data(), W, H);   // for instant re-render on transform change
                if (active_ && active_->load() && on_frame_) on_frame_(bgra.data(), W, H);
            }
            buf->Release();
        }
        LONGLONG dur = 0; sample->GetSampleDuration(&dur);
        sample->Release();
        int ms = dur > 0 ? (int)(dur / 10000) : 33;          // frame duration: 100ns -> ms
        ms = std::clamp(ms, 5, 200);
        // Pace to the frame's native duration, accounting for decode/crop time already
        // spent — so playback runs at real-time speed (no slow-mo / speed-up).
        next += std::chrono::milliseconds(ms);
        auto now = std::chrono::steady_clock::now();
        if (next > now) std::this_thread::sleep_until(next);
        else next = now;                                     // behind: drop the wait, no lag build-up
    }
    timeEndPeriod(1);
    reader->Release();
    MFShutdown();
    CoUninitialize();
}

// ---- Animated GIF (and any multi-frame image) via GDI+ ----
void ClipSource::run_gif(std::wstring path) {
    Gdiplus::Bitmap bmp(path.c_str());
    if (bmp.GetLastStatus() != Gdiplus::Ok) return;
    int W = (int)bmp.GetWidth(), H = (int)bmp.GetHeight();
    if (W <= 0 || H <= 0) return;
    w_.store(W); h_.store(H);

    GUID dim = Gdiplus::FrameDimensionTime;
    UINT count = bmp.GetFrameCount(&dim);
    if (count == 0) count = 1;

    std::vector<UINT> delays(count, 10);   // default 100ms (units of 1/100 s)
    UINT sz = bmp.GetPropertyItemSize(PropertyTagFrameDelay);
    if (sz > 0) {
        std::vector<uint8_t> pbuf(sz);
        auto* pi = reinterpret_cast<Gdiplus::PropertyItem*>(pbuf.data());
        if (bmp.GetPropertyItem(PropertyTagFrameDelay, sz, pi) == Gdiplus::Ok && pi->value) {
            UINT n = pi->length / 4;
            const UINT* vals = reinterpret_cast<const UINT*>(pi->value);
            for (UINT i = 0; i < count && i < n; ++i) delays[i] = vals[i] ? vals[i] : 10;
        }
    }

    std::vector<uint8_t> bgra((size_t)W * H * 4);
    UINT i = 0;
    timeBeginPeriod(1);
    auto next = std::chrono::steady_clock::now();
    while (!stop_.load()) {
        if (active_ && !active_->load()) {
            Sleep(40); next = std::chrono::steady_clock::now(); continue;
        }
        bmp.SelectActiveFrame(&dim, i);
        Gdiplus::Rect rc(0, 0, W, H);
        Gdiplus::BitmapData bd;
        if (bmp.LockBits(&rc, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &bd) == Gdiplus::Ok) {
            for (int r = 0; r < H; ++r)
                memcpy(bgra.data() + (size_t)r * W * 4,
                       (uint8_t*)bd.Scan0 + (size_t)r * bd.Stride, (size_t)W * 4);
            bmp.UnlockBits(&bd);
            ready_.store(true);
            cache_last(bgra.data(), W, H);
            if (active_ && active_->load() && on_frame_) on_frame_(bgra.data(), W, H);
        }
        int ms = (int)delays[i] * 10;                        // GIF delay (1/100 s) -> ms
        if (ms < 20) ms = 20;
        next += std::chrono::milliseconds(ms);               // pace at the GIF's real timing
        auto now = std::chrono::steady_clock::now();
        if (next > now) std::this_thread::sleep_until(next);
        else next = now;
        i = (i + 1) % count;
    }
    timeEndPeriod(1);
}

} // namespace cumalica
