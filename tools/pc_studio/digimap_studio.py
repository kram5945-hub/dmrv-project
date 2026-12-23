#!/usr/bin/env python3
"""Digifant MAP Studio — програма на ПК для плати Digifant MAP (macOS, також Linux/Windows).

Інтерфейс — сторінка ui/index.html у вікні (pywebview, якщо встановлено) або в браузері.
Цей файл — маленький локальний сервер на 127.0.0.1: зв'язок з платою кабелем (pyserial)
або по Wi-Fi (HTTP), потік кадрів у сторінку через Server-Sent Events.

Плату програма змінює лише командами протоколу і лише на дію користувача: онлайн-навчання (увімкнути /
вимкнути, маска «не змінювати», повернути попередню версію) і запис вибраної версії робочої карти (Wi-Fi, з
підтвердженням). Решта — читання. Протокол — firmware/README.md, «Програма на ПК»:
  Wi-Fi:  GET /pc/info, /pc/live, /pc/problems, /map.json?m=0|2, GET/POST /pc/learn, POST /map/work
  кабель: "pc info" -> "@I", "pc fast on" -> "@H" + "@S …" (або "pc on" -> "@L"), "pc map N" -> "@M",
          "pc problems" -> "@P", "pc learn [on|off|cells|reset|restore|mask HEX64]" -> "@N"

Запуск:  python3 digimap_studio.py            (вікно або браузер)
         python3 digimap_studio.py --no-window (лише сервер, адреса в консолі)
"""
from __future__ import annotations

import argparse
import ftplib
import json
import os
import queue
import re
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import learn  # noqa: E402  — карта з логів, налаштування, профіль VanKo

try:
    import serial  # pyserial
    import serial.tools.list_ports
except ImportError:  # програма працює і без pyserial: лише Wi-Fi і демо
    serial = None

APP_NAME = "Digifant MAP Studio"
APP_VERSION = "0.9.4"
BAUD = 921600              # SERIAL_BAUD у firmware/dmrv_logger/config.h
WIFI_POLL_S = 0.1          # як PC_INTERVAL_MS у прошивці
MAP_POLL_S = 2.0           # карта з плати — не частіше
PROBLEMS_POLL_S = 2.0      # перелік «Помилки й попередження» плати (PR #85: /pc/problems, pc problems → @P)
SILENCE_S = 3.0            # кабель: понад 3 с без даних — зв'язок втрачено, відновлюємо
WIFI_SILENCE_S = 5.0       # Wi-Fi: короткі провали радіо — норма, тож чекаємо довше перед відновленням
RETRY_MAX_S = 3.0          # між спробами під'єднатися — не довше (плата живиться від запалення і стартує не одразу)
DOCS_DIR = os.path.join(os.path.expanduser("~"), "Documents", "Digifant MAP")
UI_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "ui")
SETTINGS = learn.Settings(learn.app_data_dir())
STORE = learn.Store(DOCS_DIR, learn.app_data_dir())
LEARNER = learn.Learner(SETTINGS, STORE, lambda k, d: BUS.emit(k, d))
INFO_POLL_S = 30.0         # /pc/info повторно: CRC робочої карти і стан онлайн-навчання
LEARN_POLL_S = 5.0         # стан онлайн-навчання (з лічильниками комірок, якщо потрібні)


# ---------------------------------------------------------------------------
# Шина подій: кожен підписник (вкладка браузера) отримує свою чергу
# ---------------------------------------------------------------------------
class Bus:
    def __init__(self):
        self._subs: list[queue.Queue] = []
        self._lock = threading.Lock()
        self.last: dict[str, object] = {}   # останні info / state / map — новому підписнику одразу

    def subscribe(self) -> queue.Queue:
        q: queue.Queue = queue.Queue(maxsize=2000)
        with self._lock:
            self._subs.append(q)
            for kind in ("state", "info", "problems", "map0", "map2", "olearn"):
                if kind in self.last:
                    q.put((kind[:3] if kind.startswith("map") else kind, self.last[kind]))
        return q

    def unsubscribe(self, q: queue.Queue):
        with self._lock:
            if q in self._subs:
                self._subs.remove(q)

    def emit(self, kind: str, data):
        key = kind
        if kind == "map" and isinstance(data, dict):
            key = f"map{data.get('m', 0)}"
        if kind in ("state", "info", "map", "problems", "olearn"):
            self.last[key] = data
        with self._lock:
            subs = list(self._subs)
        for q in subs:
            try:
                q.put_nowait((kind, data))
            except queue.Full:   # сторінка не встигає — пропускаємо кадр, не блокуємо зв'язок
                pass


BUS = Bus()


def state(status: str, **kw):
    BUS.emit("state", {"status": status, **kw})


# ---------------------------------------------------------------------------
# Зв'язок з платою
# ---------------------------------------------------------------------------
class FatalLink(RuntimeError):
    """Помилка, яку повторні спроби не виправлять (немає pyserial, стара прошивка)."""


