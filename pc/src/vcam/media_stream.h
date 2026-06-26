// SimpleMediaStream — the single video stream of the Cumalica virtual camera.
// Implements IMFMediaStream2; delivers NV12 samples pulled from shared memory.
#pragma once
#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mferror.h>
#include <vector>
#include <wrl/implements.h>
#include "frame_reader.h"

namespace cumalica::vcam {

using Microsoft::WRL::ChainInterfaces;
using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;

class SimpleMediaStream
    : public RuntimeClass<RuntimeClassFlags<ClassicCom>,
                          ChainInterfaces<IMFMediaStream2, IMFMediaStream, IMFMediaEventGenerator>> {
public:
    SimpleMediaStream() { InitializeCriticalSection(&_lock); }
    ~SimpleMediaStream() { DeleteCriticalSection(&_lock); }

    HRESULT RuntimeClassInitialize(IMFMediaSource* source);

    // IMFMediaEventGenerator
    IFACEMETHODIMP BeginGetEvent(IMFAsyncCallback* cb, IUnknown* state) override;
    IFACEMETHODIMP EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** ev) override;
    IFACEMETHODIMP GetEvent(DWORD flags, IMFMediaEvent** ev) override;
    IFACEMETHODIMP QueueEvent(MediaEventType met, REFGUID ext, HRESULT status,
                              const PROPVARIANT* value) override;
    // IMFMediaStream
    IFACEMETHODIMP GetMediaSource(IMFMediaSource** source) override;
    IFACEMETHODIMP GetStreamDescriptor(IMFStreamDescriptor** sd) override;
    IFACEMETHODIMP RequestSample(IUnknown* token) override;
    // IMFMediaStream2
    IFACEMETHODIMP SetStreamState(MF_STREAM_STATE state) override;
    IFACEMETHODIMP GetStreamState(MF_STREAM_STATE* state) override;

    HRESULT Start();
    HRESULT Stop();
    HRESULT Shutdown();
    // Adopt the Frame Server's sample allocator (samples are allocated from it).
    HRESULT SetAllocator(IUnknown* allocator);
    IMFStreamDescriptor* StreamDescriptor() const { return _spStreamDesc.Get(); }

private:
    HRESULT CheckShutdown() const { return _shutdown ? MF_E_SHUTDOWN : S_OK; }
    HRESULT CreateSample(IMFSample** out, IUnknown* token);

    CRITICAL_SECTION _lock{};
    IMFMediaSource* _source = nullptr;          // weak back-ref (source owns this stream)
    ComPtr<IMFMediaEventQueue> _spEventQueue;
    ComPtr<IMFStreamDescriptor> _spStreamDesc;
    ComPtr<IMFMediaType> _spMediaType;
    ComPtr<IMFVideoSampleAllocator> _spAllocator;   // provided by the Frame Server
    FrameReader _reader;
    std::vector<uint8_t> _nv12;     // scratch contiguous NV12 from the reader
    bool _readerOpen = false;
    LONGLONG _pts = 0;
    LONGLONG _startQpc = 0;         // real-time pacing reference
    LONGLONG _nextDeliverUs = 0;    // next scheduled sample delivery (output pacing)
    int _sampleCount = 0;          // diagnostic: RequestSample call counter
    MF_STREAM_STATE _state = MF_STREAM_STATE_STOPPED;
    bool _shutdown = false;
};

} // namespace cumalica::vcam
