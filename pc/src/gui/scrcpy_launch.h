// Launches scrcpy (https://github.com/Genymobile/scrcpy) to mirror + control a phone's
// screen over USB debugging. Works even when the Cumalica phone app isn't running yet —
// you can use scrcpy to open the app on the phone and Start the server. Finds scrcpy.exe
// next to our exe (bundled), in a Desktop scrcpy-* folder, or on PATH.
#pragma once
#include <windows.h>
#include <shlobj.h>
#include <string>
#include <vector>

namespace cumalica {

inline bool file_exists_w(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// Returns the full path to scrcpy.exe, or empty if not found.
inline std::wstring find_scrcpy() {
    // 1) Bundled next to cumalica_gui.exe (scrcpy.exe or scrcpy\scrcpy.exe).
    wchar_t exe[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir(exe);
    auto slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) dir.resize(slash);
    for (const std::wstring& c : {dir + L"\\scrcpy.exe", dir + L"\\scrcpy\\scrcpy.exe"})
        if (file_exists_w(c)) return c;

    // 2) Any Desktop\scrcpy*\scrcpy.exe (e.g. the unzipped scrcpy-win64-v2.4 folder).
    wchar_t* desktop = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop))) {
        std::wstring pattern = std::wstring(desktop) + L"\\scrcpy*";
        CoTaskMemFree(desktop);
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            std::wstring base = pattern.substr(0, pattern.find_last_of(L"\\/") + 1);
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    std::wstring cand = base + fd.cFileName + L"\\scrcpy.exe";
                    if (file_exists_w(cand)) { FindClose(h); return cand; }
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }

    // 3) Fall back to PATH.
    return L"scrcpy.exe";
}

// Launch scrcpy for the given adb serial (empty = default device). Returns false if
// scrcpy couldn't be found/started. Runs in scrcpy's own folder so it finds its
// scrcpy-server. `adb_path` points scrcpy at the SAME adb.exe the app uses (via the ADB
// env var) so they share one adb server — otherwise scrcpy's own adb restarts the server
// and drops wireless (`ip:port`) devices, so wireless mirroring fails.
inline bool launch_scrcpy(const std::string& serial, const std::string& adb_path = "") {
    std::wstring exe = find_scrcpy();
    std::wstring workdir = exe;
    auto slash = workdir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) workdir.resize(slash); else workdir.clear();

    if (!adb_path.empty()) {
        std::wstring wadb(adb_path.begin(), adb_path.end());
        SetEnvironmentVariableW(L"ADB", wadb.c_str());   // inherited by the scrcpy process
    }

    std::wstring cmd = L"\"" + exe + L"\"";
    if (!serial.empty()) {
        std::wstring ws(serial.begin(), serial.end());
        cmd += L" -s " + ws;
    }
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);

    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    // CREATE_NO_WINDOW hides scrcpy's console only. Do NOT set STARTF_USESHOWWINDOW /
    // SW_HIDE — that would also hide scrcpy's mirror (SDL) window, so nothing shows.
    BOOL ok = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE,
                             CREATE_NO_WINDOW, nullptr,
                             workdir.empty() ? nullptr : workdir.c_str(), &si, &pi);
    if (!ok) return false;
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return true;
}

} // namespace cumalica