class Link(threading.Thread):
    """Зв'язок, що не здається: плата живиться від запалення, тож її може ще не бути або вона
    зникає й повертається. Поки користувач не натисне «Від'єднати», пробуємо знову й знову.
    Стани: connecting → waiting (ще жодного разу не було зв'язку) / online / reconnecting → offline."""
    kind = "?"

    def __init__(self, target: str):
        super().__init__(daemon=True)
        self.target = target
        self.stop_ev = threading.Event()
        self.maps_wanted: set[int] = set()
        self.frames = 0
        self.errors = 0
        self.ever_online = False
        self.reconnects = 0
        self.last_error = ""
        self.down_since: float | None = None
        self.down_total = 0.0

    def stop(self):
        self.stop_ev.set()

    # Команди онлайн-навчання (крок 4) — лише на дію користувача; відповідь приходить подією «olearn».
    def learn_cmd(self, on=None, mask=None, reset=False, restore=False, cells=False):
        raise NotImplementedError

    def human_error(self, e: Exception) -> str:
        t = str(e) or e.__class__.__name__
        if self.kind == "serial":
            if "could not open port" in t or "No such file" in t or "FileNotFoundError" in t:
                return "порт недоступний — плата вимкнена (запалення) або кабель від'єднано"
            if "readiness to read" in t or "device disconnected" in t or "Input/output error" in t:
                return "кабель від'єднано або плата вимкнулась"
            if "Resource busy" in t or "Access is denied" in t or "PermissionError" in t:
                return "порт зайнятий іншою програмою (Arduino IDE / Serial Monitor?)"
        return t

    def went_online(self, **kw):
        if self.down_since is not None:
            self.down_total += time.monotonic() - self.down_since
            self.down_since = None
            if self.ever_online:
                self.reconnects += 1
            else:
                self.down_total = 0.0      # очікування першого запуску плати — не обрив
        self.ever_online = True
        self.attempt = 0
        state("online", link=self.kind, target=self.target, reconnects=self.reconnects, **kw)

    def run(self):
        state("connecting", link=self.kind, target=self.target)
        self.attempt = 0
        while not self.stop_ev.is_set():
            try:
                self.loop()       # повертається лише після «Від'єднати»
                break
            except FatalLink as e:
                state("offline", link=self.kind, target=self.target, error=str(e))
                return
            except Exception as e:  # noqa: BLE001
                if self.stop_ev.is_set():
                    break
                self.last_error = self.human_error(e)
                if self.down_since is None:
                    self.down_since = time.monotonic()
                self.attempt += 1
                state("reconnecting" if self.ever_online else "waiting", link=self.kind, target=self.target,
                      error=self.last_error, attempt=self.attempt, reconnects=self.reconnects,
                      down_s=round(time.monotonic() - self.down_since, 1))
            self.stop_ev.wait(min(RETRY_MAX_S, 0.5 * self.attempt))
        state("offline", link=self.kind, target=self.target)

    def loop(self):
        raise NotImplementedError

    def got_live(self, d: dict):
        self.frames += 1
        d["_pc"] = round(time.time() * 1000)   # час ПК — для логу
        BUS.emit("live", d)


S_LINE = re.compile(rb"@S ([^\n@]*)\n")   # рядок швидкого потоку пишеться одним викликом — цілий


