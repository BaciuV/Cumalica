// Wired USB connectivity WITHOUT USB debugging / adb.
//
// When the user enables "USB tethering" in normal Android settings, the cable
// becomes a network link (RNDIS): the PC gets an IP from the phone and the phone
// is the default gateway. We detect that interface and return the phone's IP, so
// the app can connect over TCP exactly like Wi-Fi — no developer options needed.
#pragma once
#include <string>
#include <vector>

namespace cumalica {

struct TetherCandidate {
    std::string host;        // phone IP (the gateway on the USB interface)
    std::string adapter;     // adapter description, for display
};

// Returns all interfaces that look like a USB-tethered phone, best first.
std::vector<TetherCandidate> detect_usb_tether();

// Convenience: the best phone IP, or empty if none found.
std::string detect_usb_tether_host();

} // namespace cumalica
