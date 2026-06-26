#include "virtual_camera.h"
#include <vector>
#include "../common/log.h"
#include "../vcam/vcam_contract.h"

#ifdef CUMALICA_USE_MEDIAFOUNDATION
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfvirtualcamera.h>
#include <wrl/client.h>
#pragma comment(lib, "mfsensorgroup.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfuuid.lib")
#endif

namespace cumalica {

using namespace cumalica::vcam;

struct VirtualCamera::Impl {
#ifdef CUMALICA_USE_MEDIAFOUNDATION
    Microsoft::WRL::ComPtr<IMFVirtualCamera> vcam;
    bool mf_started = false;
#endif
    HANDLE file = INVALID_HANDLE_VALUE;
    HANDLE map = nullptr;
    uint8_t* view = nullptr;
    uint32_t sequence = 0;
    std::vector<uint8_t> nv12;
    bool running = false;

    bool open_shared() {
        // File-backed so it's visible to the session-0 / AppContainer Frame Server.
        file = CreateFileW(kSharedFilePath, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            LOGE("vcam", "cannot open %ls (run register_vcam.ps1 as admin to create it)",
                 kSharedFilePath);
            return false;
        }
        map = CreateFileMappingW(file, nullptr, PAGE_READWRITE, 0, kSharedSize, nullptr);
        if (!map) return false;
        view = static_cast<uint8_t*>(MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, kSharedSize));
        if (!view) return false;
        auto* h = reinterpret_cast<SharedFrameHeader*>(view);
        h->magic = kFrameMagic;
        h->width = kVCamWidth;
        h->height = kVCamHeight;
        h->format = 0;       // NV12
        h->sequence = 0;     // no frame yet
        h->data_size = kNV12Size;
        h->pts_100ns = 0;
        nv12.resize(kNV12Size);
        return true;
    }

    void close_shared() {
        if (view) { UnmapViewOfFile(view); view = nullptr; }
        if (map) { CloseHandle(map); map = nullptr; }
        if (file != INVALID_HANDLE_VALUE) { CloseHandle(file); file = INVALID_HANDLE_VALUE; }
    }
};

VirtualCamera::VirtualCamera() : impl_(std::make_unique<Impl>()) {}
VirtualCamera::~VirtualCamera() { stop(); }

bool VirtualCamera::available() {
#ifdef CUMALICA_USE_MEDIAFOUNDATION
    return true;
#else
    return false;
#endif
}

bool VirtualCamera::start(int /*width*/, int /*height*/, int /*fps*/) {
#ifdef CUMALICA_USE_MEDIAFOUNDATION
    if (impl_->running) return true;
    if (!impl_->open_shared()) {
        LOGE("vcam", "failed to create shared frame memory");
        return false;
    }

    HRESULT hr = MFStartup(MF_VERSION);
    if (FAILED(hr)) { LOGE("vcam", "MFStartup failed 0x%08x", hr); return false; }
    impl_->mf_started = true;

    wchar_t clsid[64];
    StringFromGUID2(kCumalicaVCamCLSID, clsid, 64);

    hr = MFCreateVirtualCamera(MFVirtualCameraType_SoftwareCameraSource,
                               MFVirtualCameraLifetime_Session,
                               MFVirtualCameraAccess_CurrentUser,
                               kVCamFriendlyName, clsid, nullptr, 0, &impl_->vcam);
    if (FAILED(hr)) {
        LOGW("vcam", "MFCreateVirtualCamera failed 0x%08x "
                     "(is the source DLL registered? run tools\\register_vcam.ps1 as admin)", hr);
        return false;
    }
    hr = impl_->vcam->Start(nullptr);
    if (FAILED(hr)) {
        if (hr == REGDB_E_CLASSNOTREG)
            LOGW("vcam", "virtual camera source not registered — run "
                         "tools\\register_vcam.ps1 as administrator once, then restart");
        else
            LOGW("vcam", "IMFVirtualCamera::Start failed 0x%08x", hr);
        impl_->vcam->Remove();
        impl_->vcam.Reset();
        return false;
    }
    impl_->running = true;
    LOGI("vcam", "virtual camera \"Cumalica\" is live (selectable in other apps)");
    return true;
#else
    LOGW("vcam", "virtual camera not built (reconfigure with -DCUMALICA_USE_MEDIAFOUNDATION=ON)");
    return false;
#endif
}

void VirtualCamera::stop() {
#ifdef CUMALICA_USE_MEDIAFOUNDATION
    if (impl_->vcam) {
        impl_->vcam->Stop();
        impl_->vcam->Remove();
        impl_->vcam.Reset();
    }
    if (impl_->mf_started) { MFShutdown(); impl_->mf_started = false; }
#endif
    if (impl_) { impl_->running = false; impl_->close_shared(); }
}

void VirtualCamera::on_decoded_frame(const DecodedFrame& frame) {
    if (!impl_->running || !impl_->view) return;
    if (frame.format != PixelFormat::BGRA || frame.data.empty()) return;

    bgra_to_nv12_scaled(frame.data.data(), frame.width, frame.height, impl_->nv12.data());

    // Seqlock write: bump to an odd sequence (reader treats odd = mid-write and
    // ignores/retries), copy the frame, then bump to the next even sequence.
    auto* h = reinterpret_cast<SharedFrameHeader*>(impl_->view);
    h->sequence = ++impl_->sequence;          // odd
    MemoryBarrier();
    h->pts_100ns = uint64_t(frame.pts_ms) * 10000ull;
    memcpy(impl_->view + sizeof(SharedFrameHeader), impl_->nv12.data(), kNV12Size);
    MemoryBarrier();
    h->sequence = ++impl_->sequence;          // even = frame complete
}

} // namespace cumalica
