#include "adb_transport.h"
#include <windows.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <string>
#include "../common/log.h"

namespace cumalica {

namespace {

bool file_exists(const std::string& p) {
    DWORD a = GetFileAttributesA(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// Locate adb.exe so USB mode works without the user setting up PATH — exactly how
// DroidCam bundles/auto-finds adb. Order: next to our exe (bundled), env SDK
// locations, then common install paths, finally bare "adb" (PATH).
const std::string& adb_path() {
    static const std::string path = [] () -> std::string {
        char exe[MAX_PATH] = {0};
        if (GetModuleFileNameA(nullptr, exe, MAX_PATH)) {
            std::string dir(exe);
            auto slash = dir.find_last_of("\\/");
            if (slash != std::string::npos) {
                std::string bundled = dir.substr(0, slash) + "\\adb.exe";
                if (file_exists(bundled)) return bundled;
            }
        }
        auto from_env = [](const char* var, const char* suffix) -> std::string {
            const char* v = std::getenv(var);
            if (!v) return {};
            std::string c = std::string(v) + suffix;
            return file_exists(c) ? c : std::string{};
        };
        for (auto& c : {
                 from_env("ANDROID_HOME", "\\platform-tools\\adb.exe"),
                 from_env("ANDROID_SDK_ROOT", "\\platform-tools\\adb.exe"),
                 from_env("LOCALAPPDATA", "\\Android\\Sdk\\platform-tools\\adb.exe") })
            if (!c.empty()) return c;
        for (const char* c : {"C:\\Android\\platform-tools\\adb.exe",
                              "D:\\Android\\platform-tools\\adb.exe",
                              "C:\\Program Files\\platform-tools\\adb.exe"})
            if (file_exists(c)) return c;
        return "adb";   // fall back to PATH
    }();
    return path;
}

// Runs a command, capturing stdout+stderr. Returns exit code, or -1 if not started.
// Uses CreateProcess with CREATE_NO_WINDOW (not _popen/system, which flash a cmd.exe
// console window every time — visible because we poll adb frequently).
int run_capture(const std::string& cmd, std::string& out) {
    out.clear();
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);   // parent's read end stays private

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;

    PROCESS_INFORMATION pi{};
    std::string buf = cmd;   // CreateProcessA needs a writable command-line buffer
    BOOL ok = CreateProcessA(nullptr, buf.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(wr);         // parent never writes; lets ReadFile hit EOF on child exit
    if (!ok) { CloseHandle(rd); return -1; }

    char rbuf[256];
    DWORD n = 0;
    while (ReadFile(rd, rbuf, sizeof(rbuf), &n, nullptr) && n > 0) out.append(rbuf, n);
    CloseHandle(rd);

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return int(code);
}

std::string adb(const std::string& args) {
    return "\"" + adb_path() + "\" " + args;
}

} // namespace

const std::string& adb_exe_path() { return adb_path(); }

bool adb_device_present() {
    // Tracks consecutive failures so we can escalate recovery for flaky links
    // (USB hubs especially): nudge offline devices, then bounce the whole adb server
    // if it stays stuck/wedged.
    static int fails = 0;
    std::string out;
    int rc = run_capture(adb("devices"), out);
    if (rc == 0) {
        // Lines look like "<serial>\tdevice" when ready (vs "\toffline"/"\tunauthorized").
        size_t pos = out.find('\n');
        while (pos != std::string::npos && pos + 1 < out.size()) {
            size_t next = out.find('\n', pos + 1);
            std::string line = out.substr(pos + 1, next == std::string::npos ? std::string::npos : next - pos - 1);
            if (line.find("\tdevice") != std::string::npos) { fails = 0; return true; }
            pos = next;
        }
        // Device merely "offline" (common right after a hub power dip) — nudge it.
        if (out.find("\toffline") != std::string::npos) {
            std::string r; run_capture(adb("reconnect offline"), r);
        }
    } else {
        LOGW("adb", "adb devices failed (looked for: %s)", adb_path().c_str());
    }
    // Escalate: every few failures, restart the adb server to recover a wedged daemon
    // (hubs frequently leave adb in a bad state until the server is bounced).
    if (++fails % 5 == 0) {
        LOGW("adb", "device not ready x%d — bouncing adb server", fails);
        std::string r;
        run_capture(adb("kill-server"), r);
        run_capture(adb("start-server"), r);
        run_capture(adb("reconnect"), r);
    }
    return false;
}

bool adb_forward(uint16_t local_port, uint16_t remote_port) {
    char args[48];
    std::snprintf(args, sizeof(args), "forward tcp:%u tcp:%u", local_port, remote_port);
    std::string out;
    int rc = run_capture(adb(args), out);
    if (rc != 0) {
        LOGE("adb", "forward failed: %s", out.c_str());
        return false;
    }
    LOGI("adb", "forwarding localhost:%u -> device:%u", local_port, remote_port);
    return true;
}

void adb_remove_forward(uint16_t local_port) {
    char args[48];
    std::snprintf(args, sizeof(args), "forward --remove tcp:%u", local_port);
    std::string out;
    run_capture(adb(args), out);
}

std::vector<std::string> adb_list_serials() {
    std::vector<std::string> serials;
    std::string out;
    if (run_capture(adb("devices"), out) != 0) return serials;
    size_t pos = out.find('\n');           // skip the "List of devices attached" header
    while (pos != std::string::npos && pos + 1 < out.size()) {
        size_t next = out.find('\n', pos + 1);
        std::string line = out.substr(pos + 1, next == std::string::npos ? std::string::npos : next - pos - 1);
        size_t tab = line.find('\t');
        if (tab != std::string::npos && line.find("\tdevice") != std::string::npos)
            serials.push_back(line.substr(0, tab));
        pos = next;
    }
    return serials;
}

bool adb_connect(const std::string& host, uint16_t port) {
    std::string out;
    std::string args = "connect " + host + ":" + std::to_string(port);
    run_capture(adb(args), out);
    // "connected to .." / "already connected" = success; "failed"/"cannot" = not reachable.
    bool ok = out.find("connected to") != std::string::npos ||
              out.find("already connected") != std::string::npos;
    if (!ok) LOGW("adb", "adb connect %s:%u -> %s", host.c_str(), port, out.c_str());
    return ok;
}

bool adb_connect_mdns(const std::string& host) {
    std::string out;
    run_capture(adb("mdns services"), out);
    // Lines look like: "<name>._adb-tls-connect._tcp.\t<ip>\t<port>". Find the one whose IP
    // matches our phone and connect to its (possibly random) wireless-debug port.
    size_t pos = 0;
    while (pos < out.size()) {
        size_t eol = out.find('\n', pos);
        std::string line = out.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        pos = (eol == std::string::npos) ? out.size() : eol + 1;
        if (line.find("_adb-tls-connect") == std::string::npos) continue;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        size_t p2 = line.find_last_of(" \t");           // last token = port
        if (p2 == std::string::npos) continue;
        std::string port = line.substr(p2 + 1);
        std::string rest = line.substr(0, p2);
        while (!rest.empty() && (rest.back() == ' ' || rest.back() == '\t')) rest.pop_back();
        size_t p1 = rest.find_last_of(" \t");            // previous token = ip
        std::string ip = (p1 == std::string::npos) ? rest : rest.substr(p1 + 1);
        int pn = std::atoi(port.c_str());
        if (ip == host && pn > 0 && adb_connect(host, (uint16_t)pn)) return true;
    }
    return false;
}

bool adb_forward_serial(const std::string& serial, uint16_t local_port, uint16_t remote_port) {
    char args[96];
    std::snprintf(args, sizeof(args), "-s %s forward tcp:%u tcp:%u",
                  serial.c_str(), local_port, remote_port);
    std::string out;
    if (run_capture(adb(args), out) != 0) {
        LOGE("adb", "forward (%s) failed: %s", serial.c_str(), out.c_str());
        return false;
    }
    return true;
}

} // namespace cumalica
