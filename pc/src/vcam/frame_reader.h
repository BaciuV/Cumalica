// Reads the latest NV12 frame the app published into shared memory. Used by the
// media-source DLL (running inside the Windows Frame Server process).
#pragma once
#include <windows.h>
#include <cstring>
#include <vector>
#include "vcam_contract.h"

namespace cumalica::vcam {

class FrameReader {
public:
    ~FrameReader() { close(); }

    bool open() {
        // Read the file-backed shared buffer the app publishes. May not exist yet if
        // the app hasn't started — caller retries open() until it does.
        _file = CreateFileW(kSharedFilePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (_file == INVALID_HANDLE_VALUE) { _file = nullptr; return false; }
        _map = CreateFileMappingW(_file, nullptr, PAGE_READONLY, 0, kSharedSize, nullptr);
        if (!_map) return false;
        _view = static_cast<uint8_t*>(MapViewOfFile(_map, FILE_MAP_READ, 0, 0, kSharedSize));
        return _view != nullptr;
    }

    // Copies the current NV12 frame into dst (kNV12Size bytes). Returns true if a real
    // app frame was present; otherwise fills the last good frame, else neutral bars.
    bool read(uint8_t* dst) {
        if (!_view) { fill_gray(dst); return false; }
        auto* h = reinterpret_cast<const volatile SharedFrameHeader*>(_view);
        // Seqlock read: snapshot an even (stable) sequence, copy, verify unchanged.
        for (int tries = 0; tries < 4; ++tries) {
            uint32_t s1 = h->sequence;
            if (h->magic != kFrameMagic || s1 == 0 || (s1 & 1u) || h->data_size != kNV12Size)
                break;                                   // no frame / mid-write
            MemoryBarrier();
            std::memcpy(dst, _view + sizeof(SharedFrameHeader), kNV12Size);
            MemoryBarrier();
            if (h->sequence == s1) {                     // not overwritten while copying
                std::memcpy(_last.data(), dst, kNV12Size);
                _haveLast = true;
                return true;
            }
        }
        if (_haveLast) { std::memcpy(dst, _last.data(), kNV12Size); return true; }
        fill_gray(dst);
        return false;
    }

    void close() {
        if (_view) { UnmapViewOfFile(_view); _view = nullptr; }
        if (_map) { CloseHandle(_map); _map = nullptr; }
        if (_file) { CloseHandle(_file); _file = nullptr; }
    }

private:
    // SMPTE-style vertical color bars, so "Cumalica" is obviously live before a
    // phone is connected.
    static void fill_gray(uint8_t* dst) {
        struct YUV { uint8_t y, u, v; };
        static const YUV bars[8] = {
            {235,128,128},{210, 16,146},{170,166, 16},{145, 54, 34},
            {106,202,222},{ 81, 90,240},{ 41,240,110},{ 16,128,128}};
        const uint32_t W = kVCamWidth, H = kVCamHeight;
        uint8_t* y = dst;
        uint8_t* uv = dst + size_t(W) * H;
        for (uint32_t r = 0; r < H; ++r)
            for (uint32_t c = 0; c < W; ++c)
                y[size_t(r) * W + c] = bars[(c * 8) / W].y;
        for (uint32_t r = 0; r < H / 2; ++r)
            for (uint32_t c = 0; c < W; c += 2) {
                const YUV& b = bars[(c * 8) / W];
                uv[size_t(r) * W + c] = b.u;
                uv[size_t(r) * W + c + 1] = b.v;
            }
    }

    HANDLE _file = nullptr, _map = nullptr;
    uint8_t* _view = nullptr;
    std::vector<uint8_t> _last = std::vector<uint8_t>(kNV12Size);
    bool _haveLast = false;
};

} // namespace cumalica::vcam
