#include "discovery.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include <cstring>
#include <vector>

#include "../common/json.h"
#include "../common/log.h"

namespace cumalica {

static constexpr uint16_t kDiscoveryPort = 4748;
static const char* kProbe = "CUMALICA-DISCOVER-1";

std::vector<DiscoveredPhone> discover_phones(int timeout_ms) {
    std::vector<DiscoveredPhone> found;

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return found;

    BOOL yes = TRUE;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, (char*)&yes, sizeof(yes));

    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = INADDR_ANY;
    local.sin_port = 0;
    bind(s, (sockaddr*)&local, sizeof(local));

    auto send_probe = [&](uint32_t netorder_addr) {
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(kDiscoveryPort);
        dst.sin_addr.s_addr = netorder_addr;
        sendto(s, kProbe, (int)std::strlen(kProbe), 0, (sockaddr*)&dst, sizeof(dst));
    };

    // Global broadcast, plus each interface's directed subnet broadcast (some
    // networks/drivers don't deliver 255.255.255.255).
    send_probe(INADDR_BROADCAST);
    {
        ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
        ULONG size = 0;
        GetAdaptersAddresses(AF_INET, flags, nullptr, nullptr, &size);
        std::vector<uint8_t> buf(size);
        auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        if (size && GetAdaptersAddresses(AF_INET, flags, nullptr, addrs, &size) == NO_ERROR) {
            for (auto* a = addrs; a; a = a->Next) {
                if (a->OperStatus != IfOperStatusUp) continue;
                for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
                    if (u->Address.lpSockaddr->sa_family != AF_INET) continue;
                    auto* sin = reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr);
                    unsigned prefix = u->OnLinkPrefixLength;
                    if (prefix == 0 || prefix > 32) prefix = 24;
                    uint32_t ip = ntohl(sin->sin_addr.s_addr);
                    uint32_t mask = (prefix == 0) ? 0u : (0xFFFFFFFFu << (32 - prefix));
                    uint32_t bcast = (ip & mask) | (~mask);
                    send_probe(htonl(bcast));
                }
            }
        }
    }

    DWORD tv = (DWORD)timeout_ms;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char*)&tv, sizeof(tv));

    char rbuf[1024];
    for (;;) {
        sockaddr_in from{};
        int fromlen = sizeof(from);
        int n = recvfrom(s, rbuf, sizeof(rbuf) - 1, 0, (sockaddr*)&from, &fromlen);
        if (n <= 0) break;   // timeout or error
        rbuf[n] = 0;
        if (std::strcmp(rbuf, kProbe) == 0) continue;   // our own broadcast echo

        char ipstr[INET_ADDRSTRLEN] = {0};
        inet_ntop(AF_INET, &from.sin_addr, ipstr, sizeof(ipstr));

        DiscoveredPhone p;
        p.ip = ipstr;
        try {
            auto v = json::Value::parse(rbuf);
            p.name = v["name"].as_string(ipstr);
            p.port = (uint16_t)v["port"].as_int(4747);
        } catch (...) {
            p.name = ipstr;
        }

        bool dup = false;
        for (auto& f : found) if (f.ip == p.ip) { dup = true; break; }
        if (!dup) {
            LOGI("discovery", "found %s at %s:%u", p.name.c_str(), p.ip.c_str(), p.port);
            found.push_back(p);
        }
    }

    closesocket(s);
    return found;
}

} // namespace cumalica