class SerialLink(Link):
    """Кабель. Спершу просимо «pc fast on» (PR #84: кожен запис циклу, ~200/с, рядки @S + шкали @H).
    Стара прошивка прийме це як «pc on» і шле @L 10/с — тоді працюємо з @L."""
    kind = "serial"

    def __init__(self, target: str):
        super().__init__(target)
        self.h: dict | None = None      # @H — шкали для перерахунку @S
        self.stream = ""                # "fast" | "live"
        self.batch: list = []
        self.last_flush = 0.0
        self.t_hi = 0                   # старші біти t_us (32-бітний лічильник плати)
        self.t_prev = None
        self.seq_prev = None
        self.lost = 0
        self.lam_v = None
        self.lam_at = -1e18
        self.problems_ok = None         # None — ще не відомо, True / False — прошивка вміє / не вміє
        self.prob_asked = 0
        self.cmds: queue.Queue = queue.Queue()
        self.learn_ok = None

    def learn_cmd(self, on=None, mask=None, reset=False, restore=False, cells=False):
        # Кабель: кожна дія — окрема команда «pc learn …», остання — стан (з комірками, якщо треба).
        if on is not None:
            self.cmds.put("pc learn " + ("on" if on else "off"))
        if mask is not None:
            self.cmds.put("pc learn mask " + mask)
        if reset:
            self.cmds.put("pc learn reset")
        if restore:
            self.cmds.put("pc learn restore")
        self.cmds.put("pc learn cells" if cells else "pc learn")
        return None

    def loop(self):
        if serial is None:
            raise FatalLink("не встановлено pyserial — кабель недоступний (pip3 install pyserial)")
        # Нова сесія: плата могла перезапуститись — лічильники записів і часу з нуля.
        self.stream, self.h, self.seq_prev, self.t_prev, self.batch = "", None, None, None, []
        s = serial.Serial()
        s.port = self.target
        s.baudrate = BAUD
        s.timeout = 0.05
        # ESP32 DevKit перезапускається, коли DTR і RTS різні. Обидві в одному стані до відкриття —
        # плата НЕ перезапускається і вихід G19 не зникає. Перший раз перевірити на столі.
        s.dtr = True
        s.rts = True
        s.open()
        try:
            s.reset_input_buffer()
            s.write(b"\npc info\n")
            buf = b""
            got_info = False
            t_open = last_rx = asked = time.monotonic()
            next_map = 0.0
            next_prob = 0.0
            next_info = time.monotonic() + INFO_POLL_S
            next_learn = 0.0
            map_rr = 0
            while not self.stop_ev.is_set():
                now = time.monotonic()
                while not self.cmds.empty():
                    s.write((self.cmds.get_nowait() + "\n").encode())
                if got_info and now >= next_info:
                    next_info = now + INFO_POLL_S
                    s.write(b"pc info\n")
                if got_info and now >= next_learn and self.learn_ok is not False:
                    next_learn = now + LEARN_POLL_S
                    s.write(b"pc learn cells\n" if LEARN_CELLS.is_set() else b"pc learn\n")
                if not got_info and now - asked > 2.0:
                    asked = now
                    s.write(b"pc info\n")
                if got_info and not self.stream and now - asked > 2.0:
                    # Немає ні @H, ні @L: прошивка без «pc fast» — просимо звичайний потік 10/с.
                    asked = now
                    s.write(b"pc on\n")
                if got_info and self.problems_ok is not False and now >= next_prob:
                    next_prob = now + PROBLEMS_POLL_S
                    self.prob_asked += 1
                    if self.prob_asked > 3 and self.problems_ok is None:
                        self.problems_ok = False          # стара прошивка мовчить на «pc problems»
                        BUS.emit("problems", {"supported": False})
                    else:
                        s.write(b"pc problems\n")
                if got_info and self.maps_wanted and now >= next_map:
                    want = sorted(self.maps_wanted)
                    m = want[map_rr % len(want)]
                    map_rr += 1
                    next_map = now + MAP_POLL_S / len(want)
                    s.write(f"pc map {m}\n".encode())
                chunk = s.read(16384)
                if chunk:
                    last_rx = now
                    buf += chunk
                    # Рядки @S можуть вклинитися посеред довгого @M (інша задача плати) — виймаємо їх першими.
                    if b"@S " in buf:
                        for m in S_LINE.finditer(buf):
                            self.fast_row(m.group(1))
                        buf = S_LINE.sub(b"", buf)
                    while b"\n" in buf:
                        raw, buf = buf.split(b"\n", 1)
                        if got_info is False and raw.startswith(b"@I "):
                            got_info = self.line(raw.decode("utf-8", "replace").strip())
                            if got_info:
                                s.write(b"pc fast on\n")
                                asked = now
                        else:
                            got_info |= self.line(raw.decode("utf-8", "replace").strip())
                    if len(buf) > 65536:
                        buf = b""
                        self.errors += 1
                elif now - last_rx > SILENCE_S + (3.0 if not got_info else 0.0):
                    raise RuntimeError("плата мовчить по кабелю (стара прошивка без команди «pc»?)"
                                       if not got_info else "понад 3 с без даних по кабелю")
                self.flush()
                if now - t_open > 8 and not got_info:
                    raise RuntimeError("плата не відповідає на «pc info» — потрібна прошивка з pc_link")
        finally:
            try:
                s.write(b"pc fast off\npc off\n")
                s.flush()
            except Exception:  # noqa: BLE001
                pass
            s.close()

    def line(self, line: str) -> bool:
        if not line:
            return False
        tag, _, body = line.partition(" ")
        try:
            if tag == "@L":
                if self.stream != "live":
                    self.stream = "live"
                    self.went_online(stream="live")
                self.got_live(json.loads(body))
            elif tag == "@H":
                self.h = json.loads(body)
                self.stream = "fast"
                self.went_online(stream="fast", period_ms=self.h.get("period_ms"))
            elif tag == "@M":
                d = json.loads(body)
                BUS.emit("map", d)
                WATCH.on_map(d)
            elif tag == "@N":
                self.learn_ok = True
                BUS.emit("olearn", {"supported": True, **json.loads(body)})
            elif tag == "@P":
                d = json.loads(body)
                self.problems_ok = True
                self.prob_asked = 0
                BUS.emit("problems", {"supported": True, "p": d.get("p", [])})
            elif tag == "@I":
                d = json.loads(body)
                BUS.emit("info", d)
                WATCH.on_info(d, self)
                if not self.stream:
                    self.went_online()
                return True
            elif line.startswith("#"):
                if "error: pc learn" in line:
                    self.learn_ok = False
                    BUS.emit("olearn", {"supported": False})
                BUS.emit("console", line)
        except ValueError:
            self.errors += 1
        return False

    def fast_row(self, raw: bytes):
        """@S seq,t_us,rpm_period_us,map_adc,ref_adc,lambda_adc,flags,mode,g19_mv → кадр як у /pc/live."""
        h = self.h
        if not h:
            return
        try:
            f = raw.decode("ascii").split(",")
            if len(f) != 9:
                raise ValueError
            seq, t_us, per = int(f[0]), int(f[1]), int(f[2])
            fl, mode, g19 = int(f[6]), int(f[7]), int(f[8])
            map_adc = int(f[3]) if f[3] else None
            ref_adc = int(f[4])
            lam_adc = int(f[5]) if f[5] else None
        except ValueError:
            self.errors += 1
            return
        if self.seq_prev is not None and seq > self.seq_prev + 1:
            self.lost += seq - self.seq_prev - 1
        self.seq_prev = seq
        if self.t_prev is not None and t_us < self.t_prev and self.t_prev - t_us > 1 << 31:
            self.t_hi += 1 << 32
        self.t_prev = t_us
        t_ms = (self.t_hi + t_us) / 1000.0
        k = h["ads_fsr_v"] / 32768.0
        byp = map_adc is None
        map_v = None if byp or fl & 1 else map_adc * k * h["map_div"]
        maf_v = None if fl & 2 else ref_adc * k * h["ref_div"]
        if lam_adc is not None and not fl & 32:
            self.lam_v = lam_adc * h["lam_fsr_v"] / 32768.0
            self.lam_at = t_ms
        lam_fresh = t_ms - self.lam_at < max(2000, 3 * h.get("lam_poll_ms", 100))
        run = not fl & 4
        rpm = 60e6 / (per * h["ppr"]) if run and per and h["ppr"] > 0 else 0.0
        kpa = h["kpa_est"][0] + h["kpa_est"][1] * map_v if map_v is not None else None
        r3 = lambda v: None if v is None else round(v, 4)  # noqa: E731
        self.batch.append({
            "t": round(t_ms, 3), "seq": seq, "rpm": round(rpm), "hz": round(1e6 / per, 2) if run and per else 0,
            "map": r3(map_v), "kpa": None if kpa is None else round(kpa, 2), "maf": r3(maf_v),
            "g19": g19 / 1000.0, "lam": r3(self.lam_v) if lam_fresh else None,
            # g19m як у @L: 3 — байпас, 4 — з робочої карти (прапорець 64), 1 — інакше (5 потік не розрізняє)
            "g19m": 3 if byp else 4 if fl & 64 else 1, "ol_frame": bool(fl & 128), "run": run, "byp": byp,
            "lamon": lam_fresh, "log": None, "file": None, "fl": fl, "mode": mode,
        })
        self.frames += 1

    def flush(self):
        now = time.monotonic()
        if self.batch and (now - self.last_flush > 0.05 or len(self.batch) > 400):
            pc = round(time.time() * 1000)
            for d in self.batch:
                d["_pc"] = pc
            BUS.emit("frames", self.batch)
            self.batch = []
            self.last_flush = now


