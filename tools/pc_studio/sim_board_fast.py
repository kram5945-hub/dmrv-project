#!/usr/bin/env python3
"""Імітатор плати Digifant MAP (прошивка 21.12.2026, PR #103–#114) — перевірка Digifant MAP Studio без машини.

  python3 sim_board_fast.py              — кабель: друкує шлях віртуального порту (лише Linux / macOS)
  python3 sim_board_fast.py http 8080    — Wi-Fi: у програмі адреса 127.0.0.1:8080

Кабель: pc info → @I, pc fast on → @H + @S на кожен запис (200/с), pc on → @L (10/с), pc map 0|2 → @M,
pc problems → @P, pc learn [on|off|cells|reset|restore|mask HEX64] → @N. Щоб перевірити розбір, @M, @P і
@N пишуться шматками, між якими вклинюються рядки @S (так буває і на платі: @S пише інша задача).
Wi-Fi: /pc/info, /pc/live, /pc/problems, /map.json?m=0|2, GET/POST /pc/learn, POST /map/work.

Онлайн-навчання імітується: коли ввімкнене, плата потроху підтягує робочу карту (до 10 мВ за раз) і
раз на 20 с «зберігає» її — тоді змінюється work_crc у /pc/info.
"""
import json
import math
import os
import random
import struct
import sys
import threading
import time
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import learn as L  # noqa: E402  — сітка, VanKo

FSR, DIV, LFSR, PPR = 4.096, 1.47, 2.048, 2.0
KPA = (10.67, 18.28)
HEADER = {"fw": "0.2.0-beta_sim", "period_ms": 5, "ads_fsr_v": FSR, "map_div": DIV, "ref_div": DIV,
          "ppr": PPR, "lam_fsr_v": LFSR, "lam_poll_ms": 100, "lam_rich_v": 0.45, "kpa_est": list(KPA),
          "fields": "seq,t_us,rpm_period_us,map_adc,ref_adc,lambda_adc,flags,mode,g19_mv"}
LOCK = threading.Lock()
# Крива «кПа × об/хв → мВ рідного ДМРВ» чату ідеальної карти (21.12.2026) — лише щоб імітатор давав схожий ДМРВ
CURVE = [[32500, 961], [38900, 1243], [47200, 1535], [57600, 1788], [69600, 2038], [84500, 2288], [103400, 2544],
         [124400, 2735], [150000, 2902], [181700, 3217], [222100, 3463], [271800, 3846], [351500, 4217]]


def curve_mv(p):
    p = min(CURVE[-1][0], max(CURVE[0][0], p))
    for j in range(1, len(CURVE)):
        if p <= CURVE[j][0]:
            a, b = CURVE[j - 1], CURVE[j]
            t = (math.log(p) - math.log(a[0])) / (math.log(b[0]) - math.log(a[0]))
            return a[1] + (b[1] - a[1]) * t
    return CURVE[-1][1]


def axis_pos(axis, v):
    if v <= axis[0]:
        return 0, 0.0
    if v >= axis[-1]:
        return len(axis) - 2, 1.0
    i = max(k for k in range(len(axis) - 1) if axis[k] <= v)
    return i, (v - axis[i]) / (axis[i + 1] - axis[i])


