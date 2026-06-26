// Virtual webcam output. Registers a Windows camera (via Media Foundation
// MFCreateVirtualCamera, Windows 11) so apps like Zoom/Teams/OBS can select
// "Cumalica" and receive the decoded frames.
//
// Implemented when CUMALICA_USE_MEDIAFOUNDATION is defined; otherwise a stub.
// NOTE: A Media Foundation virtual camera requires a separately-registered media
// source DLL (a Frame Server source). The full COM source is substantial; this
// class is the integration seam — start()/stop() and frame submission — that the
// preview path also flows through, so the app works today with preview-only.
#pragma once
#include <memory>
#include "../video/video_sink.h"

namespace cumalica {

class VirtualCamera : public IFrameConsumer {
public:
    VirtualCamera();
    ~VirtualCamera() override;

    static bool available();

    bool start(int width, int height, int fps);
    void stop();

    void on_decoded_frame(const DecodedFrame& frame) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace cumalica