class WifiLink(Link):
    kind = "wifi"

    def base(self) -> str:
        t = self.target.strip().rstrip("/")
        return t if t.startswith("http") else "http://" + t

    def get(self, path: str, timeout=1.5):
        with urllib.request.urlopen(self.base() + path, timeout=timeout) as r:
            return json.loads(r.read().decode("utf-8"))

    def post(self, path: str, form: dict | None = None, body: str | None = None, timeout=6):
        if body is not None:
            data, ctype = body.encode("utf-8"), "text/plain"
        else:
            data, ctype = urllib.parse.urlencode(form or {}).encode(), "application/x-www-form-urlencoded"
        req = urllib.request.Request(self.base() + path, data=data, headers={"Content-Type": ctype}, method="POST")
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.read().decode("utf-8", "replace")

    def learn_cmd(self, on=None, mask=None, reset=False, restore=False, cells=False):
        form = {}
        if on is not None:
            form["on"] = "1" if on else "0"
        if mask is not None:
            form["mask"] = mask
        if reset:
            form["reset"] = "1"
        if restore:
            form["restore"] = "1"
        if form:
            self.post("/pc/learn", form)
        d = self.get("/pc/learn" + ("?cells=1" if cells else ""), timeout=4)
        BUS.emit("olearn", {"supported": True, **d})
        return d

    def loop(self):
        try:
            info = self.get("/pc/info", timeout=4)
        except urllib.error.HTTPError as e:
            if e.code == 404:
                raise FatalLink("плата відповіла 404 — потрібна прошивка з pc_link") from e
            raise
        except Exception as e:  # noqa: BLE001
            raise RuntimeError(f"плата не відповідає за адресою {self.base()}") from e
        BUS.emit("info", info)
        WATCH.on_info(info, self)
        self.went_online()
        last_ok = time.monotonic()
        next_map = 0.0
        next_prob = 0.0
        next_info = time.monotonic() + INFO_POLL_S
        next_learn = 0.0
        problems_ok = None
        learn_ok = None
        map_rr = 0
        while not self.stop_ev.is_set():
            t0 = time.monotonic()
            try:
                self.got_live(self.get("/pc/live"))
                last_ok = t0
                if t0 >= next_info:
                    next_info = t0 + INFO_POLL_S
                    d = self.get("/pc/info", timeout=3)
                    BUS.emit("info", d)
                    WATCH.on_info(d, self)
                if learn_ok is not False and t0 >= next_learn:
                    next_learn = t0 + LEARN_POLL_S
                    try:
                        self.learn_cmd(cells=LEARN_CELLS.is_set())
                        learn_ok = True
                    except urllib.error.HTTPError as e:
                        if e.code == 404:
                            learn_ok = False
                            BUS.emit("olearn", {"supported": False})
                if problems_ok is not False and t0 >= next_prob:
                    next_prob = t0 + PROBLEMS_POLL_S
                    try:
                        d = self.get("/pc/problems", timeout=2)
                        problems_ok = True
                        BUS.emit("problems", {"supported": True, "p": d.get("p", [])})
                    except urllib.error.HTTPError as e:
                        if e.code == 404:
                            problems_ok = False
                            BUS.emit("problems", {"supported": False})
                if self.maps_wanted and t0 >= next_map:
                    want = sorted(self.maps_wanted)
                    m = want[map_rr % len(want)]
                    map_rr += 1
                    next_map = t0 + MAP_POLL_S / len(want)
                    # Робоча карта без 256 лічильників навчання, якщо вид «Онлайн» не відкрито (PR #115);
                    # стара прошивка аргумент learn ігнорує.
                    q = f"/map.json?m={m}" + ("&learn=0" if m == 2 and not LEARN_CELLS.is_set() else "")
                    d = self.get(q, timeout=3)
                    BUS.emit("map", d)
                    WATCH.on_map(d)
            except Exception:  # noqa: BLE001
                self.errors += 1
                if time.monotonic() - last_ok > WIFI_SILENCE_S:
                    raise RuntimeError(f"понад {WIFI_SILENCE_S:.0f} с без даних по Wi-Fi")
            dt = WIFI_POLL_S - (time.monotonic() - t0)
            if dt > 0:
                self.stop_ev.wait(dt)


LINK: Link | None = None
LINK_LOCK = threading.Lock()
MAPS_WANTED: set[int] = set()
LEARN_CELLS = threading.Event()   # сторінка показує вид «Онлайн» — просити лічильники комірок


