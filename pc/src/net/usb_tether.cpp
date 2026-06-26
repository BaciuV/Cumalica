#include "usb_tether.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <algorithm>
#include <cctype>
#include "../common/log.h"

#pragma comment(lib, "Iphlpapi.lib")
#pragma comment(lib, "Ws2_32.lib")

namespace cumalica {

namespace {

std::string to_lower(const std::wstring& w) {
    std::string s;
    s.reserve(w.size());
    for (wchar_t c : w) s.push_back(char(std::tolower(c < 128 ? char(c) : '?')));
    return s;
}

std::string ip_to_string(const sockaddr* sa) {
    char buf[INET_ADDRSTRLEN] = {0};
    if (sa && sa->sa_family == AF_INET) {
        auto* in = reinterpret_cast<const sockaddr_in*>(sa);
        inet_ntop(AF_INET, &in->sin_addr, buf, sizeof(buf));
    }
    return buf;
}

// Looks like a USB-tethering (RNDIS) interface by adapter name.
bool name_is_usb_tether(const std::string& desc) {
    static const char* hints[] = {"rndis", "remote ndis", "usb ethernet",
                                  "usb rndis", "android", "ncm", "gadget"};
    for (auto* h : hints)
        if (desc.find(h) != std::string::npos) return true;
    return false;
}

// Android USB tethering hands out 192.168.42.x with the phone at .129 (gateway).
bool ip_is_tether_subnet(const std::string& ip) {
    return ip.rfind("192.168.42.", 0) == 0;
}

} // namespace

std::vector<TetherCandidate> detect_usb_tether() {
    std::vector<TetherCandidate> out;

    ULONG flags = GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_DNS_SERVER |
                  GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_ANYCAST;
    ULONG size = 16 * 1024;
    std::vector<uint8_t> buffer(size);
    auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());

    ULONG rc = GetAdaptersAddresses(AF_INET, flags, nullptr, addrs, &size);
    if (rc == ERROR_BUFFER_OVERFLOW) {
        buffer.resize(size);
        addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
        rc = GetAdaptersAddresses(AF_INET, flags, nullptr, addrs, &size);
    }
    if (rc != NO_ERROR) {
        LOGW("usb", "GetAdaptersAddresses failed: %lu", rc);
        return out;
    }

    for (auto* a = addrs; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp) continue;

        std::string desc = to_lower(a->Description ? a->Description : L"");
        std::string gateway;
        if (a->FirstGatewayAddress)
            gateway = ip_to_string(a->FirstGatewayAddress->Address.lpSockaddr);

        std::string local;
        if (a->FirstUnicastAddress)
            local = ip_to_string(a->FirstUnicastAddress->Address.lpSockaddr);

        bool by_name = name_is_usb_tether(desc);
        bool by_subnet = ip_is_tether_subnet(local);
        if (!by_name && !by_subnet) continue;

        // The phone is the gateway; fall back to .129 on the tether subnet.
        std::string phone = gateway;
        if (phone.empty() && by_subnet) phone = "192.168.42.129";
        if (phone.empty()) continue;

        TetherCandidate c{phone, std::string(desc)};
        // Prefer name-matched adapters: put them first.
        if (by_name) out.insert(out.begin(), c);
        else out.push_back(c);
        LOGI("usb", "USB-tether candidate: phone=%s via '%s'", phone.c_str(), desc.c_str());
    }
    return out;
}

std::string detect_usb_tether_host() {
    auto c = detect_usb_tether();
    return c.empty() ? std::string() : c.front().host;
}

} // namespace cumalica
