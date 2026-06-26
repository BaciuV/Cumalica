#include "media_source.h"
#include "vcam_log.h"
#include <mfvirtualcamera.h>
#include <cstdio>

namespace cumalica::vcam {

static const char* guid_str(REFGUID g) {
    static char buf[64];
    wchar_t w[64]; StringFromGUID2(g, w, 64);
    std::snprintf(buf, sizeof(buf), "%ls", w);
    return buf;
}

IFACEMETHODIMP SimpleMediaSource::QueryInterface(REFIID riid, void** ppv) {
    HRESULT hr = Base::QueryInterface(riid, ppv);
    vcam_log("src QI %s -> 0x%08lx", guid_str(riid), long(hr));
    return hr;
}

HRESULT SimpleMediaSource::RuntimeClassInitialize() {
    HRESULT hr = MFCreateEventQueue(&_spEventQueue);
    if (FAILED(hr)) return hr;

    hr = Microsoft::WRL::MakeAndInitialize<SimpleMediaStream>(&_spStream, this);
    if (FAILED(hr)) return hr;

    IMFStreamDescriptor* sds[] = {_spStream->StreamDescriptor()};
    hr = MFCreatePresentationDescriptor(1, sds, &_spPresentationDescriptor);
    if (FAILED(hr)) return hr;
    _spPresentationDescriptor->SelectStream(0);

    // Source attributes — advertise this as a video-capture / software camera source.
    hr = MFCreateAttributes(&_spAttributes, 4);
    if (FAILED(hr)) return hr;
    _spAttributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                           MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    _spAttributes->SetString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, kVCamFriendlyName);
    return S_OK;
}

// ---- IMFMediaEventGenerator ----

IFACEMETHODIMP SimpleMediaSource::BeginGetEvent(IMFAsyncCallback* cb, IUnknown* state) {
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    if (SUCCEEDED(hr)) hr = _spEventQueue->BeginGetEvent(cb, state);
    LeaveCriticalSection(&_lock);
    return hr;
}
IFACEMETHODIMP SimpleMediaSource::EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** ev) {
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    if (SUCCEEDED(hr)) hr = _spEventQueue->EndGetEvent(result, ev);
    LeaveCriticalSection(&_lock);
    return hr;
}
IFACEMETHODIMP SimpleMediaSource::GetEvent(DWORD flags, IMFMediaEvent** ev) {
    ComPtr<IMFMediaEventQueue> q;
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    if (SUCCEEDED(hr)) q = _spEventQueue;
    LeaveCriticalSection(&_lock);
    if (SUCCEEDED(hr)) hr = q->GetEvent(flags, ev);
    return hr;
}
IFACEMETHODIMP SimpleMediaSource::QueueEvent(MediaEventType met, REFGUID ext, HRESULT status,
                                             const PROPVARIANT* value) {
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    if (SUCCEEDED(hr)) hr = _spEventQueue->QueueEventParamVar(met, ext, status, value);
    LeaveCriticalSection(&_lock);
    return hr;
}

// ---- IMFMediaSource ----

IFACEMETHODIMP SimpleMediaSource::GetCharacteristics(DWORD* c) {
    if (!c) return E_POINTER;
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    // Live capture source: tell the pipeline not to gate sample delivery on a
    // presentation clock (a non-live source can stall waiting on timestamps).
    if (SUCCEEDED(hr)) *c = MFMEDIASOURCE_IS_LIVE;
    vcam_log("GetCharacteristics -> 0x%08lx", long(hr));
    LeaveCriticalSection(&_lock);
    return hr;
}

IFACEMETHODIMP SimpleMediaSource::CreatePresentationDescriptor(IMFPresentationDescriptor** pd) {
    if (!pd) return E_POINTER;
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    if (SUCCEEDED(hr)) hr = _spPresentationDescriptor->Clone(pd);
    vcam_log("CreatePresentationDescriptor -> 0x%08lx", long(hr));
    LeaveCriticalSection(&_lock);
    return hr;
}

IFACEMETHODIMP SimpleMediaSource::Start(IMFPresentationDescriptor* pd, const GUID*,
                                        const PROPVARIANT* startPos) {
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    vcam_log("Source Start");
    if (SUCCEEDED(hr)) {
        // Tell consumers about the (single) stream, then mark the source started.
        ComPtr<IMFMediaStream> stream = _spStream.Get();
        ComPtr<IUnknown> streamUnk;
        stream.As(&streamUnk);
        PROPVARIANT v; PropVariantInit(&v);
        v.vt = VT_UNKNOWN; v.punkVal = streamUnk.Get();
        _spEventQueue->QueueEventParamVar(MENewStream, GUID_NULL, S_OK, &v);

        _spStream->SetStreamState(MF_STREAM_STATE_RUNNING);
        _spStream->Start();

        PROPVARIANT sp; PropVariantInit(&sp);
        if (startPos) PropVariantCopy(&sp, startPos); else sp.vt = VT_EMPTY;
        hr = _spEventQueue->QueueEventParamVar(MESourceStarted, GUID_NULL, S_OK, &sp);
        PropVariantClear(&sp);
    }
    LeaveCriticalSection(&_lock);
    return hr;
}

