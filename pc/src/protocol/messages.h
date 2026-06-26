// Typed control messages and JSON (de)serialization — see docs/PROTOCOL.md §6.
#pragma once
#include <optional>
#include <string>
#include <vector>
#include "../common/byte_buffer.h"
#include "../common/json.h"

namespace cumalica {

struct StreamParams {
    int width = 1280;
    int height = 720;
    int fps = 30;
    int bitrate_kbps = 6000;

    json::Value to_json() const;
    static StreamParams from_json(const json::Value& v);
};

struct CameraInfo {
    std::string id;            // opaque Camera2 id, authoritative token
    std::string label;         // human label
    std::string facing;        // back | front | external
    std::string type;          // main | ultrawide | tele | macro | front | depth | unknown
    std::optional<double> focal_mm;
    bool has_flash = false;
    int max_width = 0, max_height = 0, max_fps = 0;

    static CameraInfo from_json(const json::Value& v);
};

struct Hello {
    int v = 1;
    std::string client = "Cumalica/0.1 (windows)";
    StreamParams desired;
    json::Value to_json() const;
};

struct HelloAck {
    int v = 1;
    std::string device;
    std::string device_id;     // stable per-phone id (for hotkey persistence)
    std::string active_camera;
    StreamParams stream;
    std::vector<CameraInfo> cameras;
    int battery = -1;          // 0..100, -1 = unknown
    bool charging = false;
    static HelloAck from_json(const json::Value& v);
};

struct SetCamera {
    std::string id;
    json::Value to_json() const;
};

struct SetParams {
    std::optional<int> width, height, fps, bitrate_kbps, orientation;
    std::optional<double> zoom;          // 1.0 = none; up to camera max
    std::optional<double> pan_x, pan_y;  // zoomed-area center 0..1 (0.5 = middle)
    std::optional<bool> torch;           // continuous flashlight on/off
    std::optional<bool> autofocus;       // true = trigger a one-shot refocus
    std::optional<bool> af_continuous;   // true = continuous AF on; false = manual focus
    std::optional<double> focus_distance;// manual focus 0.0 (far) .. 1.0 (near); AF off
    std::optional<bool> flash;           // capture flash (reserved)
    json::Value to_json() const;
};

struct Status {
    bool ok = true;
    std::string active_camera;
    std::optional<StreamParams> stream;
    std::string message;
    int battery = -1;          // 0..100, -1 = not present in this message
    bool charging = false;
    static Status from_json(const json::Value& v);
};

struct VideoConfig {
    std::string codec = "h264";
    int width = 0, height = 0, fps = 0, orientation = 0;
    std::string camera_id;
    static VideoConfig from_json(const json::Value& v);
};

struct ErrorMsg {
    std::string code;
    bool fatal = false;
    std::string message;
    static ErrorMsg from_json(const json::Value& v);
};

// Helpers to turn a typed message into the JSON-encoded payload bytes.
Bytes json_payload(const json::Value& v);

} // namespace cumalica
