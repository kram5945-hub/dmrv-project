"""Digifant MAP Studio — архів логів і синхронізація з NAS (логи, позначки чату перевірки, ідеальна карта),
версії карти, профіль VanKo Flow.

Карту програма не вчить: це задача плати (онлайн-навчання) і чату ідеальної карти (рішення власника
22.12.2026). Програма показує, порівнює й переносить карти і веде їхні версії.

Лише стандартна бібліотека Python. Плату цей модуль не чіпає, NAS лише читає.

"""
from __future__ import annotations

import bisect
import csv
import datetime as dt
import ftplib
import hashlib
import io
import json
import math
import os
import re
import sqlite3
import struct
import threading
import time
import zlib

N = 16
RPM_AXIS = [0, 468, 702, 936, 1404, 1872, 2340, 2808, 3276, 3744, 4212, 4680, 5148, 5616, 6084, 7000]
VK_ADC = [0, 85, 170, 204, 255, 289, 340, 374, 425, 510, 595, 680, 765, 850, 935, 1020]
KPA_AXIS = [10.67 + a * 0.091146 for a in VK_ADC]          # як rowKpa() у прошивці (map16.cpp)
VANKO_K10 = [
    [100, 150, 90, 30, 40, 50, 60, 10, 10, 10, 100, 110, 120, 130, 140, 140],
    [100, 270, 295, 320, 330, 350, 350, 200, 100, 100, 100, 100, 100, 100, 100, 100],
    [100, 300, 335, 370, 500, 550, 650, 700, 800, 900, 1000, 1000, 1000, 1050, 1100, 1100],
    [100, 308, 355, 402, 560, 590, 830, 900, 1000, 1080, 1160, 1180, 1200, 1290, 1340, 1340],
    [100, 320, 385, 450, 650, 650, 1100, 1200, 1300, 1350, 1400, 1450, 1500, 1650, 1700, 1700],
    [100, 372, 421, 470, 690, 830, 1140, 1240, 1320, 1370, 1420, 1470, 1520, 1670, 1720, 1720],
    [100, 450, 475, 500, 750, 1100, 1200, 1300, 1350, 1400, 1450, 1500, 1550, 1700, 1750, 1750],
    [100, 470, 505, 540, 790, 1120, 1220, 1360, 1410, 1460, 1510, 1560, 1610, 1720, 1770, 1770],
    [100, 500, 550, 600, 850, 1150, 1250, 1450, 1500, 1550, 1600, 1650, 1700, 1750, 1800, 1800],
    [120, 650, 685, 720, 1050, 1250, 1350, 1500, 1550, 1600, 1650, 1700, 1750, 1800, 1850, 1850],
    [150, 800, 900, 1000, 1200, 1400, 1450, 1550, 1600, 1650, 1700, 1750, 1800, 1850, 1900, 1900],
    [150, 850, 1025, 1200, 1300, 1450, 1550, 1600, 1650, 1700, 1750, 1800, 1850, 1900, 1950, 1950],
    [200, 850, 1075, 1300, 1450, 1550, 1600, 1650, 1700, 1750, 1800, 1850, 1900, 1950, 2000, 2000],
    [200, 850, 1175, 1500, 1550, 1600, 1650, 1700, 1750, 1800, 1850, 1900, 1950, 2000, 2100, 2100],
    [200, 900, 1275, 1650, 1650, 1700, 1750, 1800, 1900, 1950, 2050, 2100, 2250, 2350, 2400, 2400],
    [200, 900, 1300, 1700, 1700, 1750, 1800, 1850, 1950, 2050, 2150, 2250, 2350, 2400, 2400, 2400],
]
VANKO_MV = [[(VANKO_K10[r][c] + 30) * 16 * 5000 // 40960 for c in range(N)] for r in range(N)]  # vankoMv()
CELL_MIN_MV, CELL_MAX_MV = 300, 4800
PARSE_VERSION = 3          # змінюється разом з правилами розбору — тоді внески логів перераховуються


DEFAULTS: dict = {
    "kpa_off": 10.67, "kpa_slope": 18.28,             # крок 1: шкала ДАД за замовчуванням (прошивка з 17.12)
    "nas": {"host": "", "port": 21, "user": "", "dir": "logs; .", "review_dir": "review"},   # логи плати — у logs/ (з 22.12.2026), старі — у домашній папці FTP
    "lambda": {"leak_fixed": "2026-12-20"},   # «Негерметичність випуску перед лямбдою усунено»: раніше лямбда недійсна
    "vanko": {"vref_mv": 5000, "save": "both", "joint_log": False},
    "online": {"last_seen": None, "diff_mv": 80},
}


def deep_merge(base: dict, over: dict) -> dict:
    out = dict(base)
    for k, v in (over or {}).items():
        if isinstance(v, dict) and isinstance(out.get(k), dict):
            out[k] = deep_merge(out[k], v)
        else:
            out[k] = v
    return out


def app_data_dir() -> str:
    if os.name == "nt":
        base = os.environ.get("APPDATA") or os.path.expanduser("~")
    elif os.uname().sysname == "Darwin":
        base = os.path.join(os.path.expanduser("~"), "Library", "Application Support")
    else:
        base = os.environ.get("XDG_CONFIG_HOME") or os.path.join(os.path.expanduser("~"), ".config")
    return os.path.join(base, "Digifant MAP Studio")


# ---------------------------------------------------------------------------
# Налаштування: settings.json, зберігаються після кожної зміни; пароль NAS — у сховищі паролів системи
# ---------------------------------------------------------------------------
class Settings:
    def __init__(self, folder: str):
        self.folder = folder
        self.path = os.path.join(folder, "settings.json")
        self.lock = threading.Lock()
        self.data: dict = {}
        try:
            with open(self.path, encoding="utf-8") as f:
                self.data = json.load(f)
        except (OSError, ValueError):
            self.data = {}
        self.migrate()

    def migrate(self):
        """22.12.2026: плата шле логи в logs/, старі лишились у попередній папці. Збережену папку логів
        без logs доповнюємо: «logs; <стара>» (порожня стара — домашня папка FTP, «.»)."""
        nas = self.data.get("nas")
        if not isinstance(nas, dict) or "dir" not in nas:
            return
        old = str(nas.get("dir") or "").strip()
        parts = [x.strip() for x in re.split(r"[;\n]", old) if x.strip()]
        if any(x.rstrip("/").split("/")[-1] == "logs" for x in parts):
            return
        base = parts[0].rstrip("/") if parts else ""
        new = [(base + "/logs") if base and base != "." else "logs"] + (parts or ["."])
        nas["dir"] = "; ".join(new)
        try:
            os.makedirs(self.folder, exist_ok=True)
            with open(self.path, "w", encoding="utf-8") as f:
                json.dump(self.data, f, ensure_ascii=False, indent=1)
        except OSError:
            pass

    def get(self) -> dict:
        with self.lock:
            return deep_merge(DEFAULTS, self.data)

    def patch(self, patch: dict) -> dict:
        patch = dict(patch or {})
        for k in ("pass", "password"):
            patch.pop(k, None)
        if isinstance(patch.get("nas"), dict):
            patch["nas"] = {k: v for k, v in patch["nas"].items() if k not in ("pass", "password")}
        with self.lock:
            self.data = deep_merge(self.data, patch)
            os.makedirs(self.folder, exist_ok=True)
            tmp = self.path + ".tmp"
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(self.data, f, ensure_ascii=False, indent=1)
            os.replace(tmp, self.path)
        return self.get()

    # --- пароль NAS ---
    KEY_SERVICE = "Digifant MAP Studio NAS"

    def _pw_file(self) -> str:
        return os.path.join(self.folder, "nas_password")

    def password(self, user: str, host: str) -> str:
        acct = f"{user}@{host}"
        try:
            import keyring  # noqa: PLC0415
            v = keyring.get_password(self.KEY_SERVICE, acct)
            if v is not None:
                return v
        except Exception:  # noqa: BLE001 — немає keyring або сховище недоступне
            pass
        try:
            with open(self._pw_file(), encoding="utf-8") as f:
                j = json.load(f)
            return j.get(acct, "")
        except (OSError, ValueError):
            return ""

    def save_password(self, user: str, host: str, pw: str) -> str:
        """Повертає, куди збережено: 'keyring' або 'file' (тоді — попередити)."""
        acct = f"{user}@{host}"
        try:
            import keyring  # noqa: PLC0415
            keyring.set_password(self.KEY_SERVICE, acct, pw)
            return "keyring"
        except Exception:  # noqa: BLE001
            pass
        os.makedirs(self.folder, exist_ok=True)
        path = self._pw_file()
        try:
            with open(path, encoding="utf-8") as f:
                j = json.load(f)
        except (OSError, ValueError):
            j = {}
        j[acct] = pw
        fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            json.dump(j, f)
        try:
            os.chmod(path, 0o600)
        except OSError:
            pass
        return "file"

    def forget_password(self):
        try:
            import keyring  # noqa: PLC0415
            n = self.get()["nas"]
            keyring.delete_password(self.KEY_SERVICE, f"{n.get('user')}@{n.get('host')}")
        except Exception:  # noqa: BLE001
            pass
        try:
            os.remove(self._pw_file())
        except OSError:
            pass

    def has_password(self) -> bool:
        n = self.get()["nas"]
        return bool(self.password(n.get("user", ""), n.get("host", "")))


# ---------------------------------------------------------------------------
# Сітка, крива, CRC
# ---------------------------------------------------------------------------






def work_crc(mv: list) -> str:
    """CRC-32 робочої карти так само, як плата (map16::workCrc, tools/work_map_crc.py)."""
    flat = [0xFFFF if v is None else int(round(v)) for row in mv for v in row]
    if all(x == 0xFFFF for x in flat):
        return "00000000"
    return "%08X" % (zlib.crc32(struct.pack("<256H", *flat)) & 0xFFFFFFFF)


def empty_grid(v=None):
    return [[v for _ in range(N)] for _ in range(N)]


# ---------------------------------------------------------------------------
# Профіль VanKo Flow (VanKo.Flow.34) — один файл карти для всіх пристроїв (рішення власника 21.12.2026)
# ---------------------------------------------------------------------------
class ProfileError(ValueError):
    pass


def profile_check(p: dict) -> dict:
    if not isinstance(p, dict) or p.get("format") != "VanKo.Flow.34":
        raise ProfileError("це не профіль VanKo Flow (format VanKo.Flow.34)")
    if p.get("rpmAxis") != RPM_AXIS or p.get("adcAxis") != VK_ADC:
        raise ProfileError("осі профілю (rpmAxis, adcAxis) не збігаються з сіткою плати — файл не відкрито")
    off = p.get("offset")
    if not isinstance(off, int) or isinstance(off, bool) or abs(off) > 30:
        raise ProfileError("поправка offset поза −30…+30")
    m = p.get("map")
    if not isinstance(m, list) or len(m) != N or any(not isinstance(r, list) or len(r) != N for r in m):
        raise ProfileError("карта в профілі не 16 × 16")
    for r in m:
        for k in r:
            if isinstance(k, bool) or not isinstance(k, (int, float)) or not 0 <= k <= 255:
                raise ProfileError("значення карти поза 0–255")
    return p


def profile_to_mv(p: dict, vref: float = 5000) -> list:
    """мВ = (K + offset) × 16 × V_оп / 4096, межі 0–4944 мВ (код ЦАП VanKo до 4050)."""
    off = p["offset"]
    top = 4050 * vref / 4096
    return [[round(min(top, max(0.0, (k + off) * 16 * vref / 4096))) for k in row] for row in p["map"]]


def k_of_mv(mv: float, off: int, vref: float = 5000) -> tuple[float, bool]:
    """K = мВ × 4096 / (16 × V_оп) − offset, крок 0,1; межі 0 ≤ K, K + offset ≤ 255. Повертає (K, обрізано)."""
    k = round(mv * 4096 / (16 * vref) - off, 1)
    hi = min(255.0, 255.0 - off)
    clipped = k < 0 or k > hi
    k = min(hi, max(0.0, k))
    return (int(k) if k == int(k) else k), clipped


def profile_from_mv(template: dict, mv: list, vref: float = 5000) -> tuple[dict, int, int]:
    """Замінює лише map; flags, offset і ve2e — з шаблону. Порожні комірки — з шаблону.
    Повертає (профіль, скільки обрізано, скільки взято з шаблону)."""
    p = json.loads(json.dumps(template))
    off = p["offset"]
    clipped = kept = 0
    for r in range(N):
        for c in range(N):
            v = mv[r][c]
            if v is None:
                kept += 1
                continue
            k, cl = k_of_mv(v, off, vref)
            clipped += cl
            p["map"][r][c] = k
    return p, clipped, kept


def profile_dump(p: dict) -> str:
    """UTF-8 без BOM, LF, відступ 2 пробіли, цілі без «.0» — як зберігає VanKo Flow (JSON.stringify(…, null, 2))."""
    def norm(x):
        if isinstance(x, float) and x == int(x) and abs(x) < 1e15:
            return int(x)
        if isinstance(x, list):
            return [norm(v) for v in x]
        if isinstance(x, dict):
            return {k: norm(v) for k, v in x.items()}
        return x
    return json.dumps(norm(p), ensure_ascii=False, indent=2)


def base_profile() -> dict:
    """Базовий профіль VanKo 3.2 (карта як у прошивці, offset +3) — коли шаблону VanKo ще немає.
    flags = 384: дві пускові функції Nano ввімкнені (рішення власника 23.12.2026, review/README.md)."""
    return {"format": "VanKo.Flow.34", "rpmAxis": list(RPM_AXIS), "adcAxis": list(VK_ADC), "flags": 384,
            "map": [[(k / 10 if k % 10 else k // 10) for k in row] for row in VANKO_K10], "offset": 3}


# ---------------------------------------------------------------------------
# Лог плати: заголовок, цілісність, кадри
# ---------------------------------------------------------------------------
NAME_TIME = re.compile(r"dmrv_(\d{4})-(\d\d)-(\d\d)_(\d\d)-(\d\d)-(\d\d)")


NAME_UP = re.compile(r"_up(\d{4})-(\d\d)-(\d\d)_(\d\d)-(\d\d)")


def name_time(name: str) -> dt.datetime | None:
    """Час із назви логу; для dmrv_notime_…_upРРРР-ММ-ДД_ГГ-ХХ — час відправки на NAS (приблизно)."""
    m = NAME_TIME.search(name)
    if not m:
        u = NAME_UP.search(name)
        if u:
            try:
                return dt.datetime(*map(int, u.groups()))
            except ValueError:
                return None
        return None
    try:
        return dt.datetime(*map(int, m.groups()))
    except ValueError:
        return None


def log_meta(text_head: str) -> dict:
    meta: dict = {}
    for line in text_head.splitlines():
        if not line.startswith("#"):
            continue
        m = re.search(r"#\s*fw=(\S+)", line)
        if m:
            meta["fw"] = m.group(1)
        m = re.search(r"work_map_crc32=([0-9A-Fa-f]{8})", line)
        if m:
            meta["crc"] = m.group(1).upper()
        m = re.search(r"map_kpa_est=([-\d.]+)\+([-\d.]+)\*U", line)
        if m:
            meta["kpa"] = [float(m.group(1)), float(m.group(2))]
        m = re.search(r"start_time=(\S+(?:\s\d\d:\d\d:\d\d)?)", line)
        if m:
            meta["start"] = m.group(1)
        m = re.search(r"mcp4725_vref_mv=(\d+)\s+g19_load_comp=([\d.]+)", line)
        if m:
            meta["vref"] = int(m.group(1))
            meta["g19_comp"] = float(m.group(2))
        m = re.search(r"online_learn=(\d)", line)
        if m:
            meta["online_learn"] = int(m.group(1))
        m = re.search(r"boot: #(\d+)", line)
        if m:
            meta["boot"] = int(m.group(1))
        if "file truncated: power lost" in line:
            meta["truncated"] = True
        m = re.search(r"END rows=(\d+)", line)
        if m:
            meta["end_rows"] = int(m.group(1))
    return meta


def log_integrity(path: str) -> tuple[str, dict]:
    """'whole' — «# END rows=N» і N рядків; 'truncated' — «file truncated: power lost» (береться);
    'incomplete' — без обох (не береться, наступного разу знову)."""
    head = []
    rows = 0
    end = None
    trunc = False
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            if line.startswith("#"):
                if len(head) < 60:
                    head.append(line)
                if "END rows=" in line:
                    m = re.search(r"END rows=(\d+)", line)
                    end = int(m.group(1)) if m else None
                if "file truncated: power lost" in line:
                    trunc = True
            elif line.strip():
                rows += 1
    meta = log_meta("".join(head))
    meta["rows"] = max(0, rows - 1)    # мінус заголовок таблиці
    if end is not None and end == meta["rows"]:
        return "whole", meta
    if trunc:
        return "truncated", meta
    return "incomplete", meta


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def read_marks(path: str) -> dict:
    """Файл позначок чату перевірки (marks_format=1)."""
    meta = {"ranges": []}
    with open(path, encoding="utf-8-sig", errors="replace") as f:
        lines = f.read().splitlines()
    head_seen = False
    for line in lines:
        if line.startswith("#"):
            m = re.match(r"#\s*(\w+)=(.*)", line)
            if m:
                meta[m.group(1)] = m.group(2).strip()
            continue
        if not line.strip():
            continue
        if not head_seen:
            head_seen = True
            continue
        parts = line.split(",", 3)
        if len(parts) < 3:
            continue
        try:
            a, b = float(parts[0]), float(parts[1])
        except ValueError:
            continue
        meta["ranges"].append([min(a, b), max(a, b), parts[2].strip(), parts[3].strip() if len(parts) > 3 else ""])
    meta["verdict"] = str(meta.get("verdict", "")).upper()
    return meta


def _f(s: str):
    if s is None:
        return None
    s = s.strip()
    if not s:
        return None
    try:
        return float(s)
    except ValueError:
        return None














# ---------------------------------------------------------------------------
# Навчена карта: підбір вузлів (найменші квадрати зі згладжуванням) і впевненість
# ---------------------------------------------------------------------------










# ---------------------------------------------------------------------------
# Сховище: архів логів, індекс, версії карти, чернетка
# ---------------------------------------------------------------------------
class Store:
    def __init__(self, docs: str, app_dir: str):
        self.docs = docs
        self.logs = os.path.join(docs, "logs")
        self.maps = os.path.join(docs, "maps")
        self.review = os.path.join(docs, "review")
        self.app_dir = app_dir
        os.makedirs(self.logs, exist_ok=True)
        os.makedirs(self.maps, exist_ok=True)
        self.db_path = os.path.join(self.logs, "index.sqlite")
        self.lock = threading.RLock()
        self.db = sqlite3.connect(self.db_path, check_same_thread=False)
        self.db.execute("""CREATE TABLE IF NOT EXISTS files(
            name TEXT PRIMARY KEY, path TEXT, size INTEGER, mtime TEXT, sha256 TEXT, state TEXT,
            start_time TEXT, fw TEXT, crc TEXT, rows INTEGER, parse_ver INTEGER DEFAULT 0, skip INTEGER DEFAULT 0,
            review TEXT DEFAULT 'unchecked', review_info TEXT, marks_sig TEXT, trip TEXT, added TEXT,
            report TEXT, contrib TEXT)""")
        self.db.commit()
        self.migrate_nas_cache()

    # --- архів ---
    def migrate_nas_cache(self):
        """Папку «NAS» (до 0.7.0 — копії логів з NAS) — в архів при першому запуску."""
        old = os.path.join(self.docs, "NAS")
        if not os.path.isdir(old):
            return
        for name in os.listdir(old):
            if name.endswith(".csv") and name.startswith("dmrv_"):
                self.add_local(os.path.join(old, name), move=True)
        try:
            if not os.listdir(old):
                os.rmdir(old)
        except OSError:
            pass

    def month_dir(self, name: str) -> str:
        t = name_time(name)
        d = os.path.join(self.logs, t.strftime("%Y-%m") if t else "notime")
        os.makedirs(d, exist_ok=True)
        return d

    def row(self, name: str) -> dict | None:
        with self.lock:
            cur = self.db.execute("SELECT * FROM files WHERE name=?", (name,))
            r = cur.fetchone()
            if not r:
                return None
            return dict(zip([d[0] for d in cur.description], r))

    def rows(self) -> list:
        with self.lock:
            cur = self.db.execute("SELECT name,path,size,mtime,sha256,state,start_time,fw,crc,rows,parse_ver,skip,"
                                  "review,review_info,trip,added,report FROM files ORDER BY name")
            keys = [d[0] for d in cur.description]
            return [dict(zip(keys, r)) for r in cur.fetchall()]

    def upsert(self, name: str, **kw):
        with self.lock:
            if self.row(name) is None:
                self.db.execute("INSERT INTO files(name, added) VALUES(?, ?)", (name, dt.datetime.now().isoformat(timespec="seconds")))
            if kw:
                sets = ",".join(f"{k}=?" for k in kw)
                self.db.execute(f"UPDATE files SET {sets} WHERE name=?", (*kw.values(), name))
            self.db.commit()

    def add_local(self, src: str, move: bool = False, nas_mtime: str = "") -> dict:
        name = os.path.basename(src)
        dst_dir = self.month_dir(name)
        dst = os.path.join(dst_dir, name)
        if os.path.abspath(src) != os.path.abspath(dst):
            if os.path.exists(dst) and os.path.getsize(dst) != os.path.getsize(src):
                base = name[:-4]
                k = 2
                while os.path.exists(os.path.join(dst_dir, f"{base}__{k}.csv")):
                    k += 1
                name = f"{base}__{k}.csv"
                dst = os.path.join(dst_dir, name)
            if move:
                os.replace(src, dst)
            else:
                with open(src, "rb") as a, open(dst + ".part", "wb") as b:
                    b.write(a.read())
                os.replace(dst + ".part", dst)
        state, meta = log_integrity(dst)
        self.upsert(name, path=dst, size=os.path.getsize(dst), mtime=nas_mtime, sha256=sha256_file(dst),
                    state=state, start_time=meta.get("start", ""), fw=meta.get("fw", ""), crc=meta.get("crc", ""),
                    rows=meta.get("rows", 0))
        return self.row(name)

    def scan_manual(self):
        """Логи, скопійовані в архів вручну (yyyy-mm/ або корінь logs/)."""
        known = {r["path"] for r in self.rows()}
        for root, _dirs, files in os.walk(self.logs):
            for f in files:
                p = os.path.join(root, f)
                if f.startswith("dmrv_") and f.endswith(".csv") and not f.endswith(".marks.csv") and p not in known:
                    self.add_local(p, move=os.path.dirname(p) == self.logs)

    # --- чернетка (одна карта на ПК) ---
    def draft_path(self):
        return os.path.join(self.maps, "draft.json")

    def load_draft(self) -> dict | None:
        try:
            with open(self.draft_path(), encoding="utf-8") as f:
                d = json.load(f)
            if len(d.get("mv", [])) == N:
                d.setdefault("state", [["manual" if v is not None else "empty" for v in row] for row in d["mv"]])
                d.setdefault("mask", [])
                return d
        except (OSError, ValueError):
            pass
        return None

    def save_draft(self, d: dict):
        tmp = self.draft_path() + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(d, f, ensure_ascii=False)
        os.replace(tmp, self.draft_path())

    # --- версії ---
    VER_RE = re.compile(r"digimap_map_v(\d{4,})_(\d{4}-\d\d-\d\d)_(\d{4})\.json$")

    def versions(self) -> list:
        out = []
        for f in sorted(os.listdir(self.maps)):
            m = self.VER_RE.match(f)
            if not m:
                continue
            try:
                with open(os.path.join(self.maps, f), encoding="utf-8") as fh:
                    j = json.load(fh)
            except (OSError, ValueError):
                continue
            out.append({"file": f, "version": int(m.group(1)), "created": j.get("created"), "source": j.get("source"),
                        "note": j.get("note", ""), "crc": j.get("work_map_crc32") or work_crc(j.get("mv", empty_grid())),
                        "cells": sum(1 for row in j.get("mv", []) for v in row if v is not None)})
        return out

    def load_version(self, fname: str) -> dict:
        if not self.VER_RE.match(os.path.basename(fname)):
            raise ValueError("невідомий файл версії")
        with open(os.path.join(self.maps, os.path.basename(fname)), encoding="utf-8") as f:
            return json.load(f)

    def save_version(self, mv: list, state: list, source: str, cfg: dict, cells=None, logs=None,
                     note: str = "", extra: dict | None = None) -> dict:
        with self.lock:
            vs = self.versions()
            num = (max((v["version"] for v in vs), default=0)) + 1
            now = dt.datetime.now()
            fname = f"digimap_map_v{num:04d}_{now:%Y-%m-%d_%H%M}.json"
            prev = vs[-1]["file"] if vs else None
            crc = work_crc(mv)
            j = {"format": "DigifantMAP.Learned.1", "version": num, "created": now.isoformat(timespec="seconds"),
                 "source": source, "note": note, "rpm_axis": RPM_AXIS, "kpa_axis": [round(k, 2) for k in KPA_AXIS],
                 "adc_axis": VK_ADC, "kpa_scale": [cfg["kpa_off"], cfg["kpa_slope"]], "mv": mv, "state": state,
                 "cells": cells,
                 "logs": logs or [], "prev": prev, "work_map_crc32": crc}
            if extra:
                j.update(extra)
            with open(os.path.join(self.maps, fname), "w", encoding="utf-8") as f:
                json.dump(j, f, ensure_ascii=False, indent=1)
            hist = os.path.join(self.maps, "history.csv")
            new = not os.path.exists(hist)
            prev_mv = None
            if prev:
                try:
                    prev_mv = self.load_version(prev).get("mv")
                except (OSError, ValueError):
                    prev_mv = None
            changed, biggest = 0, 0
            if prev_mv:
                for r in range(N):
                    for c in range(N):
                        a, b = prev_mv[r][c], mv[r][c]
                        if a != b:
                            changed += 1
                            if a is not None and b is not None:
                                biggest = max(biggest, abs(b - a))
            with open(hist, "a", encoding="utf-8", newline="") as f:
                w = csv.writer(f, lineterminator="\n")
                if new:
                    w.writerow(["version", "file", "created", "source", "work_map_crc32", "cells_learned",
                                "cells_computed", "cells_vanko", "changed", "max_change_mv", "logs", "note"])
                cnt = lambda s: sum(1 for row in state for v in row if v == s)  # noqa: E731
                w.writerow([num, fname, j["created"], source, crc, cnt("learned"), cnt("computed"), cnt("vanko"),
                            changed, biggest, len(logs or []), note.replace("\n", " ")])
            return {"file": fname, "version": num, "crc": crc}


# ---------------------------------------------------------------------------
# FTP: логи з NAS, позначки чату перевірки, ідеальна карта
# ---------------------------------------------------------------------------
def ftp_open(nas: dict, password: str) -> ftplib.FTP:
    host = str(nas.get("host") or "").strip()
    if not host:
        raise RuntimeError("не вказано адресу NAS")
    ftp = ftplib.FTP(timeout=15)
    ftp.encoding = "utf-8"
    try:
        ftp.connect(host, int(nas.get("port") or 21))
        ftp.login(str(nas.get("user") or "anonymous"), password or "")
        ftp.set_pasv(True)
    except Exception:
        try:
            ftp.close()
        except Exception:  # noqa: BLE001
            pass
        raise
    return ftp


def ftp_quit(ftp):
    try:
        ftp.quit()
    except ftplib.all_errors:
        try:
            ftp.close()
        except Exception:  # noqa: BLE001
            pass


def ftp_listdir(ftp: ftplib.FTP, path: str) -> list | None:
    """[(name, size, mtime)] або None, якщо папки немає."""
    home = ftp.pwd()
    try:
        if path:
            ftp.cwd(path)
    except ftplib.error_perm:
        return None
    out = []
    try:
        try:
            for name, facts in ftp.mlsd(facts=["type", "size", "modify"]):
                if facts.get("type", "file") == "file":
                    out.append((name, int(facts.get("size") or 0), facts.get("modify", "")))
        except ftplib.error_perm:
            ftp.voidcmd("TYPE I")
            for name in ftp.nlst():
                name = os.path.basename(name)
                size, mtime = 0, ""
                try:
                    size = ftp.size(name) or 0
                    mtime = ftp.voidcmd(f"MDTM {name}").split()[-1]
                except ftplib.all_errors:
                    pass
                out.append((name, size, mtime))
        return out
    finally:
        ftp.cwd(home)


def ftp_fetch(ftp: ftplib.FTP, folder: str, name: str, dst: str, size: int | None, progress=None, stop=None) -> int:
    """У .part з докачуванням (REST), якщо сервер приймає; розмір звіряється з SIZE."""
    home = ftp.pwd()
    part = dst + ".part"
    try:
        if folder:
            ftp.cwd(folder)
        ftp.voidcmd("TYPE I")
        if size is None:
            try:
                size = ftp.size(name)
            except ftplib.all_errors:
                size = None
        have = os.path.getsize(part) if os.path.exists(part) else 0
        if size is not None and have > size:
            have = 0
        mode = "ab" if have else "wb"
        with open(part, mode) as f:
            def cb(b):
                f.write(b)
                if progress:
                    progress(len(b))
                if stop is not None and stop.is_set():
                    raise InterruptedError("зупинено")
            try:
                ftp.retrbinary(f"RETR {name}", cb, rest=have or None)
            except ftplib.error_perm as e:
                if have and str(e).startswith(("500", "502", "504", "550")):   # REST не підтримується
                    f.seek(0)
                    f.truncate()
                    ftp.retrbinary(f"RETR {name}", cb)
                else:
                    raise
        got = os.path.getsize(part)
        if size is not None and got != size:
            raise RuntimeError(f"{name}: отримано {got} з {size} байт — докачаю наступного разу")
        os.replace(part, dst)
        return got
    finally:
        try:
            ftp.cwd(home)
        except ftplib.all_errors:
            pass


def review_dirs(nas: dict) -> list:
    """Де шукати папку перевірки: як задано (з «/» — від кореня), поруч із папкою логів, усередині неї."""
    rd = str(nas.get("review_dir") or "review").strip().rstrip("/") or "review"
    ld = re.split(r"[;\n]", str(nas.get("dir") or ""))[0].strip().rstrip("/")
    out = [rd]
    if not rd.startswith("/") and ld:
        parent = ld.rsplit("/", 1)[0] if "/" in ld else ""
        out += [(parent + "/" if parent else "") + rd, ld + "/" + rd]
    seen, res = set(), []
    for p in out:
        if p not in seen:
            seen.add(p)
            res.append(p)
    return res


IDEAL_RE = re.compile(r"ideal_map_v(\d+)_.*\.json$")
BOARD_RE = re.compile(r"board_(\d{4}-\d\d-\d\d_\d\d-\d\d-\d\d|notime)_([0-9A-Fa-f]{8})\.json$")


# ---------------------------------------------------------------------------
# Навчання з логів: синхронізація, розбір, навчена карта, самонавчання
# ---------------------------------------------------------------------------
class Learner:
    def __init__(self, settings: Settings, store: Store, emit):
        self.S = settings
        self.st = store
        self.emit = emit
        self.lock = threading.RLock()
        self.stop_ev = threading.Event()
        self.thread: threading.Thread | None = None
        self.ideal: dict | None = None
        self.online_on = False          # онлайн-навчання на платі (крок 4) — показуємо стан
        self.board: dict = {"files": []}
        self.load_ideal_local()
        self.load_board_local()

    # --- допоміжне ---
    def msg(self, kind: str, text: str):
        self.emit("learn_msg", {"kind": kind, "text": text})

    def busy(self) -> bool:
        return bool(self.thread and self.thread.is_alive())


    def draft(self) -> dict:
        d = self.st.load_draft()
        if d is None:
            d = {"mv": empty_grid(), "state": empty_grid("empty"), "mask": []}
        return d

    # --- синхронізація ---
    def start_sync(self, password: str | None = None, parse_only: bool = False):
        """Логи з NAS в архів, позначки чату перевірки, остання ідеальна карта. Нічого не розбирає й не вчить."""
        if self.busy():
            raise RuntimeError("синхронізація вже йде")
        self.stop_ev.clear()
        self.thread = threading.Thread(target=self._sync, args=(password, parse_only), daemon=True)
        self.thread.start()

    def stop(self):
        self.stop_ev.set()

    def _sync(self, password, parse_only):
        t0 = time.monotonic()
        cfg = self.S.get()
        nas = cfg["nas"]
        report = {"nas_total": 0, "new": 0, "downloaded": 0, "incomplete": 0, "marks": 0, "parsed": 0,
                  "errors": [], "not_taken": 0}
        try:
            if not parse_only:
                self.emit("learn_stage", {"stage": "connect", "text": f"З'єднання з NAS {nas.get('host')}…"})
                pw = password if password is not None else self.S.password(nas.get("user", ""), nas.get("host", ""))
                ftp = ftp_open(nas, pw)
                if password:
                    where = self.S.save_password(nas.get("user", ""), nas.get("host", ""), password)
                    if where == "file":
                        self.msg("warn", "Сховище паролів системи недоступне: пароль NAS збережено в окремому файлі "
                                         "з доступом лише для вас.")
                try:
                    self._download(ftp, nas, report)
                    self._fetch_review(ftp, nas, report)
                finally:
                    ftp_quit(ftp)
            self.st.scan_manual()
            self._attach_marks()
            self.emit("learn_map", self.public())
            line = (f"FTP: на NAS {report['nas_total']} логів, нових {report['new']}, завантажено {report['downloaded']}"
                    f", позначок {report['marks']}" + (f", неповних {report['incomplete']}" if report["incomplete"] else "")
                    + (f"; ідеальна карта {self.ideal['file']}" if self.ideal and self.ideal.get("file") else "")
                    + f" ({time.monotonic() - t0:.0f} с)")
            self.msg("info", line)
            self.emit("learn_done", {"report": report, "summary": line})
        except InterruptedError:
            self.emit("learn_done", {"report": report, "stopped": True, "summary": "Зупинено."})
        except ftplib.error_perm as e:
            self.emit("learn_done", {"report": report, "error": f"NAS відмовив: {e}"})
        except Exception as e:  # noqa: BLE001
            self.emit("learn_done", {"report": report, "error": str(e) or e.__class__.__name__})

    def _download(self, ftp, nas, report):
        # Кілька папок через «;» (наприклад «logs; .» — нові логи в logs/, старі в попередній папці).
        # Те саме ім'я в кількох папках береться з першої.
        folders = [x.strip() for x in re.split(r"[;\n]", str(nas.get("dir") or "")) if x.strip()] or [""]
        logs, seen, missing = [], set(), []
        for folder in folders:
            lst = ftp_listdir(ftp, "" if folder == "." else folder)
            if lst is None:
                missing.append(folder)
                continue
            for n, sz, m in lst:
                if n.startswith("dmrv_") and n.endswith(".csv") and not n.endswith(".marks.csv") and n not in seen:
                    seen.add(n)
                    logs.append((n, sz, m, "" if folder == "." else folder))
        if missing and len(missing) == len(folders):
            raise RuntimeError("на NAS немає папки логів «" + "», «".join(missing) + "»")
        for f in missing:
            self.msg("warn", f"На NAS немає папки логів «{f}» — пропущено.")
        report["nas_total"] = len(logs)
        known = {r["name"]: r for r in self.st.rows()}
        sizes: dict[str, set] = {}
        for r in known.values():
            sizes.setdefault(r["name"].split("__")[0].removesuffix(".csv"), set()).add(r["size"])
        todo = []
        for n, s, m, folder in logs:
            r = known.get(n)
            if r is None:
                todo.append((n, s, m, folder))
            elif r["state"] == "incomplete":
                todo.append((n, s, m, folder))           # неповний — пробуємо знову
            elif r["state"] in ("whole", "truncated") and s not in sizes.get(n.removesuffix(".csv"), set()):
                todo.append((n, s, m, folder))           # те саме ім'я, інший розмір → …__2.csv (один раз)
        report["new"] = len(todo)
        report["not_taken"] = sum(1 for x in logs if x[0] not in known)
        self.emit("learn_stage", {"stage": "list", "nas": len(logs), "new": len(todo),
                                  "text": f"На NAS {len(logs)} логів, нових {len(todo)}"})
        total = sum(x[1] for x in todo) or 1
        done = 0
        tmpdir = os.path.join(self.st.logs, ".incoming")
        os.makedirs(tmpdir, exist_ok=True)
        for i, (n, s, m, folder) in enumerate(sorted(todo)):
            if self.stop_ev.is_set():
                raise InterruptedError
            dst = os.path.join(tmpdir, n)

            def prog(b, _i=i, _n=n):
                nonlocal done
                done += b
                if done % (256 * 1024) < b:
                    self.emit("learn_stage", {"stage": "download", "i": _i + 1, "of": len(todo), "name": _n,
                                              "pct": round(100 * done / total, 1)})
            try:
                ftp_fetch(ftp, folder, n, dst, s or None, prog, self.stop_ev)
            except InterruptedError:
                raise
            except Exception as e:  # noqa: BLE001
                report["errors"].append(f"{n}: {e}")
                continue
            old = known.get(n)
            if old and old["state"] in ("whole", "truncated") and old["size"] != s:
                self.msg("warn", f"{n}: на NAS той самий файл з іншим розміром — збережено окремо (…__2.csv)")
            elif old:      # неповний: замінити
                try:
                    os.remove(old["path"])
                except OSError:
                    pass
                with self.st.lock:
                    self.st.db.execute("DELETE FROM files WHERE name=?", (n,))
                    self.st.db.commit()
            row = self.st.add_local(dst, move=True, nas_mtime=m)
            report["downloaded"] += 1
            if row["state"] == "incomplete":
                report["incomplete"] += 1

    def _fetch_review(self, ftp, nas, report):
        """Позначки (review/marks/) і остання ідеальна карта (review/maps/) — нові й змінені."""
        os.makedirs(self.st.review, exist_ok=True)
        marks_dir = os.path.join(self.st.review, "marks")
        os.makedirs(marks_dir, exist_ok=True)
        base = None
        for cand in review_dirs(nas):
            if ftp_listdir(ftp, cand) is not None:
                base = cand
                break
        if base is None:
            self.msg("warn", "На NAS не знайдено папки перевірки («" + "», «".join(review_dirs(nas)) +
                     "»): позначок немає, логи лишаються «не перевірено».")
            return
        sig_path = os.path.join(self.st.review, "remote.json")
        try:
            with open(sig_path, encoding="utf-8") as f:
                sigs = json.load(f)
        except (OSError, ValueError):
            sigs = {}
        lst = ftp_listdir(ftp, base + "/marks") or []
        for n, s, m in lst:
            if not n.endswith(".marks.csv") or self.stop_ev.is_set():
                continue
            key = "marks/" + n
            if sigs.get(key) == [s, m] and os.path.exists(os.path.join(marks_dir, n)):
                continue
            ftp_fetch(ftp, base + "/marks", n, os.path.join(marks_dir, n), s or None)
            sigs[key] = [s, m]
            report["marks"] += 1
        maps = ftp_listdir(ftp, base + "/maps") or []
        ideal = sorted(((int(IDEAL_RE.match(n).group(1)), n, s, m) for n, s, m in maps if IDEAL_RE.match(n)))
        if ideal:
            _v, n, s, m = ideal[-1]
            mdir = os.path.join(self.st.review, "maps")
            os.makedirs(mdir, exist_ok=True)
            if sigs.get("maps/" + n) != [s, m] or not os.path.exists(os.path.join(mdir, n)):
                ftp_fetch(ftp, base + "/maps", n, os.path.join(mdir, n), s or None)
                cells = n[:-5] + "_cells.csv"
                if any(x[0] == cells for x in maps):
                    ftp_fetch(ftp, base + "/maps", cells, os.path.join(mdir, cells), None)
                sigs["maps/" + n] = [s, m]
                self.msg("info", f"Ідеальна карта з NAS: {n}")
            self.load_ideal_local()
        # Карти, які плата надсилає сама (п. 15 завдань прошивки), і профіль-основа VanKo (review/base/)
        for sub, rx in (("board", BOARD_RE), ("base", re.compile(r".+\.json$"))):
            lst = ftp_listdir(ftp, base + "/" + sub) or []
            ldir = os.path.join(self.st.review, sub)
            os.makedirs(ldir, exist_ok=True)
            got = 0
            for n, sz, m in lst:
                if not rx.match(n) or self.stop_ev.is_set():
                    continue
                key = sub + "/" + n
                if sigs.get(key) == [sz, m] and os.path.exists(os.path.join(ldir, n)):
                    continue
                ftp_fetch(ftp, base + "/" + sub, n, os.path.join(ldir, n), sz or None)
                sigs[key] = [sz, m]
                got += 1
            if got and sub == "board":
                self.msg("info", f"Карт з плати на NAS нових: {got}")
        self.load_board_local()
        with open(sig_path, "w", encoding="utf-8") as f:
            json.dump(sigs, f)
        self.emit("learn_stage", {"stage": "review", "text": f"Позначок нових або змінених: {report['marks']}"})

    def _attach_marks(self):
        """Стан перевірки кожного логу за файлом позначок поруч (п. 13)."""
        marks_dir = os.path.join(self.st.review, "marks")
        for r in self.st.rows():
            base = r["name"].split("__")[0]
            base = base[:-4] if base.endswith(".csv") else base
            mp = os.path.join(marks_dir, base + ".marks.csv")
            if not os.path.exists(mp):
                if r["review"] != "unchecked":
                    self.st.upsert(r["name"], review="unchecked", review_info="", marks_sig="")
                continue
            st = os.stat(mp)
            sig = f"{st.st_size}:{int(st.st_mtime)}"
            try:
                mk = read_marks(mp)
            except OSError:
                continue
            if mk.get("log_sha256") and mk["log_sha256"].lower() != (r["sha256"] or "").lower():
                state = "mismatch"
            elif mk["verdict"] == "REJECT":
                state = "rejected"
            elif mk["verdict"] in ("OK", "PARTIAL"):
                state = "checked"
            else:
                state = "unchecked"
            info = json.dumps({"verdict": mk["verdict"], "ranges": len(mk["ranges"]), "rules": mk.get("rules", ""),
                               "reviewed_at": mk.get("reviewed_at", ""), "lambda": mk.get("lambda", ""),
                               "codes": sorted({x[2] for x in mk["ranges"]})}, ensure_ascii=False)
            if state != r["review"] or sig != (self.st.row(r["name"]) or {}).get("marks_sig"):
                if state == "mismatch" and r["review"] != "mismatch":
                    self.msg("warn", f"{r['name']}: позначки не до цього файлу (sha256 не збігається) — лог не береться")
                self.st.upsert(r["name"], review=state, review_info=info, marks_sig=sig, parse_ver=0)

    def marks_for(self, name: str) -> dict | None:
        base = name.split("__")[0]
        if base.endswith(".csv"):
            base = base[:-4]
        p = os.path.join(self.st.review, "marks", base + ".marks.csv")
        return read_marks(p) if os.path.exists(p) else None




    def public(self) -> dict:
        return {"online": self.online_on, "ideal": self.ideal, "board": self.board}

    # --- карти, які плата сама надсилає на NAS: review/board/board_<час>_<CRC>.json ---
    def load_board_local(self):
        bdir = os.path.join(self.st.review, "board")
        files = []
        if os.path.isdir(bdir):
            for n in os.listdir(bdir):
                m = BOARD_RE.match(n)
                if m:
                    files.append({"file": n, "time": m.group(1).replace("_", " "), "crc": m.group(2).upper()})
        files.sort(key=lambda x: (x["time"] != "notime", x["time"], x["file"]))
        self.board = {"files": files}
        if files:
            last = files[-1]
            try:
                with open(os.path.join(bdir, last["file"]), encoding="utf-8-sig") as f:
                    p = profile_check(json.load(f))
                self.board.update(last=last["file"], crc=last["crc"], mv=profile_to_mv(p, float((self.S.get().get("vanko") or {}).get("vref_mv") or 5000)))
            except (OSError, ValueError) as e:
                self.board.update(last=last["file"], error=str(e))

    def base_profile_path(self) -> str | None:
        """Найновіший профіль-основа VanKo з review/base/ (з нього береться структура файлу карти)."""
        bdir = os.path.join(self.st.review, "base")
        if not os.path.isdir(bdir):
            return None
        names = sorted(n for n in os.listdir(bdir) if n.lower().endswith(".json"))
        return os.path.join(bdir, names[-1]) if names else None



    # --- ідеальна карта чату перевірки (review/maps/ideal_map_v*.json + _cells.csv) ---
    def load_ideal_local(self):
        mdir = os.path.join(self.st.review, "maps")
        if not os.path.isdir(mdir):
            return
        files = sorted((int(IDEAL_RE.match(n).group(1)), n) for n in os.listdir(mdir) if IDEAL_RE.match(n))
        if not files:
            return
        n = files[-1][1]
        try:
            with open(os.path.join(mdir, n), encoding="utf-8-sig") as f:
                p = profile_check(json.load(f))
            mv = profile_to_mv(p, 5000)
            cells = empty_grid()
            cp = os.path.join(mdir, n[:-5] + "_cells.csv")
            if os.path.exists(cp):
                with open(cp, encoding="utf-8-sig") as f:
                    for row in csv.DictReader(f):
                        try:
                            r, c = int(row["row"]), int(row["col"])
                            cells[r][c] = {"source": row.get("source", ""), "snapshots": int(float(row.get("weight_snapshots") or 0)),
                                           "trips": int(float(row.get("trips") or 0)),
                                           "mv": int(float(row.get("mv") or 0))}
                            if row.get("mv"):
                                mv[r][c] = int(float(row["mv"]))
                        except (KeyError, ValueError):
                            continue
            self.ideal = {"file": n, "mv": mv, "cells": cells}
        except (OSError, ValueError) as e:
            self.ideal = {"file": n, "error": str(e)}