IFACEMETHODIMP SimpleMediaSource::Stop() {
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    if (SUCCEEDED(hr)) {
        _spStream->SetStreamState(MF_STREAM_STATE_STOPPED);
        _spStream->Stop();
        PROPVARIANT v; PropVariantInit(&v); v.vt = VT_EMPTY;
        hr = _spEventQueue->QueueEventParamVar(MESourceStopped, GUID_NULL, S_OK, &v);
    }
    LeaveCriticalSection(&_lock);
    return hr;
}

IFACEMETHODIMP SimpleMediaSource::Pause() { return MF_E_INVALID_STATE_TRANSITION; }

IFACEMETHODIMP SimpleMediaSource::Shutdown() {
    EnterCriticalSection(&_lock);
    _shutdown = true;
    if (_spStream) _spStream->Shutdown();
    if (_spEventQueue) _spEventQueue->Shutdown();
    _spEventQueue.Reset();
    _spPresentationDescriptor.Reset();
    _spAttributes.Reset();
    _spStream.Reset();
    LeaveCriticalSection(&_lock);
    return S_OK;
}

// ---- IMFMediaSourceEx ----

IFACEMETHODIMP SimpleMediaSource::GetSourceAttributes(IMFAttributes** attrs) {
    if (!attrs) return E_POINTER;
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    if (SUCCEEDED(hr)) hr = _spAttributes.CopyTo(attrs);
    vcam_log("GetSourceAttributes -> 0x%08lx", long(hr));
    LeaveCriticalSection(&_lock);
    return hr;
}

IFACEMETHODIMP SimpleMediaSource::GetStreamAttributes(DWORD, IMFAttributes** attrs) {
    if (!attrs) return E_POINTER;
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    if (SUCCEEDED(hr) && _spStream) {
        // The stream descriptor carries the device-stream attributes (category,
        // frame-source type) the Frame Server reads here.
        ComPtr<IMFStreamDescriptor> sd = _spStream->StreamDescriptor();
        hr = sd ? sd.CopyTo(attrs) : E_UNEXPECTED;
    } else if (SUCCEEDED(hr)) {
        hr = E_UNEXPECTED;
    }
    vcam_log("GetStreamAttributes -> 0x%08lx", long(hr));
    LeaveCriticalSection(&_lock);
    return hr;
}

IFACEMETHODIMP SimpleMediaSource::SetD3DManager(IUnknown*) { return S_OK; }

// ---- IMFGetService ----

IFACEMETHODIMP SimpleMediaSource::GetService(REFGUID service, REFIID riid, LPVOID* ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    vcam_log("GetService svc=%s iid=%s", guid_str(service), guid_str(riid));
    return MF_E_UNSUPPORTED_SERVICE;
}

// ---- IKsControl (camera control passthrough — minimal) ----

IFACEMETHODIMP SimpleMediaSource::KsProperty(PKSPROPERTY prop, ULONG, LPVOID, ULONG, ULONG*) {
    vcam_log("KsProperty set=%s id=%lu", prop ? guid_str(prop->Set) : "null",
             prop ? (unsigned long)prop->Id : 0ul);
    return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
}
IFACEMETHODIMP SimpleMediaSource::KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG*) {
    return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
}
IFACEMETHODIMP SimpleMediaSource::KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG*) {
    return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
}

// ---- IMFSampleAllocatorControl ----
// The stream allocates its own memory buffers, so the Frame Server need not provide
// an allocator for it.

IFACEMETHODIMP SimpleMediaSource::SetDefaultAllocator(DWORD streamId, IUnknown* allocator) {
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    vcam_log("SetDefaultAllocator stream=%lu allocator=%p", (unsigned long)streamId, (void*)allocator);
    if (SUCCEEDED(hr) && _spStream) hr = _spStream->SetAllocator(allocator);
    LeaveCriticalSection(&_lock);
    return hr;
}

IFACEMETHODIMP SimpleMediaSource::GetAllocatorUsage(DWORD, DWORD* inputStreamId,
                                                    MFSampleAllocatorUsage* usage) {
    if (!inputStreamId || !usage) return E_POINTER;
    // The stream DOES produce samples; it allocates them from the Frame Server's
    // provided allocator. (DoesNotAllocate told the server we emit nothing, so it
    // forwarded stream-ticks instead of our frames — apps saw a black/loading camera.)
    *inputStreamId = 0;
    *usage = MFSampleAllocatorUsage_UsesProvidedAllocator;
    return S_OK;
}

} // namespace cumalica::vcam
