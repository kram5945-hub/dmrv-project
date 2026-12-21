#!/usr/bin/env python3
"""Digifant MAP Studio — програма на ПК для плати Digifant MAP (macOS, також Linux/Windows).

Інтерфейс — сторінка ui/index.html у вікні (pywebview, якщо встановлено) або в браузері.
Цей файл — маленький локальний сервер на 127.0.0.1: зв'язок з платою кабелем (pyserial)
або по Wi-Fi (HTTP), потік кадрів у сторінку через Server-Sent Events.

ЛИШЕ ЧИТАННЯ: програма нічого на платі не змінює. Протокол — firmware/dmrv_logger/pc_link.h:
  Wi-Fi:  GET /pc/info, /pc/live, /map.json?m=N
  кабель: "pc info" -> "@I {json}", "pc on" -> "@L {json}" кожні 100 мс, "pc map N" -> "@M {json}"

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
APP_VERSION = "0.6.1"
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
            for kind in ("state", "info", "problems", "map0", "map1", "map2"):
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
        if kind in ("state", "info", "map", "problems"):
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
            map_rr = 0
            while not self.stop_ev.is_set():
                now = time.monotonic()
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
                BUS.emit("map", json.loads(body))
            elif tag == "@P":
                d = json.loads(body)
                self.problems_ok = True
                self.prob_asked = 0
                BUS.emit("problems", {"supported": True, "p": d.get("p", [])})
            elif tag == "@I":
                BUS.emit("info", json.loads(body))
                if not self.stream:
                    self.went_online()
                return True
            elif line.startswith("#"):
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
            "g19m": 3 if byp else 1, "eng": (fl & 0xC0) >> 6, "run": run, "byp": byp,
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
        self.went_online()
        last_ok = time.monotonic()
        next_map = 0.0
        next_prob = 0.0
        problems_ok = None
        map_rr = 0
        while not self.stop_ev.is_set():
            t0 = time.monotonic()
            try:
                self.got_live(self.get("/pc/live"))
                last_ok = t0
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
                    BUS.emit("map", self.get(f"/map.json?m={m}", timeout=3))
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
            return self.send_json(SETTINGS.get())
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
            return self.send_json(SETTINGS.patch(body))
        if u.path == "/api/save":
            return self.save_file(body)
        if u.path == "/api/maps":
            MAPS_WANTED.clear()
            MAPS_WANTED.update(int(m) for m in body.get("maps", []) if int(m) in (0, 1, 2))
            return self.send_json({"ok": True})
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


if __name__ == "__main__":
    main()