class BoardWatch:
    """Крок 4, п. 3: якщо CRC робочої карти на платі змінилась (при кожному підключенні і при «Отримати
    логи з FTP»), зберегти її новою версією в maps/ з позначкою «онлайн». Без зміни CRC — нічого."""

    def __init__(self):
        self.lock = threading.Lock()
        self.pending_crc = None
        self.info: dict = {}
        self.learn: dict = {}

    def last_online_crc(self) -> str | None:
        for v in reversed(STORE.versions()):
            if v.get("source") == "online":
                return v.get("crc")
        return None

    def on_info(self, d: dict, link):
        self.info = d
        on = d.get("online_learn")
        if isinstance(on, bool):
            LEARNER.online_on = on
            SETTINGS.patch({"online": {"last_seen": on}})
        crc = str(d.get("work_crc") or "").upper()
        if crc and crc != "00000000" and crc != self.last_online_crc() and crc != self.pending_crc:
            with self.lock:
                self.pending_crc = crc
            MAPS_WANTED.add(2)        # отримати робочу карту; збережемо, щойно прийде

    def check(self):
        if LINK and self.info:
            self.on_info(self.info, LINK)

    def on_map(self, d: dict):
        if d.get("m") != 2 or not self.pending_crc:
            return
        with self.lock:
            crc, self.pending_crc = self.pending_crc, None
        mv = learn.empty_grid()
        for i, x in enumerate(d.get("c") or []):
            if x and x[1]:
                mv[i // 16][i % 16] = int(x[0])
        state = [["online" if v is not None else "empty" for v in row] for row in mv]
        lr = d.get("learn") or {}
        ver = STORE.save_version(mv, state, "online", SETTINGS.get(), note="робоча карта з плати",
                                 extra={"work_map_crc32": crc, "ram_crc": learn.work_crc(mv),
                                        "learn": {k: lr.get(k) for k in ("on", "updates", "limit", "order", "frames",
                                                                         "ver", "mask", "nvs_writes")},
                                        "learn_cells": lr.get("cells")})
        BUS.emit("learn_msg", {"kind": "info", "text": f"Робочу карту з плати збережено версією v{ver['version']:04d} "
                                                        f"(онлайн, CRC {crc})"})
        BUS.emit("versions", STORE.versions())


WATCH = BoardWatch()


def connect(kind: str, target: str):
    global LINK
    disconnect()
    BUS.last.pop("problems", None)
    with LINK_LOCK:
        LINK = SerialLink(target) if kind == "serial" else WifiLink(target)
        LINK.maps_wanted = MAPS_WANTED
        LINK.start()


def disconnect():
    global LINK
    with LINK_LOCK:
        link, LINK = LINK, None
    if link:
        link.stop()
        link.join(timeout=2)


# ---------------------------------------------------------------------------
# Журнали з NAS: плата відправляє закриті логи dmrv_*.csv по FTP (nas_upload.cpp). Програма читає
# ту саму папку напряму з NAS. Пароль не зберігається — лише в запиті.
# ---------------------------------------------------------------------------
def nas_open(cfg: dict) -> ftplib.FTP:
    saved = SETTINGS.get()["nas"]
    cfg = {**saved, **{k: v for k, v in cfg.items() if v not in (None, "")}}
    if not cfg.get("pass"):
        cfg["pass"] = SETTINGS.password(cfg.get("user", ""), cfg.get("host", ""))
    host = str(cfg.get("host") or "").strip()
    if not host:
        raise RuntimeError("не вказано адресу NAS")
    ftp = ftplib.FTP(timeout=12)
    ftp.encoding = "utf-8"
    try:
        ftp.connect(host, int(cfg.get("port") or 21))
        ftp.login(str(cfg.get("user") or "anonymous"), str(cfg.get("pass") or ""))
        ftp.set_pasv(True)
        d = str(cfg.get("dir") or "").strip()
        if d:
            ftp.cwd(d)   # як на платі: з «/» — від кореня FTP, без — від папки входу
    except Exception:
        try:
            ftp.close()
        except Exception:  # noqa: BLE001
            pass
        raise
    return ftp


def is_board_log(name: str) -> bool:
    return name.startswith("dmrv_") and name.endswith(".csv")


def nas_list(cfg: dict) -> list[dict]:
    ftp = nas_open(cfg)
    try:
        files = []
        try:
            for name, facts in ftp.mlsd(facts=["type", "size", "modify"]):
                if facts.get("type", "file") == "file" and is_board_log(name):
                    files.append({"name": name, "size": int(facts.get("size") or 0), "mtime": facts.get("modify", "")})
        except ftplib.error_perm:   # сервер без MLSD
            for name in ftp.nlst():
                name = os.path.basename(name)
                if not is_board_log(name):
                    continue
                size, mtime = 0, ""
                try:
                    size = ftp.size(name) or 0
                    mtime = ftp.voidcmd(f"MDTM {name}").split()[-1]
                except ftplib.all_errors:
                    pass
                files.append({"name": name, "size": size, "mtime": mtime})
        files.sort(key=lambda f: (f["mtime"], f["name"]), reverse=True)
        return files
    finally:
        try:
            ftp.quit()
        except ftplib.all_errors:
            ftp.close()


def nas_get(cfg: dict, names: list[str]) -> list[dict]:
    """Завантажує файли з NAS; копія — у «Документи/Digifant MAP/NAS» (той самий розмір — береться копія)."""
    cache = os.path.join(DOCS_DIR, "NAS")
    os.makedirs(cache, exist_ok=True)
    out = []
    ftp = nas_open(cfg)
    try:
        for name in names:
            name = os.path.basename(str(name))
            if not is_board_log(name):
                continue
            local = os.path.join(cache, name)
            size = None
            try:
                size = ftp.size(name)
            except ftplib.all_errors:
                pass
            if not (size and os.path.exists(local) and os.path.getsize(local) == size):
                part = local + ".part"
                with open(part, "wb") as f:
                    ftp.retrbinary(f"RETR {name}", f.write)
                os.replace(part, local)
            with open(local, "r", encoding="utf-8", errors="replace") as f:
                out.append({"name": name, "text": f.read(), "path": local})
        return out
    finally:
        try:
            ftp.quit()
        except ftplib.all_errors:
            ftp.close()


def board_nas_settings() -> dict:
    """Налаштування NAS з плати (лише Wi-Fi): /settings/export — без пароля."""
    link = LINK
    if not isinstance(link, WifiLink):
        raise RuntimeError("під’єднайте плату по Wi-Fi, щоб узяти налаштування NAS з неї")
    with urllib.request.urlopen(link.base() + "/settings/export", timeout=4) as r:
        j = json.loads(r.read().decode("utf-8"))
    n = j.get("nas") or {}
    return {"host": n.get("host", ""), "port": n.get("port", 21), "user": n.get("user", ""), "dir": n.get("dir", ""),
            "password_set": bool(n.get("password_set"))}


def list_ports():
    if serial is None:
        return []
    out = []
    for p in serial.tools.list_ports.comports():
        dev = p.device
        # macOS: /dev/tty.* блокує відкриття до DCD — беремо лише /dev/cu.*
        if sys.platform == "darwin" and dev.startswith("/dev/tty."):
            continue
        if "Bluetooth" in dev or "debug-console" in dev:
            continue
        out.append({"device": dev, "desc": p.description or "", "usb": bool(p.vid)})
    out.sort(key=lambda x: (not x["usb"], x["device"]))
    return out


# ---------------------------------------------------------------------------
# HTTP для сторінки
# ---------------------------------------------------------------------------
class Handler(BaseHTTPRequestHandler):
    server_version = "DigifantMAPStudio/" + APP_VERSION

    def log_message(self, *a):
        pass

    def send_json(self, obj, code=200):
        b = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def body_json(self):
        n = int(self.headers.get("Content-Length") or 0)
        return json.loads(self.rfile.read(n) or b"{}") if n else {}

    def local_only(self) -> bool:
        # Захист від сторонніх сайтів у браузері: приймаємо лише сторінку з цього ж сервера.
        origin = self.headers.get("Origin")
        host = self.headers.get("Host", "")
        if not host.startswith(("127.0.0.1:", "localhost:")):
            self.send_json({"error": "forbidden"}, 403)
            return False
        if origin and not origin.startswith(("http://127.0.0.1:", "http://localhost:")):
            self.send_json({"error": "forbidden"}, 403)
            return False
        return True

    def do_GET(self):
        if not self.local_only():
            return
        u = urlparse(self.path)
        if u.path in ("/", "/index.html"):
            return self.static("index.html", "text/html; charset=utf-8")
        if u.path == "/api/ports":
            return self.send_json({"ports": list_ports(), "serial": serial is not None})
        if u.path == "/api/about":
            return self.send_json({"name": APP_NAME, "version": APP_VERSION, "platform": sys.platform,
                                   "serial": serial is not None})
        if u.path == "/api/stats":
            link = LINK
            return self.send_json({"frames": link.frames if link else 0, "errors": link.errors if link else 0,
                                   "reconnects": link.reconnects if link else 0,
                                   "down_s": round(link.down_total + ((time.monotonic() - link.down_since)
                                                   if link and link.down_since else 0), 1) if link else 0,
                                   "lost": getattr(link, "lost", 0) if link else 0,
                                   "stream": getattr(link, "stream", "wifi") if link else ""})
        if u.path == "/api/settings":
            return self.send_json({**SETTINGS.get(), "has_password": SETTINGS.has_password()})
        try:
            r = api_get(u.path, parse_qs(u.query))
        except (ValueError, OSError) as e:
            return self.send_json({"error": str(e)}, 400)
        if r is not None:
            return self.send_json(r)
        if u.path == "/api/stream":
            return self.stream()
        self.send_json({"error": "not found"}, 404)

    def do_POST(self):
        if not self.local_only():
            return
        u = urlparse(self.path)
        try:
            body = self.body_json()
        except ValueError:
            return self.send_json({"error": "bad json"}, 400)
        if u.path == "/api/connect":
            kind = body.get("kind")
            target = str(body.get("target") or "").strip()
            if kind not in ("serial", "wifi") or not target:
                return self.send_json({"error": "kind і target обов'язкові"}, 400)
            connect(kind, target)
            return self.send_json({"ok": True})
        if u.path == "/api/disconnect":
            disconnect()
            state("offline")
            return self.send_json({"ok": True})
        if u.path in ("/api/nas/list", "/api/nas/get", "/api/nas/board"):
            try:
                if u.path == "/api/nas/list":
                    return self.send_json({"files": nas_list(body)})
                if u.path == "/api/nas/get":
                    return self.send_json({"files": nas_get(body, body.get("names") or [])})
                return self.send_json(board_nas_settings())
            except ftplib.error_perm as e:
                return self.send_json({"error": f"NAS відмовив: {e}"}, 502)
            except (OSError, EOFError, ftplib.Error, RuntimeError, ValueError) as e:
                return self.send_json({"error": str(e) or e.__class__.__name__}, 502)
        if u.path == "/api/settings":
            if not isinstance(body, dict):
                return self.send_json({"error": "bad settings"}, 400)
            return self.send_json({**SETTINGS.patch(body), "has_password": SETTINGS.has_password()})
        if u.path == "/api/save":
            return self.save_file(body)
        if u.path == "/api/maps":
            MAPS_WANTED.clear()
            MAPS_WANTED.update(int(m) for m in body.get("maps", []) if int(m) in (0, 2))
            if WATCH.pending_crc:
                MAPS_WANTED.add(2)
            if "learn_cells" in body:
                (LEARN_CELLS.set if body.get("learn_cells") else LEARN_CELLS.clear)()
            return self.send_json({"ok": True})
        try:
            r = api_post(u.path, body)
        except (learn.ProfileError, ValueError) as e:
            return self.send_json({"error": str(e)}, 400)
        except ftplib.error_perm as e:
            return self.send_json({"error": f"NAS відмовив: {e}"}, 502)
        except (OSError, EOFError, ftplib.Error, RuntimeError) as e:
            return self.send_json({"error": str(e) or e.__class__.__name__}, 502)
        if r is not None:
            return self.send_json(r)
        self.send_json({"error": "not found"}, 404)

    def save_file(self, body):
        # Файли зберігаються в «Документи/Digifant MAP» — так працює і у вікні, і в браузері.
        name = os.path.basename(str(body.get("name") or ""))
        content = body.get("content")
        if not name or not isinstance(content, str) or len(content) > 80_000_000:
            return self.send_json({"error": "bad file"}, 400)
        name = "".join(ch for ch in name if ch.isalnum() or ch in "._- ")[:120] or "digimap.txt"
        folder = DOCS_DIR
        os.makedirs(folder, exist_ok=True)
        path = os.path.join(folder, name)
        with open(path, "w", encoding="utf-8", newline="") as f:
            f.write(content)
        return self.send_json({"ok": True, "path": path})

    def static(self, name, ctype):
        path = os.path.join(UI_DIR, name)
        try:
            with open(path, "rb") as f:
                b = f.read()
        except OSError:
            return self.send_json({"error": "ui missing"}, 500)
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def stream(self):
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        q = BUS.subscribe()
        try:
            last_ping = time.monotonic()
            while True:
                try:
                    kind, data = q.get(timeout=1.0)
                    msg = f"event: {kind}\ndata: {json.dumps(data, ensure_ascii=False)}\n\n"
                    self.wfile.write(msg.encode("utf-8"))
                    self.wfile.flush()
                except queue.Empty:
                    pass
                if time.monotonic() - last_ping > 10:
                    last_ping = time.monotonic()
                    self.wfile.write(b": ping\n\n")
                    self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError, OSError):
            pass
        finally:
            BUS.unsubscribe(q)


