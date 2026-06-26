// SimpleMediaSource — the Cumalica virtual-camera media source. One NV12 video
// stream. Implements the interfaces the Frame Server requires of a software camera.
#pragma once
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <ks.h>
#include <ksproxy.h>
#include <wrl/implements.h>
#include "media_stream.h"

namespace cumalica::vcam {

class SimpleMediaSource
    : public RuntimeClass<RuntimeClassFlags<ClassicCom>,
                          ChainInterfaces<IMFMediaSourceEx, IMFMediaSource, IMFMediaEventGenerator>,
                          IMFGetService, IKsControl, IMFSampleAllocatorControl> {
public:
    SimpleMediaSource() { InitializeCriticalSection(&_lock); }
    ~SimpleMediaSource() { DeleteCriticalSection(&_lock); }

    using Base = RuntimeClass<RuntimeClassFlags<ClassicCom>,
                              ChainInterfaces<IMFMediaSourceEx, IMFMediaSource, IMFMediaEventGenerator>,
                              IMFGetService, IKsControl, IMFSampleAllocatorControl>;

    HRESULT RuntimeClassInitialize();

    // Logging QI: records every interface the Frame Server asks us for, so we can
    // see which unimplemented one it requires. (Diagnostic.)
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override;

    // IMFMediaEventGenerator
    IFACEMETHODIMP BeginGetEvent(IMFAsyncCallback*, IUnknown*) override;
    IFACEMETHODIMP EndGetEvent(IMFAsyncResult*, IMFMediaEvent**) override;
    IFACEMETHODIMP GetEvent(DWORD, IMFMediaEvent**) override;
    IFACEMETHODIMP QueueEvent(MediaEventType, REFGUID, HRESULT, const PROPVARIANT*) override;
    // IMFMediaSource
    IFACEMETHODIMP GetCharacteristics(DWORD*) override;
    IFACEMETHODIMP CreatePresentationDescriptor(IMFPresentationDescriptor**) override;
    IFACEMETHODIMP Start(IMFPresentationDescriptor*, const GUID*, const PROPVARIANT*) override;
    IFACEMETHODIMP Stop() override;
    IFACEMETHODIMP Pause() override;
    IFACEMETHODIMP Shutdown() override;
    // IMFMediaSourceEx
    IFACEMETHODIMP GetSourceAttributes(IMFAttributes**) override;
    IFACEMETHODIMP GetStreamAttributes(DWORD, IMFAttributes**) override;
    IFACEMETHODIMP SetD3DManager(IUnknown*) override;
    // IMFGetService
    IFACEMETHODIMP GetService(REFGUID, REFIID, LPVOID*) override;
    // IKsControl
    IFACEMETHODIMP KsProperty(PKSPROPERTY, ULONG, LPVOID, ULONG, ULONG*) override;
    IFACEMETHODIMP KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG*) override;
    IFACEMETHODIMP KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG*) override;
    // IMFSampleAllocatorControl
    IFACEMETHODIMP SetDefaultAllocator(DWORD streamId, IUnknown* allocator) override;
    IFACEMETHODIMP GetAllocatorUsage(DWORD streamId, DWORD* inputStreamId,
                                     MFSampleAllocatorUsage* usage) override;

private:
    HRESULT CheckShutdown() const { return _shutdown ? MF_E_SHUTDOWN : S_OK; }

    CRITICAL_SECTION _lock{};
    ComPtr<IMFMediaEventQueue> _spEventQueue;
    ComPtr<IMFPresentationDescriptor> _spPresentationDescriptor;
    ComPtr<IMFAttributes> _spAttributes;
    ComPtr<SimpleMediaStream> _spStream;
    bool _shutdown = false;
};

} // namespace cumalica::vcam
