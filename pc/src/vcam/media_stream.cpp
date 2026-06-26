#include "media_stream.h"
#include "vcam_log.h"
#include <ks.h>
#include <ksmedia.h>
#include <mfapi.h>
#include <chrono>
#include <thread>

namespace cumalica::vcam {

// Microseconds on a steady clock, for output pacing.
static LONGLONG steady_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

#define dbg vcam_log

HRESULT SimpleMediaStream::RuntimeClassInitialize(IMFMediaSource* source) {
    _source = source;     // weak: the source owns us, no AddRef to avoid a cycle

    HRESULT hr = MFCreateEventQueue(&_spEventQueue);
    if (FAILED(hr)) return hr;

    // Fixed NV12 media type.
    hr = MFCreateMediaType(&_spMediaType);
    if (FAILED(hr)) return hr;
    _spMediaType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    _spMediaType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    _spMediaType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    _spMediaType->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
    _spMediaType->SetUINT32(MF_MT_DEFAULT_STRIDE, kVCamWidth);
    MFSetAttributeSize(_spMediaType.Get(), MF_MT_FRAME_SIZE, kVCamWidth, kVCamHeight);
    MFSetAttributeRatio(_spMediaType.Get(), MF_MT_FRAME_RATE, kVCamFps, 1);
    MFSetAttributeRatio(_spMediaType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

    IMFMediaType* types[] = {_spMediaType.Get()};
    hr = MFCreateStreamDescriptor(0, 1, types, &_spStreamDesc);
    if (FAILED(hr)) return hr;

    // Required device-stream attributes so the Frame Server recognizes this as a
    // video-capture stream.
    _spStreamDesc->SetGUID(MF_DEVICESTREAM_STREAM_CATEGORY, PINNAME_VIDEO_CAPTURE);
    _spStreamDesc->SetUINT32(MF_DEVICESTREAM_STREAM_ID, 0);
    _spStreamDesc->SetUINT32(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES,
                             MFFrameSourceTypes_Color);

    ComPtr<IMFMediaTypeHandler> handler;
    hr = _spStreamDesc->GetMediaTypeHandler(&handler);
    if (FAILED(hr)) return hr;
    return handler->SetCurrentMediaType(_spMediaType.Get());
}

// ---- IMFMediaEventGenerator (delegate to the queue) ----

IFACEMETHODIMP SimpleMediaStream::BeginGetEvent(IMFAsyncCallback* cb, IUnknown* state) {
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    if (SUCCEEDED(hr)) hr = _spEventQueue->BeginGetEvent(cb, state);
    LeaveCriticalSection(&_lock);
    return hr;
}

IFACEMETHODIMP SimpleMediaStream::EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** ev) {
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    if (SUCCEEDED(hr)) hr = _spEventQueue->EndGetEvent(result, ev);
    LeaveCriticalSection(&_lock);
    return hr;
}

IFACEMETHODIMP SimpleMediaStream::GetEvent(DWORD flags, IMFMediaEvent** ev) {
    ComPtr<IMFMediaEventQueue> q;
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    if (SUCCEEDED(hr)) q = _spEventQueue;
    LeaveCriticalSection(&_lock);
    if (SUCCEEDED(hr)) hr = q->GetEvent(flags, ev);
    return hr;
}

IFACEMETHODIMP SimpleMediaStream::QueueEvent(MediaEventType met, REFGUID ext, HRESULT status,
                                             const PROPVARIANT* value) {
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    if (SUCCEEDED(hr)) hr = _spEventQueue->QueueEventParamVar(met, ext, status, value);
    LeaveCriticalSection(&_lock);
    return hr;
}

// ---- IMFMediaStream ----

IFACEMETHODIMP SimpleMediaStream::GetMediaSource(IMFMediaSource** source) {
    if (!source) return E_POINTER;
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    if (SUCCEEDED(hr) && _source) {
        *source = _source;
        (*source)->AddRef();
    } else if (SUCCEEDED(hr)) {
        hr = E_UNEXPECTED;
    }
    LeaveCriticalSection(&_lock);
    return hr;
}

IFACEMETHODIMP SimpleMediaStream::GetStreamDescriptor(IMFStreamDescriptor** sd) {
    if (!sd) return E_POINTER;
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    if (SUCCEEDED(hr)) hr = _spStreamDesc.CopyTo(sd);
    LeaveCriticalSection(&_lock);
    return hr;
}

HRESULT SimpleMediaStream::SetAllocator(IUnknown* allocator) {
    _spAllocator.Reset();
    if (!allocator) return S_OK;
    ComPtr<IMFVideoSampleAllocator> alloc;
    HRESULT hr = allocator->QueryInterface(IID_PPV_ARGS(&alloc));
    if (FAILED(hr)) { dbg("SetAllocator QI failed 0x%08lx", long(hr)); return S_OK; }
    // The allocator must know the media type before it can hand out buffers.
    hr = alloc->InitializeSampleAllocator(8, _spMediaType.Get());
    dbg("InitializeSampleAllocator -> 0x%08lx", long(hr));
    if (SUCCEEDED(hr)) _spAllocator = alloc;
    return S_OK;
}

HRESULT SimpleMediaStream::CreateSample(IMFSample** out, IUnknown* token) {
    if (_nv12.size() != kNV12Size) _nv12.resize(kNV12Size);
    if (!_readerOpen) _readerOpen = _reader.open();
    _reader.read(_nv12.data());

    ComPtr<IMFSample> sample;
    HRESULT hr;
    if (_spAllocator) {
        // Allocate from the Frame Server's allocator (may be D3D-backed / 2D).
        hr = _spAllocator->AllocateSample(&sample);
        if (FAILED(hr)) return hr;
        ComPtr<IMFMediaBuffer> buffer;
        hr = sample->GetBufferByIndex(0, &buffer);
        if (FAILED(hr)) return hr;
        ComPtr<IMF2DBuffer2> buffer2d;
        if (SUCCEEDED(buffer.As(&buffer2d))) {
            // Upload packed NV12 honoring the buffer's own (possibly padded) stride.
            hr = buffer2d->ContiguousCopyFrom(_nv12.data(), kNV12Size);
            if (FAILED(hr)) return hr;
        } else {
            BYTE* data = nullptr; DWORD maxLen = 0;
            hr = buffer->Lock(&data, &maxLen, nullptr);
            if (FAILED(hr)) return hr;
            memcpy(data, _nv12.data(), kNV12Size);
            buffer->Unlock();
        }
        buffer->SetCurrentLength(kNV12Size);
    } else {
        // Fallback: self-allocated packed NV12 (stride == width, length == kNV12Size).
        hr = MFCreateSample(&sample);
        if (FAILED(hr)) return hr;
        ComPtr<IMFMediaBuffer> buffer;
        hr = MFCreateMemoryBuffer(kNV12Size, &buffer);
        if (FAILED(hr)) return hr;
        BYTE* data = nullptr; DWORD maxLen = 0;
        hr = buffer->Lock(&data, &maxLen, nullptr);
        if (FAILED(hr)) return hr;
        memcpy(data, _nv12.data(), kNV12Size);
        buffer->Unlock();
        buffer->SetCurrentLength(kNV12Size);
        sample->AddBuffer(buffer.Get());
    }

    // A live source must stamp samples with real (clock-relative) time. Counting
    // _pts up from 0 makes the renderer treat every frame as ancient, drop it, and
    // spin re-requesting (consumers then see only stream-ticks / a black camera).
    const LONGLONG dur = 10000000LL / kVCamFps;
    sample->SetSampleTime(MFGetSystemTime());
    sample->SetSampleDuration(dur);

    if (token) sample->SetUnknown(MFSampleExtension_Token, token);
    *out = sample.Detach();
    return S_OK;
}

IFACEMETHODIMP SimpleMediaStream::RequestSample(IUnknown* token) {
    // Output pacing: cap delivery at kVCamFps. Without this the Frame Server pulls as
    // fast as we answer (hundreds of fps). Sleep OUTSIDE the lock until the next frame
    // tick, then deliver. Keeps the virtual camera at a steady ~kVCamFps.
    const LONGLONG interval_us = 1000000LL / (kVCamFps ? kVCamFps : 60);
    {
        EnterCriticalSection(&_lock);
        LONGLONG now = steady_us();
        if (_nextDeliverUs == 0) _nextDeliverUs = now;
        LONGLONG target = _nextDeliverUs;
        LeaveCriticalSection(&_lock);
        LONGLONG wait = target - now;
        if (wait > 0 && wait < 1000000)   // cap the sleep at 1s for safety
            std::this_thread::sleep_for(std::chrono::microseconds(wait));
    }

    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    // Schedule the next delivery tick; resync if we've drifted far (e.g. after a stall).
    LONGLONG nowu = steady_us();
    if (_nextDeliverUs == 0 || nowu - _nextDeliverUs > interval_us * 4)
        _nextDeliverUs = nowu + interval_us;
    else
        _nextDeliverUs += interval_us;
    // Always satisfy a sample request while not shut down (don't gate on state, which
    // can race the consumer's first request and leave the app stuck "loading").
    ComPtr<IMFSample> sample;
    if (SUCCEEDED(hr)) hr = CreateSample(&sample, token);
    HRESULT qhr = S_OK;
    if (SUCCEEDED(hr))
        qhr = _spEventQueue->QueueEventParamUnk(MEMediaSample, GUID_NULL, S_OK, sample.Get());
    if (_sampleCount < 5 || (_sampleCount % 120) == 0)
        dbg("RequestSample #%d createHr=0x%08lx queueHr=0x%08lx alloc=%d",
            _sampleCount, long(hr), long(qhr), _spAllocator ? 1 : 0);
    ++_sampleCount;
    if (SUCCEEDED(hr)) hr = qhr;
    LeaveCriticalSection(&_lock);
    return hr;
}

// ---- IMFMediaStream2 ----

IFACEMETHODIMP SimpleMediaStream::SetStreamState(MF_STREAM_STATE state) {
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    if (SUCCEEDED(hr)) _state = state;
    LeaveCriticalSection(&_lock);
    return hr;
}

IFACEMETHODIMP SimpleMediaStream::GetStreamState(MF_STREAM_STATE* state) {
    if (!state) return E_POINTER;
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    if (SUCCEEDED(hr)) *state = _state;
    LeaveCriticalSection(&_lock);
    return hr;
}

HRESULT SimpleMediaStream::Start() {
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    dbg("stream Start");
    if (SUCCEEDED(hr)) {
        _state = MF_STREAM_STATE_RUNNING;
        _pts = 0;
        _nextDeliverUs = 0;   // re-anchor output pacing on (re)start
        PROPVARIANT v; PropVariantInit(&v); v.vt = VT_EMPTY;
        hr = _spEventQueue->QueueEventParamVar(MEStreamStarted, GUID_NULL, S_OK, &v);
    }
    LeaveCriticalSection(&_lock);
    return hr;
}

HRESULT SimpleMediaStream::Stop() {
    EnterCriticalSection(&_lock);
    HRESULT hr = CheckShutdown();
    if (SUCCEEDED(hr)) {
        _state = MF_STREAM_STATE_STOPPED;
        PROPVARIANT v; PropVariantInit(&v); v.vt = VT_EMPTY;
        hr = _spEventQueue->QueueEventParamVar(MEStreamStopped, GUID_NULL, S_OK, &v);
    }
    LeaveCriticalSection(&_lock);
    return hr;
}

HRESULT SimpleMediaStream::Shutdown() {
    EnterCriticalSection(&_lock);
    _shutdown = true;
    if (_spEventQueue) _spEventQueue->Shutdown();
    _spEventQueue.Reset();
    _spStreamDesc.Reset();
    _spMediaType.Reset();
    _spAllocator.Reset();
    _reader.close();
    _source = nullptr;
    LeaveCriticalSection(&_lock);
    return S_OK;
}

} // namespace cumalica::vcam