def main():
    ap = argparse.ArgumentParser(description=APP_NAME)
    ap.add_argument("--port", type=int, default=0, help="порт локального сервера (0 — будь-який вільний)")
    ap.add_argument("--no-window", action="store_true", help="не відкривати вікно чи браузер")
    ap.add_argument("--browser", action="store_true", help="відкрити в браузері, навіть якщо є pywebview")
    args = ap.parse_args()

    srv = ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    srv.daemon_threads = True
    url = f"http://127.0.0.1:{srv.server_address[1]}/"
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    state("offline")
    print(f"{APP_NAME} {APP_VERSION}: {url}", flush=True)

    try:
        if args.no_window:
            while True:
                time.sleep(3600)
        webview = None
        if not args.browser:
            try:
                import webview  # pywebview — окреме вікно, як застосунок
            except ImportError:
                webview = None
        if webview:
            webview.create_window(APP_NAME, url, width=1360, height=880, min_size=(980, 640))
            try:   # private_mode=False — щоб чернетка й налаштування зберігалися між запусками
                webview.start(private_mode=False)
            except TypeError:   # старіші pywebview
                webview.start()
        else:
            webbrowser.open(url)
            print("Вікно браузера відкрито. Щоб закрити програму — Ctrl+C тут або закрийте це вікно.", flush=True)
            while True:
                time.sleep(3600)
    except KeyboardInterrupt:
        pass
    finally:
        disconnect()
        srv.shutdown()