class Board:
    def __init__(self):
        self.t0 = time.monotonic()
        self.work = [[L.VANKO_MV[r][c] for c in range(16)] for r in range(16)]
        self.saved_crc = self.crc()
        self.backups = []
        self.coll = [[[0, 0, 0, 0] for _ in range(16)] for _ in range(16)]
        self.ol_on = False
        self.mask = bytearray(32)
        self.updates = self.frames = self.limit = self.order = self.nvs = 0
        self.ver = 1
        self.stat = [[0, 0, 0, 0, 0] for _ in range(256)]
        self.last_save = time.monotonic()
        self.cur = (8, 6)

    def crc(self):
        return "%08X" % (zlib.crc32(struct.pack("<256H", *[v for row in self.work for v in row])) & 0xFFFFFFFF)

    def sample(self):
        t = time.monotonic() - self.t0
        k = max(0.0, math.sin(t / 4))
        rpm = 900 + 2200 * k ** 3 + random.uniform(-15, 15)
        map_v = 1.0 + 2.6 * k ** 2 + random.uniform(-0.02, 0.02)
        kpa = KPA[0] + KPA[1] * map_v
        maf = curve_mv(kpa * rpm) / 1000 + random.uniform(-0.01, 0.01)
        lam = 0.45 + 0.4 * math.sin(t * 2)
        r0, fr = axis_pos(L.KPA_AXIS, kpa)
        c0, fc = axis_pos(L.RPM_AXIS, rpm)
        self.cur = (r0, c0, fr, fc)
        rn, cn = r0 + (fr > 0.5), c0 + (fc > 0.5)
        x = self.coll[rn][cn]
        mv = round(maf * 1000)
        x[1] += 1
        x[0] = mv if x[1] == 1 else round(x[0] + (mv - x[0]) / min(x[1], 1000))
        x[2] = mv if x[1] == 1 else min(x[2], mv)
        x[3] = max(x[3], mv)
        ol_frame = False
        if self.ol_on and random.random() < 0.02:
            i = rn * 16 + cn
            if not self.mask[i >> 3] & (1 << (i & 7)):
                d = max(-10, min(10, round(0.25 * (mv - self.work[rn][cn]))))
                if d:
                    self.work[rn][cn] += d
                    self.updates += 1
                    s = self.stat[i]
                    s[0] += 1; s[1] += d; s[2] += 1; s[3] += d; s[4] += 1
                ol_frame = True
            self.frames += 1
        if self.ol_on and time.monotonic() - self.last_save > 20 and self.crc() != self.saved_crc:
            self.backups = ([self.saved_crc] + self.backups)[:3]
            self.saved_crc = self.crc()
            self.nvs += 1
            self.ver += 1
            self.last_save = time.monotonic()
        return t, rpm, map_v, kpa, maf, lam, ol_frame

    def info(self):
        return {"name": "Digifant MAP", "fw": HEADER["fw"], "n": 16, "maps": 1, "wifi_mode": "sta",
                "online_learn": self.ol_on, "rpm": L.RPM_AXIS, "kpa": [round(k, 1) for k in L.KPA_AXIS],
                "map_v": [round((k - KPA[0]) / KPA[1], 3) for k in L.KPA_AXIS],
                "vanko": [v for row in L.VANKO_MV for v in row], "kpa_est": list(KPA), "lam_rich": 0.45,
                "work_crc": self.saved_crc}

    def learn_json(self, cells=False):
        d = {"on": self.ol_on, "k": 0.25, "step_mv": 10, "trip_limit_mv": 150, "save_min": 2, "frames": self.frames,
             "skip": {"ecu": 0, "g19map": 0, "bypass": 0, "flags": 0, "rpm": 0, "ref": 0, "hold": 0, "steady": 0, "queue": 0},
             "updates": self.updates, "limit": self.limit, "order": self.order, "sigma": 0, "empty": 0, "masked": 0,
             "nvs_writes": self.nvs, "ver": self.ver, "crc": self.saved_crc, "mask": self.mask.hex().upper(),
             "backups": [{"crc": c} for c in self.backups]}
        if cells:
            d["cells"] = [list(s) for s in self.stat]
        return d

    def map_json(self, m):
        if m == 2:
            c = [[v, 1, v, v] for row in self.work for v in row]
        else:
            c = [x for row in self.coll for x in row]
        r0, c0, fr, fc = self.cur if len(self.cur) == 4 else (8, 6, 0.0, 0.0)
        d = {"m": m, "run": True, "cm": 0, "cur": [r0 + (fr > 0.5), c0 + (fc > 0.5)], "pos": [r0, c0, round(fr, 3), round(fc, 3)], "c": c}
        if m == 2:
            d["learn"] = self.learn_json(True)
        return d

    def live(self):
        t, rpm, map_v, kpa, maf, lam, olf = self.sample()
        return {"t": int(t * 1000), "rpm": round(rpm), "hz": round(rpm / 30, 2), "map": round(map_v, 3), "kpa": round(kpa, 1),
                "maf": round(maf, 3), "g19": 0.35, "lam": round(lam, 3), "g19m": 1, "run": True, "byp": False,
                "ol": self.ol_on, "lamon": True, "log": True, "file": 7, "fl": 128 if olf else 0, "mode": 0}

    def learn_cmd(self, a2, arg=None):
        if a2 == "on":
            self.ol_on = True
        elif a2 == "off":
            self.ol_on = False
        elif a2 == "reset":
            for s in self.stat:
                s[2] = s[3] = 0
        elif a2 == "restore":
            if not self.backups:
                return False
            self.saved_crc = self.backups.pop(0)
            self.work = [[L.VANKO_MV[r][c] for c in range(16)] for r in range(16)]
            self.saved_crc = self.crc()
        elif a2 == "mask":
            try:
                self.mask = bytearray.fromhex(arg)
                assert len(self.mask) == 32
            except Exception:  # noqa: BLE001
                return False
        return True

    def problems(self):
        return {"p": [{"l": "warn", "t": "Відкинуто 12 імпульсів RPM як завади."}]}


B = Board()


