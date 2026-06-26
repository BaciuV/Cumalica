// Shared contract between the Cumalica app (frame producer) and the Media Foundation
// virtual-camera source DLL (frame consumer, loaded by the Windows Frame Server).
//
// The app writes the current camera frame as NV12 into a named shared-memory section;
// the source DLL reads it whenever the Frame Server requests a sample.
#pragma once
#include <cstdint>
#include <cstring>
#include <guiddef.h>

namespace cumalica::vcam {

// CLSID of the Cumalica virtual-camera media source (registered in the registry).
// {7B89D2F1-4C3A-4E8B-9A1D-2F6E5C8B3A47}
// Use the macro form so it can also be referenced from the .def/registration.
struct __declspec(uuid("7B89D2F1-4C3A-4E8B-9A1D-2F6E5C8B3A47")) CumalicaVCamSource;

inline constexpr GUID kCumalicaVCamCLSID =
    {0x7b89d2f1, 0x4c3a, 0x4e8b, {0x9a, 0x1d, 0x2f, 0x6e, 0x5c, 0x8b, 0x3a, 0x47}};

inline constexpr wchar_t kVCamFriendlyName[] = L"Cumalica Animala";

// Virtual camera advertises this fixed format (most compatible: NV12). Full HD.
inline constexpr uint32_t kVCamWidth  = 1920;
inline constexpr uint32_t kVCamHeight = 1080;
inline constexpr uint32_t kVCamFps    = 30;

// Cross-session shared frame buffer. The app (producer) runs in the interactive
// user session; the Frame Server that loads the source DLL runs in session 0 inside
// an AppContainer. A "Local\\" named section is per-session, so the two never meet —
// instead we back the mapping with a FILE in Program Files\Cumalica, which the
// AppContainer can read (Program Files grants ALL APPLICATION PACKAGES read) and the
// app can write (register_vcam grants Users:Modify on that folder). A lock-free
// seqlock on the header's `sequence` (odd = mid-write) replaces a cross-session mutex.
inline constexpr wchar_t kSharedFilePath[] = L"C:\\Program Files\\Cumalica\\vcam_frame.bin";

inline constexpr uint32_t kFrameMagic = 0x4d435643; // 'CVCM'

#pragma pack(push, 1)
struct SharedFrameHeader {
    uint32_t magic;       // kFrameMagic once initialized
    uint32_t width;
    uint32_t height;
    uint32_t format;      // 0 = NV12
    uint32_t sequence;    // bumped on each new frame; 0 = no frame yet
    uint32_t data_size;   // NV12 byte count = width*height*3/2
    uint64_t pts_100ns;   // presentation time (optional)
};
#pragma pack(pop)

// NV12 plane size for the fixed format.
inline constexpr uint32_t kNV12Size = kVCamWidth * kVCamHeight * 3 / 2;
inline constexpr uint32_t kSharedSize = sizeof(SharedFrameHeader) + kNV12Size;

// Converts a BGRA frame to NV12 at the virtual camera's fixed size, preserving the
// source aspect ratio (letterbox/pillarbox with black bars) so a rotated portrait
// frame isn't squished into the landscape format. `dst` must hold kNV12Size bytes.
// Kept dependency-free so both the app and (potentially) the DLL can use it.
inline void bgra_to_nv12_scaled(const uint8_t* bgra, int src_w, int src_h,
                                uint8_t* dst) {
    const int W = int(kVCamWidth), H = int(kVCamHeight);
    uint8_t* y_plane = dst;
    uint8_t* uv_plane = dst + size_t(W) * H;
    if (src_w <= 0 || src_h <= 0) { return; }

    // Black background (video-range NV12: Y=16, U=V=128) for the letterbox bars.
    std::memset(y_plane, 16, size_t(W) * H);
    std::memset(uv_plane, 128, size_t(W) * H / 2);

    // Largest aspect-preserving fit rectangle, centered; keep offsets/size even so
    // NV12 chroma stays aligned.
    double sx_ratio = double(W) / src_w, sy_ratio = double(H) / src_h;
    double scale = sx_ratio < sy_ratio ? sx_ratio : sy_ratio;
    int dw = int(src_w * scale); if (dw < 2) dw = 2; dw &= ~1;
    int dh = int(src_h * scale); if (dh < 2) dh = 2; dh &= ~1;
    int ox = ((W - dw) / 2) & ~1;
    int oy = ((H - dh) / 2) & ~1;

    for (int y = 0; y < dh; ++y) {
        int sy = int(int64_t(y) * src_h / dh);
        int dyv = oy + y;
        for (int x = 0; x < dw; ++x) {
            int sx = int(int64_t(x) * src_w / dw);
            const uint8_t* p = bgra + (size_t(sy) * src_w + sx) * 4;
            int b = p[0], g = p[1], r = p[2];
            int Y = (77 * r + 150 * g + 29 * b) >> 8;
            int dxv = ox + x;
            y_plane[size_t(dyv) * W + dxv] = uint8_t(Y < 0 ? 0 : (Y > 255 ? 255 : Y));
            if ((y & 1) == 0 && (x & 1) == 0) {
                int U = ((-43 * r - 84 * g + 127 * b) >> 8) + 128;
                int V = ((127 * r - 106 * g - 21 * b) >> 8) + 128;
                uint8_t* uv = uv_plane + size_t(dyv / 2) * W + (dxv & ~1);
                uv[0] = uint8_t(U < 0 ? 0 : (U > 255 ? 255 : U));
                uv[1] = uint8_t(V < 0 ? 0 : (V > 255 ? 255 : V));
            }
        }
    }
}

} // namespace cumalica::vcam