# ---------------------------------------------------------------------------
# API карти з логів, версій, профілю VanKo, онлайн-навчання (кроки 3 і 4)
# ---------------------------------------------------------------------------
def draft_get() -> dict:
    d = LEARNER.draft()
    return {**d, "crc": learn.work_crc(d["mv"])}


def archive_rows() -> list:
    cfg = SETTINGS.get()
    out = []
    for r in STORE.rows():
        out.append({k: r[k] for k in ("name", "size", "state", "start_time", "fw", "crc", "rows", "review")} |
                   {"review_info": json.loads(r["review_info"]) if r.get("review_info") else None})
    return out


def api_get(path: str, q: dict):
    one = lambda k: (q.get(k) or [""])[0]  # noqa: E731
    if path == "/api/draft":
        return draft_get()
    if path == "/api/learn":
        return {**LEARNER.public(), "busy": LEARNER.busy()}
    if path == "/api/archive":
        return {"files": archive_rows(), "folder": STORE.logs}
    if path == "/api/archive/file":
        r = STORE.row(os.path.basename(one("name")))
        if not r:
            raise ValueError("немає такого логу в архіві")
        with open(r["path"], encoding="utf-8", errors="replace") as f:
            text = f.read()
        mk = LEARNER.marks_for(r["name"]) if r.get("review") in ("checked", "rejected") else None
        return {"name": r["name"], "text": text, "marks": mk["ranges"] if mk else [],
                "verdict": (mk["verdict"] if mk else "") or {"mismatch": "позначки не до цього файлу",
                                                             "unchecked": "не перевірено"}.get(r.get("review"), "")}
    if path == "/api/versions":
        return {"versions": STORE.versions(), "folder": STORE.maps}
    if path == "/api/versions/get":
        return STORE.load_version(one("file"))
    if path == "/api/ideal":
        return LEARNER.ideal or {}
    if path == "/api/board/learn":
        return BUS.last.get("olearn") or {}
    return None


def need_wifi() -> "WifiLink":
    link = LINK
    if not isinstance(link, WifiLink) or not link.ever_online:
        raise RuntimeError("записати карту на плату можна лише по Wi-Fi (домашня мережа плати): кабелем "
                           "прошивка карту не приймає")
    return link


def api_post(path: str, b: dict):
    if path == "/api/draft":
        mv, st = b.get("mv"), b.get("state")
        if not (isinstance(mv, list) and len(mv) == 16 and all(isinstance(r, list) and len(r) == 16 for r in mv)):
            raise ValueError("чернетка — 16 × 16")
        for row in mv:
            for v in row:
                if v is not None and not (isinstance(v, (int, float)) and 0 <= v <= 5000):
                    raise ValueError("значення чернетки поза 0–5000 мВ")
        d = LEARNER.draft()
        d["mv"] = [[None if v is None else int(round(v)) for v in row] for row in mv]
        if isinstance(st, list) and len(st) == 16:
            d["state"] = st
        if isinstance(b.get("mask"), list):
            d["mask"] = sorted({int(i) for i in b["mask"] if 0 <= int(i) < 256})
        STORE.save_draft(d)
        return draft_get()
    if path == "/api/learn/sync":
        pw = b.get("pass") or None
        LEARNER.start_sync(pw, parse_only=bool(b.get("parse_only")))
        WATCH.check()
        return {"ok": True}
    if path == "/api/learn/stop":
        LEARNER.stop()
        return {"ok": True}
    if path == "/api/nas/forget":
        SETTINGS.forget_password()
        return {"ok": True}
    if path == "/api/versions/restore":
        v = STORE.load_version(str(b.get("file")))
        d = LEARNER.draft()
        cfg = SETTINGS.get()
        STORE.save_version(d["mv"], d["state"], "draft", cfg, note="чернетка перед поверненням версії")
        d["mv"] = v["mv"]
        d["state"] = v.get("state") or [["manual" if x is not None else "empty" for x in r] for r in v["mv"]]
        STORE.save_draft(d)
        BUS.emit("versions", STORE.versions())
        return draft_get()
    if path == "/api/versions/save":
        d = LEARNER.draft()
        ver = STORE.save_version(d["mv"], d["state"], "manual", SETTINGS.get(), note=str(b.get("note") or "збережено вручну"))
        BUS.emit("versions", STORE.versions())
        return ver
    if path == "/api/profile/open":
        return profile_open(str(b.get("text") or ""), str(b.get("name") or ""))
    if path == "/api/profile/save":
        return profile_save(b)
    if path == "/api/ideal/to_draft":
        if not LEARNER.ideal or not LEARNER.ideal.get("mv"):
            raise RuntimeError("ідеальної карти ще немає — «Отримати логи з FTP» бере її з NAS")
        d = LEARNER.draft()
        STORE.save_version(d["mv"], d["state"], "draft", SETTINGS.get(), note="чернетка перед ідеальною картою")
        d["mv"] = [list(r) for r in LEARNER.ideal["mv"]]
        cells = LEARNER.ideal.get("cells") or learn.empty_grid()
        src = {"data": "learned", "computed": "computed", "floor": "computed", "vanko": "vanko", "vanko_raised": "vanko"}
        d["state"] = [[src.get((cells[r][c] or {}).get("source"), "manual") for c in range(16)] for r in range(16)]
        STORE.save_draft(d)
        return draft_get()
    if path == "/api/board_nas/to_draft":
        b = LEARNER.board or {}
        if not b.get("mv"):
            raise RuntimeError("карти з плати на NAS ще немає — «Отримати логи з FTP» бере її з review/board/")
        d = LEARNER.draft()
        STORE.save_version(d["mv"], d["state"], "draft", SETTINGS.get(), note="чернетка перед картою з плати")
        d["mv"] = [list(r) for r in b["mv"]]
        d["state"] = [["online" if v is not None else "empty" for v in r] for r in d["mv"]]
        STORE.save_draft(d)
        return draft_get()
    if path == "/api/board/learn":
        link = LINK
        if not link or not link.ever_online:
            raise RuntimeError("плата не під'єднана")
        mask = b.get("mask")
        if mask is not None and not re.fullmatch(r"[0-9A-Fa-f]{64}", str(mask)):
            raise ValueError("маска — 64 шістнадцяткові символи")
        d = link.learn_cmd(on=b.get("on"), mask=mask, reset=bool(b.get("reset")), restore=bool(b.get("restore")),
                           cells=bool(b.get("cells")))
        if b.get("restore"):
            WATCH.check()
        return d or {"ok": True}
    if path == "/api/board/write":
        link = need_wifi()
        if b.get("file"):
            mv = STORE.load_version(str(b["file"]))["mv"]
        else:
            mv = LEARNER.draft()["mv"]
        lines = [f"{r},{c},{int(mv[r][c])}" for r in range(16) for c in range(16) if mv[r][c] is not None]
        if not lines:
            raise ValueError("карта порожня")
        d = LEARNER.draft()
        STORE.save_version(d["mv"], d["state"], "draft", SETTINGS.get(), note="чернетка перед записом на плату")
        link.post("/map/work", body="\n".join(lines), timeout=10)
        info = link.get("/pc/info", timeout=4)
        BUS.emit("info", info)
        want = learn.work_crc(mv)
        got = str(info.get("work_crc") or "").upper()
        WATCH.on_info(info, link)
        return {"ok": got == want, "crc": got, "want": want, "cells": len(lines)}
    return None


