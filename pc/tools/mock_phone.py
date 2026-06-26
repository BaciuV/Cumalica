#!/usr/bin/env python3
"""Mock phone server implementing the Cumalica protocol (docs/PROTOCOL.md).

Lets you develop/validate the PC client (and your understanding of the protocol)
without an actual Android device. It:
  * accepts a TCP client on :4747,
  * replies to HELLO with a HELLO_ACK advertising three fake lenses,
  * streams dummy VIDEO_FRAME frames (not real H.264 — just sized blobs),
  * handles SET_CAMERA / SET_PARAMS / PING and reports status.

Run:  python tools/mock_phone.py
Then: cumalica --host 127.0.0.1
"""
import json
import socket
import struct
import threading
import time

HOST, PORT = "0.0.0.0", 4747
MAGIC = b"PC"

# Message types (must match docs/PROTOCOL.md §3).
HELLO, HELLO_ACK, CAMERA_LIST, SET_CAMERA, SET_PARAMS = 0x01, 0x02, 0x03, 0x04, 0x05
STATUS, ERROR, PING, PONG, BYE = 0x06, 0x07, 0x08, 0x09, 0x0A
VIDEO_CONFIG, VIDEO_FRAME = 0x20, 0x21
FLAG_KEYFRAME = 0x01

CAMERAS = [
    {"id": "0", "label": "Back Main", "facing": "back", "type": "main",
     "focal_mm": 24.0, "has_flash": True, "max": {"width": 4080, "height": 3072, "fps": 30}},
    {"id": "1", "label": "Back Ultra-Wide", "facing": "back", "type": "ultrawide",
     "focal_mm": 13.0, "has_flash": False, "max": {"width": 4080, "height": 3072, "fps": 30}},
    {"id": "2", "label": "Back Macro", "facing": "back", "type": "macro",
     "focal_mm": 24.0, "has_flash": False, "max": {"width": 1920, "height": 1080, "fps": 30}},
    {"id": "3", "label": "Front", "facing": "front", "type": "front",
     "focal_mm": 27.0, "has_flash": False, "max": {"width": 3280, "height": 2464, "fps": 30}},
]


class Client(threading.Thread):
    def __init__(self, conn, addr):
        super().__init__(daemon=True)
        self.conn = conn
        self.addr = addr
        self.lock = threading.Lock()
        self.active = "0"
        self.params = {"width": 1280, "height": 720, "fps": 30, "bitrate_kbps": 6000}
        self.running = True

    def send(self, mtype, payload=b"", flags=0, stamp=0):
        if isinstance(payload, (dict, list)):
            payload = json.dumps(payload).encode()
        header = MAGIC + struct.pack(">BBII", mtype, flags, len(payload), stamp & 0xFFFFFFFF)
        with self.lock:
            self.conn.sendall(header + payload)

    def read_frame(self):
        hdr = self._recv_exact(12)
        if not hdr:
            return None
        if hdr[:2] != MAGIC:
            raise ValueError("bad magic")
        mtype, flags, plen, stamp = struct.unpack(">BBII", hdr[2:])
        payload = self._recv_exact(plen) if plen else b""
        return mtype, flags, stamp, payload

    def _recv_exact(self, n):
        buf = b""
        while len(buf) < n:
            chunk = self.conn.recv(n - len(buf))
            if not chunk:
                return None
            buf += chunk
        return buf

    def start_stream(self):
        self.send(VIDEO_CONFIG, {"codec": "h264", "width": self.params["width"],
                                 "height": self.params["height"], "fps": self.params["fps"],
                                 "orientation": 0, "camera_id": self.active})

    def stream_loop(self):
        pts = 0
        i = 0
        while self.running:
            keyframe = (i % 30 == 0)  # ~1s GOP at 30fps
            # Dummy payload sized roughly like a real frame; NOT decodable H.264.
            size = 12000 if keyframe else 3000
            self.send(VIDEO_FRAME, b"\x00" * size,
                      flags=FLAG_KEYFRAME if keyframe else 0, stamp=pts)
            i += 1
            pts += int(1000 / self.params["fps"])
            time.sleep(1.0 / self.params["fps"])

    def run(self):
        print(f"[mock] client connected: {self.addr}")
        try:
            while self.running:
                frame = self.read_frame()
                if frame is None:
                    break
                mtype, flags, stamp, payload = frame
                if mtype == HELLO:
                    req = json.loads(payload or b"{}")
                    print(f"[mock] HELLO from {req.get('client')}, desired={req.get('desired')}")
                    self.params.update({k: v for k, v in req.get("desired", {}).items()})
                    self.send(HELLO_ACK, {"v": 1, "device": "Mock Pixel", "active_camera": self.active,
                                          "stream": self.params, "cameras": CAMERAS})
                    self.start_stream()
                    threading.Thread(target=self.stream_loop, daemon=True).start()
                elif mtype == SET_CAMERA:
                    new = json.loads(payload)["id"]
                    ok = any(c["id"] == new for c in CAMERAS)
                    if ok:
                        self.active = new
                        print(f"[mock] switched to camera {new}")
                        self.start_stream()
                    self.send(STATUS, {"ok": ok, "active_camera": self.active,
                                       "stream": self.params,
                                       "message": "switched" if ok else "no such camera"})
                elif mtype == SET_PARAMS:
                    p = json.loads(payload)
                    self.params.update({k: v for k, v in p.items() if k in self.params})
                    print(f"[mock] params -> {self.params}")
                    self.start_stream()
                    self.send(STATUS, {"ok": True, "active_camera": self.active,
                                       "stream": self.params, "message": "params updated"})
                elif mtype == PING:
                    self.send(PONG, b"", stamp=stamp)
                elif mtype == BYE:
                    break
        except (ConnectionError, ValueError, OSError) as e:
            print(f"[mock] connection ended: {e}")
        finally:
            self.running = False
            self.conn.close()
            print("[mock] client gone")


def main():
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind((HOST, PORT))
    srv.listen(1)
    print(f"[mock] phone listening on {HOST}:{PORT} (Ctrl+C to stop)")
    try:
        while True:
            conn, addr = srv.accept()
            Client(conn, addr).start()
    except KeyboardInterrupt:
        print("\n[mock] shutting down")
    finally:
        srv.close()


if __name__ == "__main__":
    main()
