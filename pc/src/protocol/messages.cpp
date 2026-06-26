#include "messages.h"

namespace cumalica {

using json::Value;

Bytes json_payload(const Value& v) {
    std::string s = v.dump();
    return Bytes(s.begin(), s.end());
}

// ------------------------------- StreamParams -----------------------------

Value StreamParams::to_json() const {
    Value o = Value::make_object();
    o.set("width", width).set("height", height).set("fps", fps)
     .set("bitrate_kbps", bitrate_kbps);
    return o;
}

StreamParams StreamParams::from_json(const Value& v) {
    StreamParams s;
    s.width = v["width"].as_int(s.width);
    s.height = v["height"].as_int(s.height);
    s.fps = v["fps"].as_int(s.fps);
    s.bitrate_kbps = v["bitrate_kbps"].as_int(s.bitrate_kbps);
    return s;
}

// -------------------------------- CameraInfo ------------------------------

CameraInfo CameraInfo::from_json(const Value& v) {
    CameraInfo c;
    c.id = v["id"].as_string();
    c.label = v["label"].as_string(c.id);
    c.facing = v["facing"].as_string("back");
    c.type = v["type"].as_string("unknown");
    if (v["focal_mm"].is_number()) c.focal_mm = v["focal_mm"].as_number();
    c.has_flash = v["has_flash"].as_bool(false);
    const Value& mx = v["max"];
    c.max_width = mx["width"].as_int(0);
    c.max_height = mx["height"].as_int(0);
    c.max_fps = mx["fps"].as_int(0);
    return c;
}

// ----------------------------------- Hello --------------------------------

Value Hello::to_json() const {
    Value o = Value::make_object();
    o.set("v", v).set("client", client);
    json::Array decode;
    decode.push_back(Value("h264"));
    o.set("decode", Value(std::move(decode)));
    o.set("desired", desired.to_json());
    return o;
}

HelloAck HelloAck::from_json(const Value& v) {
    HelloAck a;
    a.v = v["v"].as_int(1);
    a.device = v["device"].as_string("Unknown device");
    a.device_id = v["device_id"].as_string();
    a.active_camera = v["active_camera"].as_string();
    a.stream = StreamParams::from_json(v["stream"]);
    for (const auto& c : v["cameras"].as_array())
        a.cameras.push_back(CameraInfo::from_json(c));
    a.battery = v["battery"].as_int(-1);
    a.charging = v["charging"].as_bool(false);
    return a;
}

// -------------------------------- SetCamera -------------------------------

Value SetCamera::to_json() const {
    Value o = Value::make_object();
    o.set("id", id);
    return o;
}

// -------------------------------- SetParams -------------------------------

Value SetParams::to_json() const {
    Value o = Value::make_object();
    if (width) o.set("width", *width);
    if (height) o.set("height", *height);
    if (fps) o.set("fps", *fps);
    if (bitrate_kbps) o.set("bitrate_kbps", *bitrate_kbps);
    if (orientation) o.set("orientation", *orientation);
    if (zoom) o.set("zoom", *zoom);
    if (pan_x) o.set("pan_x", *pan_x);
    if (pan_y) o.set("pan_y", *pan_y);
    if (torch) o.set("torch", *torch);
    if (autofocus) o.set("autofocus", *autofocus);
    if (af_continuous) o.set("af_continuous", *af_continuous);
    if (focus_distance) o.set("focus_distance", *focus_distance);
    if (flash) o.set("flash", *flash);
    return o;
}

// ---------------------------------- Status --------------------------------

Status Status::from_json(const Value& v) {
    Status s;
    s.ok = v["ok"].as_bool(true);
    s.active_camera = v["active_camera"].as_string();
    if (v["stream"].is_object()) s.stream = StreamParams::from_json(v["stream"]);
    s.message = v["message"].as_string();
    s.battery = v["battery"].as_int(-1);
    s.charging = v["charging"].as_bool(false);
    return s;
}

// ------------------------------- VideoConfig ------------------------------

VideoConfig VideoConfig::from_json(const Value& v) {
    VideoConfig c;
    c.codec = v["codec"].as_string("h264");
    c.width = v["width"].as_int(0);
    c.height = v["height"].as_int(0);
    c.fps = v["fps"].as_int(0);
    c.orientation = v["orientation"].as_int(0);
    c.camera_id = v["camera_id"].as_string();
    return c;
}

// --------------------------------- ErrorMsg -------------------------------

ErrorMsg ErrorMsg::from_json(const Value& v) {
    ErrorMsg e;
    e.code = v["code"].as_string();
    e.fatal = v["fatal"].as_bool(false);
    e.message = v["message"].as_string();
    return e;
}

} // namespace cumalica
