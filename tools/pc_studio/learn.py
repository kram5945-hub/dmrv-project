"""Digifant MAP Studio — карта з логів: архів логів, синхронізація з NAS, розбір, підбір вузлів,
розраховані комірки, версії карти, профіль VanKo Flow.

Лише стандартна бібліотека Python. Плату цей модуль не чіпає, NAS лише читає.

Звідки правила: «Один перелік змін для чатів прошивки й програми» (крок 3, пп. 11–27) і доповнення
чату ідеальної карти від 21.12.2026 (хибні оберти, підбір вузлів, крива «кПа × об/хв → мВ»).
Усі пороги — пропозиції, їх видно й можна змінити в налаштуваннях програми.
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

# Крива «кПа × об/хв → мВ рідного ДМРВ» від чату ідеальної карти (20 поїздок, 18–21.12.2026);
# між точками — інтерполяція за логарифмом добутку. Поза 32 500–351 500 не виміряна.
CURVE_DEFAULT = [[32500, 961], [38900, 1243], [47200, 1535], [57600, 1788], [69600, 2038], [84500, 2288],
                 [103400, 2544], [124400, 2735], [150000, 2902], [181700, 3217], [222100, 3463],
                 [271800, 3846], [351500, 4217]]

DEFAULTS: dict = {
    "kpa_off": 10.67, "kpa_slope": 18.28,             # крок 1: шкала ДАД за замовчуванням (прошивка з 17.12)
    "nas": {"host": "", "port": 21, "user": "", "dir": "", "review_dir": "review"},
    "filters": {
        "rpm_min": 300, "rpm_settle_s": 3.0, "gap_ms": 200, "frame_s": 0.2,
        "steady_s": 0.5, "steady_map_v": 0.15, "steady_rpm_pct": 5.0,
        "dudt_v_s": 1.0, "dudt_hold_s": 1.0, "maf_lo": 0.30, "maf_hi": 4.80,
        "mad_k": 4.0, "mad_min": 20,
        # Хибні оберти (прошивка 20261217-1913, логи до 21.12.2026): кадр не брати, якщо оберти більші
        # за 1,2 × 40-й процентиль за ±0,5 с і різниця понад 200 об/хв (при обертах від 300).
        "rpm_false_k": 1.2, "rpm_false_min": 200, "rpm_false_win_s": 0.5,
    },
    "lambda": {
        "lag": [[800, 0.8], [1500, 0.5], [2500, 0.3], [4000, 0.2]],
        "lo": 0.30, "hi": 0.60, "switch_n": 10, "switch_s": 20, "win_s": 1.0,
        "kpa_max": 90, "overrun_rpm": 1300, "overrun_kpa": 30, "max_v": 1.10,
        "cut_rpm": 1500, "cut_kpa": 24, "cut_s": 1.0, "cut_target": 0.075, "offset_default": 0.10,
        "leak_fixed": "2026-12-20",       # «Негерметичність випуску перед лямбдою усунено»
    },
    "learn": {
        "only_checked": True, "cutoff": "", "auto_apply": True, "method": "fit", "smooth": 0.05,
        "high_s": 10.0, "high_visits": 3, "high_trips": 2, "high_sigma": 40.0,
        "mid_s": 3.0, "mid_visits": 2, "mid_sigma": 80.0, "mid_k": 0.5,
        "step_cap": 150, "order_tol": 50, "vanko_limit_on": False, "vanko_limit_mv": 400,
    },
    "computed": {"on": True, "reach": 3, "margin_pct": 3.0, "curve": CURVE_DEFAULT},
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
def axis_pos(axis: list, v: float) -> tuple[int, float]:
    """Нижній вузол і частка (0..1) для білінійної інтерполяції; поза сіткою — притиснуто до краю."""
    if v <= axis[0]:
        return 0, 0.0
    if v >= axis[-1]:
        return len(axis) - 2, 1.0
    i = bisect.bisect_right(axis, v) - 1
    return i, (v - axis[i]) / (axis[i + 1] - axis[i])


def nearest(axis: list, v: float) -> int:
    i, f = axis_pos(axis, v)
    return i + (1 if f > 0.5 else 0)


def curve_mv(curve: list, p: float) -> float | None:
    """кПа × об/хв → мВ рідного ДМРВ; None поза виміряним діапазоном."""
    if not curve or p < curve[0][0] or p > curve[-1][0]:
        return None
    for j in range(1, len(curve)):
        if p <= curve[j][0]:
            a, b = curve[j - 1], curve[j]
            t = (math.log(p) - math.log(a[0])) / (math.log(b[0]) - math.log(a[0]))
            return a[1] + (b[1] - a[1]) * t
    return float(curve[-1][1])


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
    """Базовий профіль VanKo 3.2 (карта як у прошивці, offset +3) — коли шаблону VanKo ще немає."""
    return {"format": "VanKo.Flow.34", "rpmAxis": list(RPM_AXIS), "adcAxis": list(VK_ADC), "flags": 0,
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


def read_frames(path: str) -> tuple[dict, list]:
    """Колонки читаються за назвою; старі (17 з engine_state) і нові (19–20) логи."""
    with open(path, encoding="utf-8", errors="replace") as f:
        text = f.read()
    lines = text.splitlines()
    i = 0
    head = []
    while i < len(lines) and (lines[i].startswith("#") or not lines[i].strip()):
        head.append(lines[i])
        i += 1
    meta = log_meta("\n".join(head + [l for l in lines[-3:] if l.startswith("#")]))
    if i >= len(lines):
        raise ValueError("немає заголовка таблиці")
    cols = [c.strip().lower() for c in lines[i].split(",")]
    ix = {c: j for j, c in enumerate(cols)}
    for need in ("timestamp_ms", "rpm", "map_voltage_v", "reference_voltage_v", "flags"):
        if need not in ix:
            raise ValueError(f"це не лог плати: немає колонки {need}")
    g = lambda row, k: row[ix[k]] if k in ix and ix[k] < len(row) else ""  # noqa: E731
    out = []
    for line in lines[i + 1:]:
        if not line or line.startswith("#"):
            continue
        row = line.split(",")
        t = _f(g(row, "timestamp_ms"))
        if t is None:
            continue
        fl = _f(g(row, "flags"))
        out.append((
            t, _f(g(row, "rpm")) or 0.0, _f(g(row, "map_voltage_v")), _f(g(row, "reference_voltage_v")),
            int(fl or 0), int(_f(g(row, "bypass")) or 0), _f(g(row, "lambda_v")), _f(g(row, "lambda_offset_mv")),
            int(_f(g(row, "ecu_src")) or 0) if "ecu_src" in ix else 0, _f(g(row, "g19_code")),
        ))
    meta["has_lambda"] = "lambda_v" in ix and any(r[6] is not None for r in out)
    meta["has_lamoff"] = "lambda_offset_mv" in ix and any(r[7] is not None for r in out)
    meta["has_ecu"] = "ecu_src" in ix
    return meta, out


T, RPM, MAP, MAF, FL, BYP, LAM, LOFF, ECU, G19 = range(10)


def percentile(vals: list, q: float) -> float:
    s = sorted(vals)
    if not s:
        return 0.0
    k = (len(s) - 1) * q
    lo = int(k)
    hi = min(lo + 1, len(s) - 1)
    return s[lo] + (s[hi] - s[lo]) * (k - lo)


def median(vals: list) -> float:
    return percentile(vals, 0.5)


def lam_lag(table: list, rpm: float) -> float:
    if rpm <= table[0][0]:
        return table[0][1]
    for j in range(1, len(table)):
        if rpm <= table[j][0]:
            a, b = table[j - 1], table[j]
            return a[1] + (b[1] - a[1]) * (rpm - a[0]) / (b[0] - a[0])
    return table[-1][1]


def parse_log(path: str, cfg: dict, marks: dict | None, log_date: dt.date | None) -> dict:
    """Розбір одного логу → внесок у карту і звіт з причинами відкидання (п. 13–15).
    Кадр = 0,2 с (медіани ДАД, ДМРВ, обертів), як онлайн-навчання на платі."""
    F, L = cfg["filters"], cfg["lambda"]
    meta, rows = read_frames(path)
    kpa_off, kpa_slope = meta.get("kpa") or (cfg["kpa_off"], cfg["kpa_slope"])
    curve = cfg["computed"]["curve"]
    reasons: dict[str, int] = {}

    def rej(k: str, n: int = 1):
        reasons[k] = reasons.get(k, 0) + n

    # --- лямбда: чи придатна і зсув (крок 3, п. 14) ---
    lam_valid = meta["has_lambda"]
    leak = L.get("leak_fixed") or ""
    if lam_valid and leak and log_date:
        try:
            if log_date < dt.date.fromisoformat(leak):
                lam_valid = False
                meta["lambda_note"] = "лямбда недійсна: підсмоктування (лог до " + leak + ")"
        except ValueError:
            pass
    lam_off = None
    if lam_valid and not meta["has_lamoff"]:
        # Зсув по поїздці: на відсічці медіана лямбди має бути cut_target.
        cut, run_start = [], None
        for r in rows:
            k = kpa_off + kpa_slope * r[MAP] if r[MAP] is not None else None
            if r[RPM] > L["cut_rpm"] and k is not None and k < L["cut_kpa"]:
                run_start = r[T] if run_start is None else run_start
                if r[T] - run_start >= L["cut_s"] * 1000 and r[LAM] is not None:
                    cut.append(r[LAM])
            else:
                run_start = None
        lam_off = (L["cut_target"] - median(cut)) if len(cut) >= 10 else L["offset_default"]
        lam_off = max(-0.25, min(0.25, lam_off))
        meta["lambda_offset_v"] = round(lam_off, 3)
        meta["lambda_offset_src"] = "відсічка" if len(cut) >= 10 else "типовий"
    elif lam_valid:
        vals = [r[LOFF] for r in rows if r[LOFF] is not None]
        meta["lambda_offset_v"] = round(median(vals) / 1000, 3) if vals else 0.0
        meta["lambda_offset_src"] = "плата"

    def lam_corr(r):
        if r[LAM] is None:
            return None
        if lam_off is not None:
            return r[LAM] + lam_off
        return r[LAM] + (r[LOFF] or 0) / 1000.0

    # --- позначки чату перевірки ---
    ranges = (marks or {}).get("ranges") or []

    def marked(t0, t1):
        for a, b, code, _c in ranges:
            if a <= t1 and t0 <= b:
                return code or "OTHER"
        return None

    # --- рядки → кадри 0,2 с ---
    frame_ms = F["frame_s"] * 1000
    frames = []        # (t_mid, rpm, map_v, maf_v, ecu, seg, nrows, online)
    seg = 0
    prev_t = None
    cur: list = []
    cur_t0 = None
    rpm_above_since = None
    online_rows = 0
    # Хибні оберти: 40-й процентиль за ±0,5 с, рахуємо по блоках 0,1 с
    win = F["rpm_false_win_s"] * 1000
    blocks: dict[int, list] = {}
    for r in rows:
        blocks.setdefault(int(r[T] // 100), []).append(r[RPM])
    p40_cache: dict[int, float] = {}

    def p40(t):
        b = int(t // 100)
        if b not in p40_cache:
            vals = []
            for k in range(b - int(win // 100), b + int(win // 100) + 1):
                vals.extend(blocks.get(k, ()))
            p40_cache[b] = percentile(vals, 0.40)
        return p40_cache[b]

    def close_frame():
        nonlocal cur, cur_t0
        if cur and len(cur) >= 3:
            ts = [x[T] for x in cur]
            frames.append((
                (ts[0] + ts[-1]) / 2, median([x[RPM] for x in cur]), median([x[MAP] for x in cur]),
                median([x[MAF] for x in cur]), max(x[ECU] for x in cur), seg, len(cur),
                any(x[FL] & 128 for x in cur), ts[0], ts[-1]))
        cur, cur_t0 = [], None

    for r in rows:
        t = r[T]
        if prev_t is not None and (t - prev_t > F["gap_ms"] or t < prev_t or r[FL] & 16):
            close_frame()
            seg += 1
            if r[RPM] >= F["rpm_min"]:      # двигун стоїть — плата пише раз на секунду, це не розрив
                rej("розрив або відкинуті записи — вікна заново")
        prev_t = t
        if r[FL] & 128:
            online_rows += 1
        if r[BYP]:
            rej("байпас")
            close_frame()
            rpm_above_since = None
            continue
        if r[FL] & 3:
            rej("помилка АЦП ДАД/ДМРВ")
            continue
        if r[MAP] is None or r[MAF] is None:
            rej("порожній ДАД або ДМРВ")
            continue
        if r[RPM] < F["rpm_min"]:
            rej("оберти нижче " + str(F["rpm_min"]))
            rpm_above_since = None
            close_frame()
            continue
        if rpm_above_since is None:
            rpm_above_since = t
        if t - rpm_above_since < F["rpm_settle_s"] * 1000:
            rej("перші " + str(F["rpm_settle_s"]).replace(".0", "") + " с після пуску")
            continue
        q = p40(t)
        if r[RPM] > F["rpm_false_k"] * q and r[RPM] - q > F["rpm_false_min"]:
            rej("хибні оберти (стрибок угору)")
            continue
        if cur_t0 is None:
            cur_t0 = t
        if t - cur_t0 >= frame_ms:
            close_frame()
            cur_t0 = t
        cur.append(r)
    close_frame()

    # --- кадри: сталий режим, різка зміна ДАД, межі ДМРВ, позначки ---
    accepted = []
    n = len(frames)
    hold_until = -1e18
    steady_ms = F["steady_s"] * 1000
    lo = 0
    for i, fr in enumerate(frames):
        t, rpm, mv, maf, ecu, sg = fr[0], fr[1], fr[2], fr[3], fr[4], fr[5]
        if i and frames[i - 1][5] == sg:
            dtt = (t - frames[i - 1][0]) / 1000
            if dtt > 0 and abs(mv - frames[i - 1][2]) / dtt > F["dudt_v_s"]:
                hold_until = t + F["dudt_hold_s"] * 1000
        if t < hold_until:
            rej("різка зміна ДАД", fr[6])
            continue
        while frames[lo][0] < t - steady_ms or frames[lo][5] != sg:
            lo += 1
        hi = i
        while hi + 1 < n and frames[hi + 1][5] == sg and frames[hi + 1][0] <= t + steady_ms:
            hi += 1
        mvs = [frames[k][2] for k in range(lo, hi + 1)]
        rps = [frames[k][1] for k in range(lo, hi + 1)]
        if hi - lo < 2 or max(mvs) - min(mvs) >= F["steady_map_v"] or \
                (max(rps) - min(rps)) > F["steady_rpm_pct"] / 100 * max(1.0, median(rps)):
            rej("не сталий режим", fr[6])
            continue
        if not F["maf_lo"] <= maf <= F["maf_hi"]:
            rej("ДМРВ поза %.2f–%.2f В" % (F["maf_lo"], F["maf_hi"]), fr[6])
            continue
        code = marked(fr[8], fr[9])
        if code:
            rej("позначено перевіркою: " + code, fr[6])
            continue
        accepted.append(fr)

    # --- лямбда-фільтр (лише ecu_src = 1, коли лямбда перемикається) ---
    lam_rows = [(r[T], lam_corr(r), r[FL]) for r in rows if r[LAM] is not None] if lam_valid else []
    lam_t = [x[0] for x in lam_rows]
    crossings = []      # моменти перетину порогів 0,30 / 0,60
    state = None
    for t, v, _fl in lam_rows:
        if v is None:
            continue
        s = "hi" if v >= L["hi"] else "lo" if v <= L["lo"] else None
        if s and s != state:
            if state is not None:
                crossings.append(t)
            state = s
    lam_stats = {"ecu1": 0, "ecu3": 0, "checked": 0, "rejected": 0}
    out = []
    for fr in accepted:
        t, rpm, mv, maf, ecu = fr[0], fr[1], fr[2], fr[3], fr[4]
        kpa = kpa_off + kpa_slope * mv
        rich = None
        if lam_valid and lam_rows:
            if ecu == 3:
                lam_stats["ecu3"] += 1
            else:
                lam_stats["ecu1"] += 1
                lag = lam_lag(L["lag"], rpm) * 1000
                a = bisect.bisect_left(lam_t, t + lag - L["win_s"] * 1000)
                b = bisect.bisect_right(lam_t, t + lag + L["win_s"] * 1000)
                vals = [lam_rows[k][1] for k in range(a, b) if lam_rows[k][1] is not None]
                k0 = bisect.bisect_left(crossings, t - L["switch_s"] * 1000)
                k1 = bisect.bisect_right(crossings, t)
                switching = k1 - k0 >= L["switch_n"]
                bad_lam = any(not 0 < v <= L["max_v"] for v in vals) or \
                    any(lam_rows[k][2] & 32 for k in range(a, b))
                skip = (not switching or kpa > L["kpa_max"] or
                        (rpm > L["overrun_rpm"] and kpa < L["overrun_kpa"]) or bad_lam or not vals)
                if vals:
                    rich = sum(1 for v in vals if v >= L["hi"]) / len(vals)
                if not skip:
                    lam_stats["checked"] += 1
                    if not (max(vals) >= L["hi"] and min(vals) <= L["lo"]):
                        lam_stats["rejected"] += 1
                        rej("лямбда стійко " + ("багата" if min(vals) > L["lo"] else "бідна"), fr[6])
                        continue
        out.append((t, rpm, kpa, maf * 1000, rich, fr[7], fr[6]))

    # --- викиди: > 4 × MAD від медіани найближчої комірки у файлі ---
    # Відхилення рахуємо від кривої «кПа × об/хв → мВ», щоб положення кадру всередині комірки не
    # вважалося викидом; поза кривою — від самої напруги.
    by_cell: dict[int, list] = {}
    dev = []
    for k, x in enumerate(out):
        by_cell.setdefault(nearest(KPA_AXIS, x[2]) * N + nearest(RPM_AXIS, x[1]), []).append(k)
        cm = curve_mv(curve, x[2] * x[1])
        dev.append(x[3] - cm if cm is not None else x[3])
    drop = set()
    for ks in by_cell.values():
        if len(ks) < F["mad_min"]:
            continue
        vals = [dev[k] for k in ks]
        med = median(vals)
        mad = median([abs(v - med) for v in vals]) or 1.0
        for k in ks:
            if abs(dev[k] - med) > F["mad_k"] * mad * 1.4826:
                drop.add(k)
    for k in sorted(drop):
        rej("викид у комірці (> %g × MAD)" % F["mad_k"], out[k][6])
    out = [x for k, x in enumerate(out) if k not in drop]

    # --- накопичення: 4 вузли з білінійними вагами; Σ для підбору вузлів (найменші квадрати) ---
    dt_s = F["frame_s"]
    node: dict[int, list] = {}      # i -> [Σw·dt, Σw·U·dt, Σw·U²·dt, min, max, Σw·e·dt, Σw·e²·dt, Σw·rich, Σw(rich), visits, last_t, ΣU·dt(online)]
    gram: dict[str, float] = {}     # "i,j" (i ≤ j) -> Σ w_i w_j dt
    rhs: dict[int, float] = {}      # i -> Σ w_i U dt
    for t, rpm, kpa, u, rich, online, _nr in out:
        r0, fr = axis_pos(KPA_AXIS, kpa)
        c0, fc = axis_pos(RPM_AXIS, rpm)
        ws = ((r0 * N + c0, (1 - fr) * (1 - fc)), (r0 * N + c0 + 1, (1 - fr) * fc),
              ((r0 + 1) * N + c0, fr * (1 - fc)), ((r0 + 1) * N + c0 + 1, fr * fc))
        cm = curve_mv(curve, kpa * rpm)
        e = u - cm if cm is not None else None
        for i, w in ws:
            if w <= 1e-6:
                continue
            p = node.get(i)
            if p is None:
                p = node[i] = [0.0, 0.0, 0.0, u, u, 0.0, 0.0, 0.0, 0.0, 0, -1e18, 0.0]
            wd = w * dt_s
            p[0] += wd
            p[1] += wd * u
            p[2] += wd * u * u
            p[3] = min(p[3], u)
            p[4] = max(p[4], u)
            if e is not None:
                p[5] += wd * e
                p[6] += wd * e * e
            if rich is not None:
                p[7] += w * rich
                p[8] += w
            if w >= 0.25 and t - p[10] > 10000:
                p[9] += 1
            if w >= 0.25:
                p[10] = t
            rhs[i] = rhs.get(i, 0.0) + wd * u
        for a, wa in ws:
            if wa <= 1e-6:
                continue
            for b, wb in ws:
                if wb <= 1e-6 or b < a:
                    continue
                key = f"{a},{b}"
                gram[key] = gram.get(key, 0.0) + wa * wb * dt_s
    for p in node.values():
        p[10] = 0
    total_rows = len(rows)
    return {
        "meta": {k: v for k, v in meta.items() if k not in ("has_lamoff",)},
        "rows": total_rows, "frames": len(frames), "accepted": len(out),
        "accepted_s": round(len(out) * dt_s, 1), "reasons": reasons, "lambda": lam_stats,
        "lambda_valid": lam_valid, "online_rows": online_rows,
        "node": {str(k): [round(x, 4) for x in v] for k, v in node.items()},
        "gram": {k: round(v, 5) for k, v in gram.items()}, "rhs": {str(k): round(v, 3) for k, v in rhs.items()},
        "kpa_scale": [kpa_off, kpa_slope],
    }


# ---------------------------------------------------------------------------
# Навчена карта: підбір вузлів (найменші квадрати зі згладжуванням) і впевненість
# ---------------------------------------------------------------------------
def solve_cg(apply, b: list, x0: list, iters: int = 400, tol: float = 1e-9) -> list:
    x = list(x0)
    ax = apply(x)
    r = [bi - ai for bi, ai in zip(b, ax)]
    p = list(r)
    rr = sum(v * v for v in r)
    b2 = sum(v * v for v in b) or 1.0
    for _ in range(iters):
        if rr / b2 < tol:
            break
        ap = apply(p)
        pap = sum(a * c for a, c in zip(p, ap))
        if pap <= 0:
            break
        al = rr / pap
        x = [xi + al * pi for xi, pi in zip(x, p)]
        r = [ri - al * api for ri, api in zip(r, ap)]
        rr2 = sum(v * v for v in r)
        p = [ri + rr2 / rr * pi for ri, pi in zip(r, p)]
        rr = rr2
    return x


def learned_map(contribs: list, prior: list, cfg: dict) -> dict:
    """Сума внесків логів → значення вузлів. Плата і VanKo змішують 4 сусідні вузли, тож вузли
    підбираються так, щоб ця суміш збігалась з рідним ДМРВ (найменші квадрати зі згладжуванням),
    а не беруть просте середнє (доповнення чату ідеальної карти, 21.12.2026)."""
    LC = cfg["learn"]
    G = [dict() for _ in range(N * N)]
    h = [0.0] * (N * N)
    node = [[0.0, 0.0, 0.0, 1e9, -1e9, 0.0, 0.0, 0.0, 0.0, 0] for _ in range(N * N)]
    trips = [set() for _ in range(N * N)]
    for c in contribs:
        for k, v in c["gram"].items():
            a, b = map(int, k.split(","))
            G[a][b] = G[a].get(b, 0.0) + v
            if a != b:
                G[b][a] = G[b].get(a, 0.0) + v
        for k, v in c["rhs"].items():
            h[int(k)] += v
        for k, v in c["node"].items():
            i = int(k)
            p = node[i]
            for j in (0, 1, 2, 5, 6, 7, 8):
                p[j] += v[j]
            p[3] = min(p[3], v[3])
            p[4] = max(p[4], v[4])
            p[9] += v[9]
            if v[0] > 0.05:
                trips[i].add(c.get("trip", c.get("name")))
    lam = float(LC.get("smooth", 0.05))
    mu = 1e-3
    pri = [(prior[i // N][i % N] if prior[i // N][i % N] is not None else VANKO_MV[i // N][i % N]) for i in range(N * N)]

    def neigh(i):
        r, c = divmod(i, N)
        return r, c

    # Згладжування: другі різниці вздовж рядка і стовпця (індекси сітки)
    triples = []
    for r in range(N):
        for c in range(1, N - 1):
            triples.append((r * N + c - 1, r * N + c, r * N + c + 1))
    for c in range(N):
        for r in range(1, N - 1):
            triples.append(((r - 1) * N + c, r * N + c, (r + 1) * N + c))

    def apply(x):
        y = [mu * xi for xi in x]
        for i in range(N * N):
            gi = G[i]
            if gi:
                y[i] += sum(v * x[j] for j, v in gi.items())
        for a, b, c in triples:
            d = lam * (x[a] - 2 * x[b] + x[c])
            y[a] += d
            y[b] -= 2 * d
            y[c] += d
        return y

    rhs = [h[i] + mu * pri[i] for i in range(N * N)]
    x = solve_cg(apply, rhs, pri)
    out = {"mv": empty_grid(), "fit": empty_grid(), "mean": empty_grid(), "cells": empty_grid()}
    for i in range(N * N):
        r, c = divmod(i, N)
        p = node[i]
        if p[0] <= 0:
            continue
        mean = p[1] / p[0]
        sig_e = math.sqrt(max(0.0, p[6] / p[0] - (p[5] / p[0]) ** 2)) if p[6] > 0 else \
            math.sqrt(max(0.0, p[2] / p[0] - mean * mean))
        tw = p[0]
        visits, ntrips = p[9], len(trips[i])
        if tw >= LC["high_s"] and visits >= LC["high_visits"] and ntrips >= LC["high_trips"] and sig_e <= LC["high_sigma"]:
            level = "high"
        elif tw >= LC["mid_s"] and visits >= LC["mid_visits"] and sig_e <= LC["mid_sigma"]:
            level = "mid"
        else:
            level = "low"
        val = x[i] if LC.get("method", "fit") == "fit" else mean
        val = max(CELL_MIN_MV, min(CELL_MAX_MV, val))
        out["fit"][r][c] = round(x[i])
        out["mean"][r][c] = round(mean)
        out["mv"][r][c] = round(val)
        out["cells"][r][c] = {"t_s": round(tw, 1), "visits": visits, "trips": ntrips, "sigma": round(sig_e, 1),
                              "level": level, "min": round(p[3]), "max": round(p[4]),
                              "rich": round(p[7] / p[8], 3) if p[8] else None}
    return out


def merge_plan(draft: list, states: list, learned: dict, cfg: dict, mask: set, allow_big: bool = False) -> list:
    """Що зміниться в чернетці (п. 16): нове = старе + k × (навчене − старе); старе — чернетка,
    порожня → VanKo. Не більше ±step_cap мВ за раз (більше — лише з галочкою). Порожні не чіпати."""
    LC = cfg["learn"]
    plan = []
    for r in range(N):
        for c in range(N):
            cell = learned["cells"][r][c]
            if not cell or cell["level"] == "low" or (r * N + c) in mask:
                continue
            old = draft[r][c] if draft[r][c] is not None else VANKO_MV[r][c]
            k = 1.0 if cell["level"] == "high" else LC["mid_k"]
            new = old + k * (learned["mv"][r][c] - old)
            d = new - old
            big = abs(d) > LC["step_cap"]
            if big and not allow_big:
                d = math.copysign(LC["step_cap"], d)
            if LC.get("vanko_limit_on"):
                lim = LC["vanko_limit_mv"]
                d = max(VANKO_MV[r][c] - lim - old, min(VANKO_MV[r][c] + lim - old, d))
            new = round(max(CELL_MIN_MV, min(CELL_MAX_MV, old + d)))
            if new == draft[r][c] and states[r][c] == "learned":
                continue
            plan.append({"r": r, "c": c, "old": draft[r][c], "new": new, "level": cell["level"],
                         "full": round(learned["mv"][r][c]), "capped": big and not allow_big})
    return plan


def order_issues(mv: list, tol: int) -> list:
    """Комірки, нижчі за сусідню з меншим тиском (ті самі оберти) більш ніж на tol мВ."""
    out = []
    for c in range(N):
        for r in range(1, N):
            a, b = mv[r - 1][c], mv[r][c]
            if a is not None and b is not None and b < a - tol:
                out.append([r, c, round(b - a)])
    return out


def compute_cells(mv: list, states: list, cfg: dict) -> tuple[list, list, dict]:
    """П. 27 (зі змінами чату ідеальної карти 21.12.2026): напруга рідного ДМРВ майже повністю залежить
    від добутку тиск × оберти, тож порожню комірку рахуємо з кривої в точці (1 + запас) × кПа × об/хв,
    з місцевою поправкою за найближчими навченими комірками (не далі reach). Стовпці 0 і 468 об/хв та
    рядок 10,7 кПа — завжди VanKo (працюють на пуску). Далі — VanKo. Повертає (мВ, стани, звіт)."""
    C = cfg["computed"]
    reach = int(C.get("reach", 3))
    margin = 1 + float(C.get("margin_pct", 3)) / 100
    curve = C.get("curve") or CURVE_DEFAULT
    mv = [list(r) for r in mv]
    st = [list(r) for r in states]
    learned = [(r, c) for r in range(N) for c in range(N) if st[r][c] == "learned" and mv[r][c] is not None]
    rep = {"computed": 0, "vanko": 0, "from": {}}
    for r in range(N):
        for c in range(N):
            if st[r][c] in ("learned", "manual"):
                continue
            if r == 0 or c < 2 or not C.get("on", True):
                if st[r][c] in ("computed", "empty", "vanko") or mv[r][c] is None:
                    mv[r][c] = VANKO_MV[r][c]
                    st[r][c] = "vanko"
                continue
            near = [(max(abs(r - a), abs(c - b)), a, b) for a, b in learned if max(abs(r - a), abs(c - b)) <= reach]
            p = KPA_AXIS[r] * RPM_AXIS[c]
            base = curve_mv(curve, p * margin)
            if not near or base is None:
                mv[r][c] = VANKO_MV[r][c]
                st[r][c] = "vanko"
                rep["vanko"] += 1
                continue
            num = den = 0.0
            for d, a, b in near:
                cm = curve_mv(curve, KPA_AXIS[a] * RPM_AXIS[b])
                if cm is None:
                    continue
                w = 1.0 / (d * d)
                num += w * mv[a][b] / cm
                den += w
            corr = num / den if den else 1.0
            mv[r][c] = round(max(CELL_MIN_MV, min(CELL_MAX_MV, base * corr)))
            st[r][c] = "computed"
            rep["computed"] += 1
            rep["from"][f"{r},{c}"] = [[a, b] for _d, a, b in sorted(near)[:6]]
    # Порядок за тиском: розрахована не нижча за сусідню з меншим тиском більш ніж на допуск
    tol = cfg["learn"]["order_tol"]
    for c in range(N):
        for r in range(1, N):
            if st[r][c] == "computed" and mv[r - 1][c] is not None and mv[r][c] < mv[r - 1][c] - tol:
                mv[r][c] = mv[r - 1][c] - tol
    return mv, st, rep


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
                 "cells": cells, "thresholds": {"filters": cfg["filters"], "learn": cfg["learn"],
                                                "lambda": cfg["lambda"], "computed": {k: v for k, v in cfg["computed"].items()}},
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
    ld = str(nas.get("dir") or "").strip().rstrip("/")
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
        self.last: dict = {}            # навчена карта й план
        self.ideal: dict | None = None
        self.online_on = False          # онлайн-навчання на платі (крок 4): тоді самонавчання лише показує
        self.load_ideal_local()

    # --- допоміжне ---
    def msg(self, kind: str, text: str):
        self.emit("learn_msg", {"kind": kind, "text": text})

    def busy(self) -> bool:
        return bool(self.thread and self.thread.is_alive())

    def settings_sig(self, cfg: dict) -> str:
        key = json.dumps([PARSE_VERSION, cfg["filters"], cfg["lambda"], cfg["kpa_off"], cfg["kpa_slope"],
                          cfg["computed"]["curve"]], sort_keys=True)
        return hashlib.sha1(key.encode()).hexdigest()[:12]

    def draft(self) -> dict:
        d = self.st.load_draft()
        if d is None:
            d = {"mv": empty_grid(), "state": empty_grid("empty"), "mask": []}
        return d

    # --- синхронізація ---
    def start_sync(self, password: str | None = None, parse_only: bool = False):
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
            self._parse_all(cfg, report)
            res = self.recompute(cfg)
            applied = None
            if cfg["learn"].get("auto_apply") and not self.online_on:
                applied = self.apply(auto=True)
            elif self.online_on:
                self.msg("info", "Онлайн-навчання на платі ввімкнене: самонавчання з логів лише показує зміни, "
                                 "застосувати — кнопкою.")
            n_hi = sum(1 for row in res["learned"]["cells"] for c in row if c and c["level"] == "high")
            line = (f"FTP: на NAS {report['nas_total']} логів, нових {report['new']}, завантажено {report['downloaded']}"
                    f", позначок {report['marks']}, розібрано {report['parsed']}; висока впевненість — {n_hi} комірок"
                    + (f"; застосовано {applied['cells']} комірок, версія v{applied['version']:04d}" if applied and applied.get("cells") else "")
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
        folder = str(nas.get("dir") or "").strip()
        lst = ftp_listdir(ftp, folder)
        if lst is None:
            raise RuntimeError(f"на NAS немає папки логів «{folder}»")
        logs = [(n, s, m) for n, s, m in lst if n.startswith("dmrv_") and n.endswith(".csv") and not n.endswith(".marks.csv")]
        report["nas_total"] = len(logs)
        known = {r["name"]: r for r in self.st.rows()}
        todo = []
        for n, s, m in logs:
            r = known.get(n)
            if r is None:
                todo.append((n, s, m))
            elif r["state"] == "incomplete":
                todo.append((n, s, m))           # неповний — пробуємо знову
            elif r["size"] != s and r["state"] in ("whole", "truncated"):
                todo.append((n, s, m))           # те саме ім'я, інший розмір → …__2.csv
        report["new"] = len(todo)
        report["not_taken"] = sum(1 for n, s, m in logs if n not in known)
        self.emit("learn_stage", {"stage": "list", "nas": len(logs), "new": len(todo),
                                  "text": f"На NAS {len(logs)} логів, нових {len(todo)}"})
        total = sum(s for _n, s, _m in todo) or 1
        done = 0
        tmpdir = os.path.join(self.st.logs, ".incoming")
        os.makedirs(tmpdir, exist_ok=True)
        for i, (n, s, m) in enumerate(sorted(todo)):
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

    def eligible(self, r: dict, cfg: dict) -> tuple[bool, str]:
        LC = cfg["learn"]
        if r["state"] not in ("whole", "truncated"):
            return False, "неповний — наступного разу знову"
        if r["skip"]:
            return False, "галочка «не брати»"
        if LC.get("cutoff"):
            t = name_time(r["name"])
            try:
                if t and t.date() < dt.date.fromisoformat(LC["cutoff"]):
                    return False, "старіший за дату відсічки"
            except ValueError:
                pass
        if r["review"] == "rejected":
            return False, "перевірка: REJECT"
        if r["review"] == "mismatch":
            return False, "позначки не до цього файлу"
        if r["review"] != "checked" and LC.get("only_checked", True):
            return False, "не перевірено"
        return True, ""

    def _parse_all(self, cfg, report):
        sig = self.settings_sig(cfg)
        rows = [r for r in self.st.rows() if self.eligible(r, cfg)[0]]
        need = []
        for r in rows:
            full = self.st.row(r["name"])
            if full.get("contrib") is None or (full.get("report") and json.loads(full["report"]).get("sig") != sig) or not full["parse_ver"]:
                need.append(r)
        for i, r in enumerate(need):
            if self.stop_ev.is_set():
                raise InterruptedError
            self.emit("learn_stage", {"stage": "parse", "i": i + 1, "of": len(need), "name": r["name"],
                                      "text": f"Розбір {i + 1} з {len(need)}: {r['name']}"})
            try:
                t = name_time(r["name"])
                res = parse_log(r["path"], cfg, self.marks_for(r["name"]) if r["review"] == "checked" else None,
                                t.date() if t else None)
            except Exception as e:  # noqa: BLE001
                report["errors"].append(f"{r['name']}: {e}")
                self.st.upsert(r["name"], state="error", report=json.dumps({"error": str(e)}, ensure_ascii=False))
                continue
            contrib = {"node": res.pop("node"), "gram": res.pop("gram"), "rhs": res.pop("rhs")}
            res["sig"] = sig
            self.st.upsert(r["name"], parse_ver=PARSE_VERSION, report=json.dumps(res, ensure_ascii=False),
                           contrib=json.dumps(contrib))
            report["parsed"] += 1

    def trips(self, rows: list) -> dict:
        """Поїздка — логи, між початками яких не більше 15 хв (плата пише файли по 5 хв)."""
        out, trip, prev = {}, 0, None
        for r in sorted(rows, key=lambda x: x["name"]):
            t = name_time(r["name"])
            if t is None or prev is None or (t - prev).total_seconds() > 900:
                trip += 1
            prev = t or prev
            out[r["name"]] = f"T{trip:04d}"
        return out

    def recompute(self, cfg: dict | None = None) -> dict:
        cfg = cfg or self.S.get()
        with self.lock:
            rows = self.st.rows()
            elig = [r for r in rows if self.eligible(r, cfg)[0]]
            tr = self.trips(elig)
            contribs, logs = [], []
            sig = self.settings_sig(cfg)
            for r in elig:
                full = self.st.row(r["name"])
                if not full.get("contrib"):
                    continue
                rep = json.loads(full["report"] or "{}")
                if rep.get("sig") != sig:
                    continue
                c = json.loads(full["contrib"])
                c["trip"] = tr.get(r["name"])
                c["name"] = r["name"]
                contribs.append(c)
                logs.append({"name": r["name"], "sha256": r["sha256"]})
            d = self.draft()
            learned = learned_map(contribs, d["mv"], cfg)
            mask = set(d.get("mask") or [])
            plan = merge_plan(d["mv"], d["state"], learned, cfg, mask)
            self.last = {"learned": learned, "plan": plan, "logs": logs, "at": time.time()}
            self.emit("learn_map", self.public())
            return self.last

    def public(self) -> dict:
        L = self.last or {}
        return {"learned": L.get("learned"), "plan": L.get("plan", []), "logs": len(L.get("logs", [])),
                "online": self.online_on, "ideal": self.ideal_brief()}

    def apply(self, auto: bool = False, cells: list | None = None, allow_big: bool = False, note: str = "") -> dict:
        """Застосувати навчене в чернетку. auto — лише висока впевненість і зміна до step_cap (п. 18)."""
        cfg = self.S.get()
        with self.lock:
            if not self.last:
                self.recompute(cfg)
            d = self.draft()
            mask = set(d.get("mask") or [])
            plan = merge_plan(d["mv"], d["state"], self.last["learned"], cfg, mask, allow_big=allow_big)
            if auto:
                plan = [p for p in plan if p["level"] == "high" and not p["capped"]]
            if cells is not None:
                want = {(a, b) for a, b in cells}
                plan = [p for p in plan if (p["r"], p["c"]) in want]
            if not plan:
                return {"cells": 0}
            mv = [list(r) for r in d["mv"]]
            st = [list(r) for r in d["state"]]
            for p in plan:
                mv[p["r"]][p["c"]] = p["new"]
                st[p["r"]][p["c"]] = "learned"
            mv, st, rep = compute_cells(mv, st, cfg)
            d["mv"], d["state"] = mv, st
            self.st.save_draft(d)
            ver = self.st.save_version(mv, st, "logs", cfg, cells=self.last["learned"]["cells"], logs=self.last["logs"],
                                       note=note or ("самонавчання" if auto else "застосовано вручну"),
                                       extra={"computed_from": rep["from"]})
            self.recompute(cfg)
            self.emit("draft", d)
            return {"cells": len(plan), "version": ver["version"], "file": ver["file"], "computed": rep["computed"]}

    def recompute_computed(self) -> dict:
        cfg = self.S.get()
        d = self.draft()
        mv, st, rep = compute_cells(d["mv"], d["state"], cfg)
        d["mv"], d["state"] = mv, st
        self.st.save_draft(d)
        self.emit("draft", d)
        return rep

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

    def ideal_brief(self):
        return self.ideal
