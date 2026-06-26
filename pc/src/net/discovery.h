// Wi-Fi auto-discovery (PROTOCOL.md §7): the PC broadcasts a UDP probe and phones
// running the Cumalica server reply with their address. No adb, no typing an IP.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace cumalica {

struct DiscoveredPhone {
    std::string ip;
    std::string name;
    uint16_t port = 4747;
};

// Broadcast the discovery probe on all interfaces and collect replies for up to
// timeout_ms. Returns the phones that answered (deduplicated by IP). Requires
// Winsock to be initialized (the GUI/console already do this).
std::vector<DiscoveredPhone> discover_phones(int timeout_ms = 1500);

} // namespace cumalica
