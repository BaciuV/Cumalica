// Lightweight file logger for the virtual-camera DLL (which runs inside the Frame
// Server service process, so it can't use the app's stderr). Writes to a
// world-writable path. Diagnostic; safe to disable for release.
#pragma once

namespace cumalica::vcam {
void vcam_log(const char* fmt, ...);
}
