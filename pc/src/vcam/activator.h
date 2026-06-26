// The registered COM class the Frame Server instantiates. It is an IMFActivate:
// the Frame Server calls ActivateObject() to obtain the real media source.
// IMFAttributes is backed by an MF attribute store (all methods forward to it).
#pragma once
#include <mfidl.h>
#include <mfobjects.h>
#include <mfapi.h>
#include <wrl/implements.h>
#include "media_source.h"
#include "vcam_log.h"

namespace cumalica::vcam {

class SourceActivate
    : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IMFActivate, IMFAttributes> {
public:
    HRESULT RuntimeClassInitialize() { return MFCreateAttributes(&_attrs, 1); }

    // IMFActivate
    IFACEMETHODIMP ActivateObject(REFIID riid, void** ppv) override {
        if (!_source) {
            HRESULT hr = Microsoft::WRL::MakeAndInitialize<SimpleMediaSource>(&_source);
            if (FAILED(hr)) { vcam_log("ActivateObject create -> 0x%08lx", long(hr)); return hr; }
        }
        HRESULT hr = _source.CopyTo(riid, ppv);
        vcam_log("ActivateObject -> 0x%08lx", long(hr));
        return hr;
    }
    IFACEMETHODIMP ShutdownObject() override {
        if (_source) { _source->Shutdown(); _source.Reset(); }
        return S_OK;
    }
    IFACEMETHODIMP DetachObject() override { _source.Reset(); return S_OK; }

    // IMFAttributes — forward everything to the backing store.
    IFACEMETHODIMP GetItem(REFGUID k, PROPVARIANT* v) override { return _attrs->GetItem(k, v); }
    IFACEMETHODIMP GetItemType(REFGUID k, MF_ATTRIBUTE_TYPE* t) override { return _attrs->GetItemType(k, t); }
    IFACEMETHODIMP CompareItem(REFGUID k, REFPROPVARIANT v, BOOL* r) override { return _attrs->CompareItem(k, v, r); }
    IFACEMETHODIMP Compare(IMFAttributes* a, MF_ATTRIBUTES_MATCH_TYPE m, BOOL* r) override { return _attrs->Compare(a, m, r); }
    IFACEMETHODIMP GetUINT32(REFGUID k, UINT32* v) override { return _attrs->GetUINT32(k, v); }
    IFACEMETHODIMP GetUINT64(REFGUID k, UINT64* v) override { return _attrs->GetUINT64(k, v); }
    IFACEMETHODIMP GetDouble(REFGUID k, double* v) override { return _attrs->GetDouble(k, v); }
    IFACEMETHODIMP GetGUID(REFGUID k, GUID* v) override { return _attrs->GetGUID(k, v); }
    IFACEMETHODIMP GetStringLength(REFGUID k, UINT32* n) override { return _attrs->GetStringLength(k, n); }
    IFACEMETHODIMP GetString(REFGUID k, LPWSTR v, UINT32 sz, UINT32* n) override { return _attrs->GetString(k, v, sz, n); }
    IFACEMETHODIMP GetAllocatedString(REFGUID k, LPWSTR* v, UINT32* n) override { return _attrs->GetAllocatedString(k, v, n); }
    IFACEMETHODIMP GetBlobSize(REFGUID k, UINT32* n) override { return _attrs->GetBlobSize(k, n); }
    IFACEMETHODIMP GetBlob(REFGUID k, UINT8* b, UINT32 sz, UINT32* n) override { return _attrs->GetBlob(k, b, sz, n); }
    IFACEMETHODIMP GetAllocatedBlob(REFGUID k, UINT8** b, UINT32* n) override { return _attrs->GetAllocatedBlob(k, b, n); }
    IFACEMETHODIMP GetUnknown(REFGUID k, REFIID iid, LPVOID* v) override { return _attrs->GetUnknown(k, iid, v); }
    IFACEMETHODIMP SetItem(REFGUID k, REFPROPVARIANT v) override { return _attrs->SetItem(k, v); }
    IFACEMETHODIMP DeleteItem(REFGUID k) override { return _attrs->DeleteItem(k); }
    IFACEMETHODIMP DeleteAllItems() override { return _attrs->DeleteAllItems(); }
    IFACEMETHODIMP SetUINT32(REFGUID k, UINT32 v) override { return _attrs->SetUINT32(k, v); }
    IFACEMETHODIMP SetUINT64(REFGUID k, UINT64 v) override { return _attrs->SetUINT64(k, v); }
    IFACEMETHODIMP SetDouble(REFGUID k, double v) override { return _attrs->SetDouble(k, v); }
    IFACEMETHODIMP SetGUID(REFGUID k, REFGUID v) override { return _attrs->SetGUID(k, v); }
    IFACEMETHODIMP SetString(REFGUID k, LPCWSTR v) override { return _attrs->SetString(k, v); }
    IFACEMETHODIMP SetBlob(REFGUID k, const UINT8* b, UINT32 sz) override { return _attrs->SetBlob(k, b, sz); }
    IFACEMETHODIMP SetUnknown(REFGUID k, IUnknown* u) override { return _attrs->SetUnknown(k, u); }
    IFACEMETHODIMP LockStore() override { return _attrs->LockStore(); }
    IFACEMETHODIMP UnlockStore() override { return _attrs->UnlockStore(); }
    IFACEMETHODIMP GetCount(UINT32* n) override { return _attrs->GetCount(n); }
    IFACEMETHODIMP GetItemByIndex(UINT32 i, GUID* k, PROPVARIANT* v) override { return _attrs->GetItemByIndex(i, k, v); }
    IFACEMETHODIMP CopyAllItems(IMFAttributes* d) override { return _attrs->CopyAllItems(d); }

private:
    ComPtr<IMFAttributes> _attrs;
    ComPtr<SimpleMediaSource> _source;
};

} // namespace cumalica::vcam