def template_path() -> str:
    return os.path.join(learn.app_data_dir(), "vanko_template.json")


FLAGS_START = 384   # дві пускові функції Nano ввімкнені — рішення власника 23.12.2026 (review/README.md)


def load_template() -> tuple[dict, str]:
    tpl, note = _load_template()
    if (tpl.get("flags", 0) & FLAGS_START) != FLAGS_START:
        note += f"; flags {tpl.get('flags', 0)} → {tpl.get('flags', 0) | FLAGS_START} (пускові функції Nano ввімкнено)"
        tpl = {**tpl, "flags": tpl.get("flags", 0) | FLAGS_START}
    return tpl, note


def _load_template() -> tuple[dict, str]:
    """Шаблон для «Зберегти карту»: профіль-основа з NAS (review/base/ — з нього береться структура, рішення
    власника 21.12.2026), інакше останній відкритий профіль VanKo, інакше вбудований (offset +3, flags 384)."""
    for path, note in ((LEARNER.base_profile_path(), "шаблон — профіль-основа з NAS (review/base/{})"),
                       (template_path(), "шаблон — останній відкритий профіль VanKo")):
        if not path:
            continue
        try:
            with open(path, encoding="utf-8-sig") as f:
                return learn.profile_check(json.load(f)), note.format(os.path.basename(path))
        except (OSError, ValueError):
            continue
    return learn.base_profile(), "шаблону VanKo ще немає — вбудований профіль 3.2 (offset +3, flags 384, без ve2e)"


def profile_open(text: str, name: str) -> dict:
    text = text.lstrip("\ufeff")
    try:
        j = json.loads(text)
    except ValueError as e:
        raise ValueError("файл .json пошкоджений") from e
    if isinstance(j, dict) and j.get("format") == "DigifantMAP.Learned.1":
        mv = j.get("mv")
        if not (isinstance(mv, list) and len(mv) == 16):
            raise ValueError("у версії немає карти 16 × 16")
        return {"kind": "learned", "mv": mv, "state": j.get("state"), "name": name}
    p = learn.profile_check(j)
    os.makedirs(learn.app_data_dir(), exist_ok=True)
    with open(template_path(), "w", encoding="utf-8") as f:   # шаблон для «Зберегти карту»
        f.write(learn.profile_dump(p))
    vref = SETTINGS.get()["vanko"]["vref_mv"]
    return {"kind": "vanko", "mv": learn.profile_to_mv(p, vref), "name": name, "offset": p["offset"],
            "flags": p.get("flags"), "ve2e": "ve2e" in p}


def profile_save(b: dict) -> dict:
    cfg = SETTINGS.get()
    vref = cfg["vanko"]["vref_mv"]
    if b.get("file"):
        v = STORE.load_version(str(b["file"]))
        mv, num = v["mv"], v["version"]
    else:
        d = LEARNER.draft()
        mv, num = d["mv"], (STORE.versions()[-1]["version"] if STORE.versions() else 0)
    tpl, tpl_note = load_template()
    p, clipped, kept = learn.profile_from_mv(tpl, mv, vref)
    now = dt_now()
    fname = f"DigifantMAP_VanKo_v{num:04d}_{now:%Y-%m-%d-%H%M}.json"
    os.makedirs(DOCS_DIR, exist_ok=True)
    path = os.path.join(DOCS_DIR, fname)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(learn.profile_dump(p))
    # Прочитати назад і звірити кожну комірку з картою в межах ±2 мВ
    with open(path, encoding="utf-8") as f:
        back = learn.profile_to_mv(learn.profile_check(json.load(f)), vref)
    worst = 0
    for r in range(16):
        for c in range(16):
            if mv[r][c] is not None:
                lim = min(mv[r][c], 4050 * vref / 4096)
                worst = max(worst, abs(back[r][c] - lim))
    return {"path": path, "clipped": clipped, "kept": kept, "max_err_mv": round(worst, 1), "template": tpl_note,
            "ok": worst <= 2 + 1e-9 or clipped > 0}


def dt_now():
    import datetime as _dt  # noqa: PLC0415
    return _dt.datetime.now()


if __name__ == "__main__":
    main()
