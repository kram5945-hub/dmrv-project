#!/usr/bin/env python3
"""Імітатор плати для кабелю з швидким потоком (PR #84) — перевірка Digifant MAP Studio без машини.

  python3 sim_board_fast.py          — друкує шлях віртуального порту (лише Linux / macOS)

Команди як у прошивці: pc info → @I, pc fast on → @H + @S на кожен запис (200/с), pc on → @L (10/с),
pc map N → @M. Щоб перевірити розбір, @M навмисно пишеться шматками, між якими вклинюються рядки @S
(так буває і на платі: @S пише інша задача).
"""
import json
import math
import os
import pty
import random
import select
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "pc"))
try:
    from sim_board import info, map_json  # той самий формат @I / @M, що в імітаторі tools/pc
except ImportError:
    print("потрібен tools/pc/sim_board.py поруч")
    raise

FSR, DIV, LFSR, PPR = 4.096, 1.47, 2.048, 2.0
HEADER = {"fw": "0.2.0-beta+simfast", "period_ms": 5, "ads_fsr_v": FSR, "map_div": DIV, "ref_div": DIV,
          "ppr": PPR, "lam_fsr_v": LFSR, "lam_poll_ms": 100, "lam_rich_v": 0.45, "kpa_est": [13.0, 18.9],
          "fields": "seq,t_us,rpm_period_us,map_adc,ref_adc,lambda_adc,flags,mode,g19_mv"}


def main():
    master, slave = pty.openpty()
    print("порт:", os.ttyname(slave), flush=True)
    fast = live = False
    seq = 0
    t0 = time.monotonic()
    t = 0.0
    next_s = next_l = time.monotonic()
    inbuf = b""
    pending_m = []      # шматки @M, що чекають між рядками @S
    while True:
        r, _, _ = select.select([master], [], [], 0.002)
        if r:
            inbuf += os.read(master, 1024)
            while b"\n" in inbuf:
                line, inbuf = inbuf.split(b"\n", 1)
                cmd = line.decode(errors="replace").strip()
                if cmd == "pc info":
                    os.write(master, b"@I " + json.dumps(info()).encode() + b"\n")
                elif cmd in ("pc fast on", "pc fast"):
                    live = False
                    fast = True
                    os.write(master, b"@H " + json.dumps(HEADER).encode() + b"\n# pc fast on\n")
                elif cmd in ("pc fast off",):
                    fast = False
                elif cmd == "pc on":
                    fast, live = False, True
                elif cmd == "pc off":
                    live = False
                elif cmd == "pc problems":
                    # Як web::printProblemsJson: лише ASCII, кирилиця як \\uXXXX; пишемо шматками — між ними @S
                    probs = [{"l": "warn", "t": "Відкинуто 12 імпульсів RPM як завади (ближче 3800 мкс один до одного)."}]
                    if int(t) % 20 < 10:
                        probs.append({"l": "bad", "t": "NAS: немає відповіді від сервера (таймаут)."})
                    body = b"@P " + json.dumps({"p": probs}, ensure_ascii=True).encode() + b"\n"
                    pending_m += [body[i:i + 60] for i in range(0, len(body), 60)]
                elif cmd.startswith("pc map"):
                    body = b"@M " + json.dumps(map_json(int(cmd.split()[-1]))).encode() + b"\n"
                    pending_m += [body[i:i + 200] for i in range(0, len(body), 200)]
        now = time.monotonic()
        t = now - t0
        if fast:
            while next_s <= now:
                next_s += 0.005
                rpm = 900 + 2200 * max(0.0, math.sin(t / 4)) ** 3 + random.uniform(-15, 15)
                map_v = 1.6 + 2.6 * max(0.0, math.sin(t / 4)) ** 2 + random.uniform(-0.02, 0.02)
                maf = 1.3 + 0.7 * (map_v - 1.6) + random.uniform(-0.01, 0.01)
                per = int(60e6 / (rpm * PPR))
                lam = int((0.45 + 0.4 * math.sin(t * 2)) / LFSR * 32768) if seq % 20 == 0 else ""
                eng = 2
                if random.random() < 0.002:
                    seq += 3            # імітація втрати записів
                row = (f"@S {seq},{int(t * 1e6) & 0xFFFFFFFF},{per},{int(map_v / DIV / FSR * 32768)},"
                       f"{int(maf / DIV / FSR * 32768)},{lam},{eng << 6},0,350\n")
                seq += 1
                os.write(master, row.encode())
                if pending_m:
                    os.write(master, pending_m.pop(0))
        else:
            while pending_m:
                os.write(master, pending_m.pop(0))
        if live and now >= next_l:
            next_l = now + 0.1
            from sim_board import state
            os.write(master, b"@L " + json.dumps(state()[0]).encode() + b"\n")


if __name__ == "__main__":
    main()
