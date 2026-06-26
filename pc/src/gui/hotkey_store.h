// Remembers each phone's assigned switch-hotkey (and last address), keyed by the
// phone's stable device_id, in %APPDATA%\Cumalica\config.ini. Restored on restart so a
// known phone keeps its hotkey. Tiny INI-ish format, one line per phone:
//   <device_id>=<mods> <vk> <last_host> <name>
#pragma once
#include <windows.h>
#include <shlobj.h>
#include <cstdio>
#include <map>
#include <string>

namespace cumalica {

struct HotkeyEntry {
    UINT mods = 0;
    UINT vk = 0;
    std::string host;
    std::string name;
};

class HotkeyStore {
public:
    HotkeyStore() { load(); }

    bool get(const std::string& device_id, HotkeyEntry& out) const {
        auto it = map_.find(device_id);
        if (it == map_.end()) return false;
        out = it->second;
        return true;
    }

    void set(const std::string& device_id, const HotkeyEntry& e) {
        if (device_id.empty()) return;
        map_[device_id] = e;
        save();
    }

    const std::map<std::string, HotkeyEntry>& all() const { return map_; }

private:
    static std::string config_path() {
        wchar_t* base = nullptr;
        std::string dir;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &base))) {
            char buf[MAX_PATH];
            wcstombs(buf, base, MAX_PATH);
            dir = std::string(buf) + "\\Cumalica";
            CoTaskMemFree(base);
        } else {
            dir = ".";
        }
        CreateDirectoryA(dir.c_str(), nullptr);
        return dir + "\\config.ini";
    }

    void load() {
        FILE* f = std::fopen(config_path().c_str(), "r");
        if (!f) return;
        char line[1024];
        while (std::fgets(line, sizeof(line), f)) {
            std::string s(line);
            auto eq = s.find('=');
            if (eq == std::string::npos) continue;
            std::string id = s.substr(0, eq);
            HotkeyEntry e;
            // mods vk host name(rest)
            char host[512] = {0}, name[512] = {0};
            unsigned mods = 0, vk = 0;
            if (std::sscanf(s.c_str() + eq + 1, "%u %u %511s %511[^\r\n]", &mods, &vk, host, name) >= 2) {
                e.mods = mods; e.vk = vk; e.host = host; e.name = name;
                map_[id] = e;
            }
        }
        std::fclose(f);
    }

    void save() {
        FILE* f = std::fopen(config_path().c_str(), "w");
        if (!f) return;
        for (const auto& [id, e] : map_)
            std::fprintf(f, "%s=%u %u %s %s\n", id.c_str(), e.mods, e.vk,
                         e.host.empty() ? "-" : e.host.c_str(), e.name.c_str());
        std::fclose(f);
    }

    std::map<std::string, HotkeyEntry> map_;
};

} // namespace cumalica
