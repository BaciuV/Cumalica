// First-run setup for the virtual camera so end users (and friends you share the app
// with) don't have to run any script. On launch the app checks whether the "Cumalica"
// media source COM server is registered; if not, it asks for one elevation (UAC) and,
// in that single elevated step, installs the bundled DLL to Program Files, registers it
// with regsvr32, and grants the ACLs the cross-session shared frame buffer needs.
#pragma once
#include <windows.h>
#include <shellapi.h>
#include <objbase.h>
#include <string>
#include "../vcam/vcam_contract.h"

namespace cumalica {

// True if the Cumalica vcam COM source is registered (HKLM CLSID present).
inline bool vcam_is_registered() {
    wchar_t clsid[64];
    StringFromGUID2(vcam::kCumalicaVCamCLSID, clsid, 64);
    std::wstring sub = std::wstring(L"Software\\Classes\\CLSID\\") + clsid + L"\\InprocServer32";
    HKEY k;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, sub.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS)
        return false;
    RegCloseKey(k);
    return true;
}

// Path of the bundled cumalica_vcam.dll next to our exe.
inline std::wstring bundled_dll_path() {
    wchar_t exe[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring p(exe);
    auto slash = p.find_last_of(L"\\/");
    if (slash != std::wstring::npos) p.resize(slash);
    return p + L"\\cumalica_vcam.dll";
}

// Install + register the vcam with a single UAC elevation. Returns true if, after the
// elevated step, the source is registered. Safe to call when already registered (it
// just returns true without prompting).
inline bool vcam_ensure_registered() {
    if (vcam_is_registered()) return true;

    std::wstring dll = bundled_dll_path();
    if (GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES)
        return false;   // DLL not bundled next to the exe — can't self-install

    // One elevated command: create install dir, copy the DLL, register it, and grant
    // the shared-frame folder ACLs (user Modify so the app can write the frame file;
    // ALL APPLICATION PACKAGES read so the session-0 AppContainer source can read it).
    std::wstring args =
        L"/c mkdir \"%ProgramFiles%\\Cumalica\" 2>nul & "
        L"copy /Y \"" + dll + L"\" \"%ProgramFiles%\\Cumalica\\cumalica_vcam.dll\" & "
        L"regsvr32 /s \"%ProgramFiles%\\Cumalica\\cumalica_vcam.dll\" & "
        L"icacls \"%ProgramFiles%\\Cumalica\" "
        L"/grant \"*S-1-5-32-545:(OI)(CI)M\" /grant \"*S-1-15-2-1:(OI)(CI)(RX)\"";

    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";              // triggers the UAC prompt
    sei.lpFile = L"cmd.exe";
    sei.lpParameters = args.c_str();
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei) || !sei.hProcess) return false;   // user declined UAC
    WaitForSingleObject(sei.hProcess, 30000);
    CloseHandle(sei.hProcess);
    return vcam_is_registered();
}

} // namespace cumalica
