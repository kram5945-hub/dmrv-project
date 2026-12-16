#!/usr/bin/env python3
"""Імітатор плати для перевірки digimap_pc.py без машини.

  python3 sim_board.py http 8080      — Wi-Fi: у програмі адреса 127.0.0.1:8080
  python3 sim_board.py serial         — кабель: друкує шлях віртуального порту (pty), його вибрати в програмі

Формати — ті самі, що у прошивці (firmware/dmrv_logger/pc_link.cpp, web::printMapJson).
"""
import json
import math
import os
import random
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

RPM = [0, 468, 702, 936, 1404, 1872, 2340, 2808, 3276, 3744, 4212, 4680, 5148, 5616, 6084, 7000]
ADC = [0, 85, 170, 204, 255, 289, 340, 374, 425, 510, 595, 680, 765, 850, 935, 1020]
KPA = [10.67 + a * 0.091146 for a in ADC]
T0 = time.time()
cells = [[0, 0, 0, 0] for _ in range(256)]


def info():
    return {"name": "Digifant MAP", "fw": "0.2.0-beta+sim", "n": 16, "maps": 2, "rpm": RPM,
            "kpa": [round(k, 1) for k in KPA], "map_v": [round((k - 13) / 18.9, 3) for k in KPA],
            "vanko": [int(300 + 3800 * (r / 15) ** 1.2 * (0.4 + 0.6 * c / 15)) for r in range(16) for c in range(16)],
            "kpa_est": [13.0, 18.9], "lam_rich": 0.45, "work_crc": "00000000"}


def state():
    t = time.time() - T0
    rpm = 900 + 2200 * max(0.0, math.sin(t / 4)) ** 3 + random.uniform(-20, 20)
    map_v = 1.6 + 2.6 * max(0.0, math.sin(t / 4)) ** 2 + random.uniform(-0.03, 0.03)
    kpa = 13 + 18.9 * map_v
    maf = 1.3 + 0.7 * (map_v - 1.6) + random.uniform(-0.02, 0.02)
    r = min(range(16), key=lambda i: abs(KPA[i] - kpa))
    c = min(range(16), key=lambda i: abs(RPM[i] - rpm))
    x = cells[r * 16 + c]
    mv = int(maf * 1000)
    x[1] += 1
    x[0] = mv if x[1] == 1 else (x[0] * (x[1] - 1) + mv) // x[1]
    x[2] = mv if x[1] == 1 else min(x[2], mv)
    x[3] = max(x[3], mv)
    live = {"t": int(t * 1000), "rpm": round(rpm), "hz": round(rpm / 30, 2), "map": round(map_v, 3),
            "kpa": round(kpa, 3), "maf": round(maf, 3), "g19": 0.35, "lam": round(0.45 + 0.4 * math.sin(t * 2), 3),
            "g19m": 1, "eng": 2, "run": True, "byp": False, "lamon": True, "log": True, "file": 12,
            "fl": 0, "mode": 0}
    return live, (r, c)


def map_json(m):
    _, cur = state()
    return {"m": m, "eng": 2, "run": True, "cm": 0, "cur": list(cur), "c": cells if m == 0 else [[0, 0, 0, 0]] * 256}


class H(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path.startswith("/pc/info"):
            body = info()
        elif self.path.startswith("/pc/live"):
            body = state()[0]
        elif self.path.startswith("/map.json"):
            body = map_json(int(self.path.split("m=")[-1]) if "m=" in self.path else 0)
        else:
            self.send_response(404)
            self.end_headers()
            return
        b = json.dumps(body, separators=(",", ":")).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def log_message(self, *a):
        pass


def run_serial():
    import pty
    import tty
    master, slave = pty.openpty()
    tty.setraw(slave)
    print("порт:", os.ttyname(slave), flush=True)
    on = False
    buf = b""
    nxt = 0
    os.set_blocking(master, False)
    while True:
        try:
            buf += os.read(master, 1024)
        except (BlockingIOError, OSError):
            pass
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            cmd = line.decode().strip()
            out = ""
            if cmd == "pc info":
                out = "@I " + json.dumps(info(), separators=(",", ":")) + "\n"
            elif cmd.startswith("pc map"):
                out = "@M " + json.dumps(map_json(int(cmd.split()[-1])), separators=(",", ":")) + "\n"
            elif cmd in ("pc on", "pc off"):
                on = cmd == "pc on"
                out = f"# {cmd}\n"
            os.write(master, out.encode())
        if on and time.time() >= nxt:
            nxt = time.time() + 0.1
            os.write(master, ("@L " + json.dumps(state()[0], separators=(",", ":")) + "\n").encode())
        time.sleep(0.01)


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "serial":
        run_serial()
    else:
        port = int(sys.argv[2]) if len(sys.argv) > 2 else 8080
        print(f"http://127.0.0.1:{port}", flush=True)
        ThreadingHTTPServer(("127.0.0.1", port), H).serve_forever()
