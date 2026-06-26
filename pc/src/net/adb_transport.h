// USB transport: sets up `adb forward` so the phone's TCP server is reachable on
// localhost. See docs/PROTOCOL.md §1 (Transports).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace cumalica {

// Runs `adb forward tcp:<local> tcp:<remote>`. Returns true on success.
// After this, connect TcpClient to 127.0.0.1:<local>.
bool adb_forward(uint16_t local_port, uint16_t remote_port);

// Removes a previously created forward (best effort).
void adb_remove_forward(uint16_t local_port);

// Returns true if at least one device is visible to `adb devices`.
bool adb_device_present();

// Serials of all ready ("device" state) adb devices. For multi-phone over USB.
std::vector<std::string> adb_list_serials();

// Per-device forward: `adb -s <serial> forward tcp:<local> tcp:<remote>`. Lets several
// phones be forwarded to distinct local ports at once.
bool adb_forward_serial(const std::string& serial, uint16_t local_port, uint16_t remote_port);

// Tries `adb connect <host>:<port>` (wireless debugging / tcpip mode). Returns true if the
// device is now connected. Used to bring a Wi-Fi phone into adb so scrcpy can mirror it.
bool adb_connect(const std::string& host, uint16_t port);

// Tries to connect to the phone (by IP) through adb's mDNS-discovered Wireless Debugging
// service (`adb mdns services`). Handles Android 11+ wireless debugging (random port) once
// the phone has been paired. Returns true if connected.
bool adb_connect_mdns(const std::string& host);

// The adb.exe the app uses for all adb operations. scrcpy is pointed at the SAME binary
// (via the ADB env var) so they share one adb server and wireless connections aren't lost.
const std::string& adb_exe_path();

} // namespace cumalica
