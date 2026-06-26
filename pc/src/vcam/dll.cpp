// DLL entry points for the Cumalica virtual-camera media source:
// class factory, COM server plumbing, and self-registration.
#include <windows.h>
#include <olectl.h>      // SELFREG_E_CLASS
#include <new>
#include <string>
#include <wrl/client.h>
#include "activator.h"
#include "vcam_contract.h"

using namespace cumalica::vcam;
using Microsoft::WRL::ComPtr;

static long g_lockCount = 0;
static HMODULE g_module = nullptr;

// ----------------------------- class factory ------------------------------

class ClassFactory : public IClassFactory {
public:
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&_ref); }
    IFACEMETHODIMP_(ULONG) Release() override {
        long r = InterlockedDecrement(&_ref);
        if (r == 0) delete this;
        return r;
    }
    IFACEMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        if (ppv) *ppv = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        ComPtr<SourceActivate> activator;
        HRESULT hr = Microsoft::WRL::MakeAndInitialize<SourceActivate>(&activator);
        if (FAILED(hr)) return hr;
        return activator.CopyTo(riid, ppv);
    }
    IFACEMETHODIMP LockServer(BOOL lock) override {
        if (lock) InterlockedIncrement(&g_lockCount);
        else InterlockedDecrement(&g_lockCount);
        return S_OK;
    }
private:
    long _ref = 1;
};

// ----------------------------- COM exports --------------------------------

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, void** ppv) {
    if (rclsid != kCumalicaVCamCLSID) return CLASS_E_CLASSNOTAVAILABLE;
    auto* factory = new (std::nothrow) ClassFactory();
    if (!factory) return E_OUTOFMEMORY;
    HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}

STDAPI DllCanUnloadNow() { return g_lockCount == 0 ? S_OK : S_FALSE; }

// ----------------------------- registration -------------------------------

static LSTATUS set_value(HKEY root, const std::wstring& sub, const wchar_t* name,
                         const std::wstring& data) {
    HKEY key;
    LSTATUS s = RegCreateKeyExW(root, sub.c_str(), 0, nullptr, 0, KEY_WRITE,
                                nullptr, &key, nullptr);
    if (s != ERROR_SUCCESS) return s;
    s = RegSetValueExW(key, name, 0, REG_SZ,
                       reinterpret_cast<const BYTE*>(data.c_str()),
                       DWORD((data.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return s;
}

STDAPI DllRegisterServer() {
    wchar_t path[MAX_PATH];
    if (!GetModuleFileNameW(g_module, path, MAX_PATH)) return HRESULT_FROM_WIN32(GetLastError());

    wchar_t clsid[64];
    StringFromGUID2(kCumalicaVCamCLSID, clsid, 64);

    std::wstring base = std::wstring(L"Software\\Classes\\CLSID\\") + clsid;
    if (set_value(HKEY_LOCAL_MACHINE, base, nullptr, kVCamFriendlyName) != ERROR_SUCCESS)
        return SELFREG_E_CLASS;
    if (set_value(HKEY_LOCAL_MACHINE, base + L"\\InprocServer32", nullptr, path) != ERROR_SUCCESS)
        return SELFREG_E_CLASS;
    if (set_value(HKEY_LOCAL_MACHINE, base + L"\\InprocServer32", L"ThreadingModel",
                  L"Both") != ERROR_SUCCESS)
        return SELFREG_E_CLASS;
    return S_OK;
}

STDAPI DllUnregisterServer() {
    wchar_t clsid[64];
    StringFromGUID2(kCumalicaVCamCLSID, clsid, 64);
    std::wstring base = std::wstring(L"Software\\Classes\\CLSID\\") + clsid;
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, base.c_str());
    return S_OK;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;
        DisableThreadLibraryCalls(module);
    }
    return TRUE;
}