def serial_main():
    import pty  # noqa: PLC0415
    import select  # noqa: PLC0415
    master, slave = pty.openpty()
    print("порт:", os.ttyname(slave), flush=True)
    fast = live = False
    seq = 0
    next_s = next_l = time.monotonic()
    inbuf = b""
    pending = []

    def queue(body: bytes, n=150):
        pending.extend(body[i:i + n] for i in range(0, len(body), n))

    while True:
        r, _, _ = select.select([master], [], [], 0.002)
        if r:
            inbuf += os.read(master, 1024)
            while b"\n" in inbuf:
                line, inbuf = inbuf.split(b"\n", 1)
                cmd = line.decode(errors="replace").strip()
                with LOCK:
                    if cmd == "pc info":
                        queue(b"@I " + json.dumps(B.info()).encode() + b"\n", 4000)
                    elif cmd in ("pc fast on", "pc fast"):
                        live, fast = False, True
                        os.write(master, b"@H " + json.dumps(HEADER).encode() + b"\n# pc fast on\n")
                    elif cmd == "pc fast off":
                        fast = False
                    elif cmd == "pc on":
                        fast, live = False, True
                    elif cmd == "pc off":
                        live = False
                    elif cmd == "pc problems":
                        queue(b"@P " + json.dumps(B.problems(), ensure_ascii=True).encode() + b"\n", 60)
                    elif cmd.startswith("pc map"):
                        n = cmd.split()[-1]
                        if n not in ("0", "2"):
                            os.write(master, b"# error: pc map N, N = 0 (collected) or 2 (work); map 1 no longer exists\n")
                        else:
                            queue(b"@M " + json.dumps(B.map_json(int(n))).encode() + b"\n", 200)
                    elif cmd.startswith("pc learn"):
                        p = cmd.split()
                        a2 = p[2] if len(p) > 2 else None
                        if a2 and not B.learn_cmd(a2, p[3] if len(p) > 3 else None):
                            os.write(master, b"# error: pc learn mask HEX64\n")
                        else:
                            queue(b"@N " + json.dumps(B.learn_json(a2 == "cells")).encode() + b"\n", 300)
        now = time.monotonic()
        if fast:
            while next_s <= now:
                next_s += 0.005
                with LOCK:
                    t, rpm, map_v, kpa, maf, lam, olf = B.sample()
                per = int(60e6 / (rpm * PPR))
                la = int(lam / LFSR * 32768) if seq % 20 == 0 else ""
                fl = 128 if olf else 0
                if random.random() < 0.002:
                    seq += 3            # імітація втрати записів
                row = (f"@S {seq},{int(t * 1e6) & 0xFFFFFFFF},{per},{int(map_v / DIV / FSR * 32768)},"
                       f"{int(maf / DIV / FSR * 32768)},{la},{fl},0,350\n")
                seq += 1
                os.write(master, row.encode())
                if pending:
                    os.write(master, pending.pop(0))
        else:
            while pending:
                os.write(master, pending.pop(0))
        if live and now >= next_l:
            next_l = now + 0.1
            with LOCK:
                os.write(master, b"@L " + json.dumps(B.live()).encode() + b"\n")


class H(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def js(self, obj, code=200):
        b = json.dumps(obj, ensure_ascii=False).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def do_GET(self):
        u = urlparse(self.path)
        q = parse_qs(u.query)
        with LOCK:
            if u.path == "/pc/info":
                return self.js(B.info())
            if u.path == "/pc/live":
                return self.js(B.live())
            if u.path == "/pc/problems":
                return self.js(B.problems())
            if u.path == "/pc/learn":
                return self.js(B.learn_json(q.get("cells") == ["1"]))
            if u.path == "/map.json":
                m = int((q.get("m") or ["0"])[0])
                return self.js(B.map_json(m)) if m in (0, 2) else self.js({"error": "m"}, 400)
        self.js({"error": "not found"}, 404)

    def do_POST(self):
        u = urlparse(self.path)
        n = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(n).decode()
        with LOCK:
            if u.path == "/pc/learn":
                f = parse_qs(body)
                ok = True
                if "on" in f:
                    B.learn_cmd("on" if f["on"][0] == "1" else "off")
                if "mask" in f:
                    ok = B.learn_cmd("mask", f["mask"][0]) and ok
                if "reset" in f:
                    B.learn_cmd("reset")
                if "restore" in f:
                    ok = B.learn_cmd("restore") and ok
                if not ok:
                    self.send_response(400)
                    self.end_headers()
                    return
                return self.js(B.learn_json(False))
            if u.path == "/map/work":
                w = [[0xFFFF] * 16 for _ in range(16)]
                for line in body.splitlines():
                    if line.strip():
                        r, c, mv = map(int, line.split(","))
                        w[r][c] = mv
                B.backups = ([B.saved_crc] + B.backups)[:3]
                B.work = w
                B.saved_crc = B.crc()
                B.ver += 1
                self.send_response(200)
                self.end_headers()
                self.wfile.write(b"OK")
                return
        self.js({"error": "not found"}, 404)


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "http":
        port = int(sys.argv[2]) if len(sys.argv) > 2 else 8080
        print(f"Wi-Fi: 127.0.0.1:{port}", flush=True)
        ThreadingHTTPServer(("127.0.0.1", port), H).serve_forever()
    else:
        serial_main()
