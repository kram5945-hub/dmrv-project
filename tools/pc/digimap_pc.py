#!/usr/bin/env python3
"""Digifant MAP — програма на ПК (macOS) для плати ESP32.

Підключення двома шляхами, дані однакові:
  * Wi-Fi  — HTTP до плати: точка доступу DigiMAP (http://192.168.4.1) або вдома digimap.local;
  * кабель — USB-Serial 921600: команди "pc on", "pc info", "pc map N" (рядки @L / @I / @M).

Лише читання: програма нічого на платі не змінює (не керує G19, байпасом, налаштуваннями).
Потрібна прошивка з модулем pc_link (PR «Програма на ПК»).
"""
from __future__ import annotations

import csv
import json
import os
import queue
import sys
import threading
import time
import urllib.request
from collections import deque
from datetime import datetime

from PySide6 import QtCore, QtGui, QtWidgets
import pyqtgraph as pg

try:
    import serial
    import serial.tools.list_ports
except ImportError:  # кабель недоступний, Wi-Fi працює
    serial = None

APP = "Digifant MAP"
BAUD = 921600
HISTORY_S = 120          # скільки секунд тримати на графіках
MAP_POLL_S = 1.0         # карту — раз на секунду
LIVE_POLL_S = 0.1        # Wi-Fi: поточні значення 10 разів за секунду
ENG = {0: "невідомо", 1: "холодний", 2: "прогрітий"}
G19M = {0: "ЦАП не знайдено", 1: "стартове значення", 2: "тест (dac)", 3: "байпас"}
MAPS = ["Прогріта", "Холодна", "Робоча"]
FLAGS = [(0x01, "ДАД не читається"), (0x02, "ДМРВ не читається"), (0x04, "немає імпульсів RPM"),
         (0x08, "запізнення циклу"), (0x10, "відкинуто записи"), (0x20, "лямбда не читається")]


# ---------------------------------------------------------------------------
# Канали зв'язку. Кожен працює у власному потоці й кладе події в чергу:
#   ("live", dict) ("info", dict) ("map", dict) ("log", str) ("state", str) ("error", str)
# ---------------------------------------------------------------------------
class Link:
    def __init__(self, q: queue.Queue):
        self.q = q
        self.stop_ev = threading.Event()
        self.map_index = 0
        self.want_map = True
        self.thread: threading.Thread | None = None

    def start(self):
        self.thread = threading.Thread(target=self._run_safe, daemon=True)
        self.thread.start()

    def stop(self):
        self.stop_ev.set()

    def _run_safe(self):
        try:
            self.run()
        except Exception as e:  # noqa: BLE001 — показати користувачу будь-яку помилку
            self.q.put(("error", str(e)))
        self.q.put(("state", "off"))


class WifiLink(Link):
    def __init__(self, q, host: str):
        super().__init__(q)
        host = host.strip().rstrip("/")
        if not host.startswith("http"):
            host = "http://" + host
        self.base = host

    def _get(self, path: str, timeout=2.0):
        with urllib.request.urlopen(self.base + path, timeout=timeout) as r:
            return json.loads(r.read().decode("utf-8", "replace"))

    def run(self):
        self.q.put(("log", f"Wi-Fi: підключаюсь до {self.base} …"))
        info = self._get("/pc/info", timeout=5)
        self.q.put(("info", info))
        self.q.put(("state", "on"))
        self.q.put(("log", f"Wi-Fi: плата {info.get('name')} {info.get('fw')}"))
        next_map = 0.0
        fails = 0
        while not self.stop_ev.is_set():
            t0 = time.monotonic()
            try:
                self.q.put(("live", self._get("/pc/live")))
                if self.want_map and t0 >= next_map:
                    next_map = t0 + MAP_POLL_S
                    self.q.put(("map", self._get(f"/map.json?m={self.map_index}")))
                fails = 0
            except Exception as e:  # noqa: BLE001
                fails += 1
                if fails == 1:
                    self.q.put(("log", f"Wi-Fi: немає відповіді ({e}) — пробую ще"))
                if fails >= 30:
                    raise RuntimeError("плата не відповідає по Wi-Fi") from e
                time.sleep(0.5)
            dt = LIVE_POLL_S - (time.monotonic() - t0)
            if dt > 0:
                time.sleep(dt)


class SerialLink(Link):
    def __init__(self, q, port: str):
        super().__init__(q)
        self.port = port

    def run(self):
        if serial is None:
            raise RuntimeError("не встановлено pyserial (pip install pyserial)")
        s = serial.Serial()
        s.port = self.port
        s.baudrate = BAUD
        s.timeout = 0.05
        # ESP32 DevKit: автоперезапуск спрацьовує, коли RTS і DTR РІЗНІ. Обидві лінії в одному
        # стані (як їх і ставить macOS при відкритті) — плата НЕ перезапускається, вихід G19 не зникає.
        s.dtr = True
        s.rts = True
        s.open()
        self.q.put(("log", f"Кабель: відкрито {self.port}, {BAUD} бод"))
        try:
            s.reset_input_buffer()
            s.write(b"\npc info\npc on\n")
            got_info = False
            buf = b""
            next_map = 0.0
            last_rx = time.monotonic()
            asked_info = time.monotonic()
            while not self.stop_ev.is_set():
                now = time.monotonic()
                if self.want_map and got_info and now >= next_map:
                    next_map = now + MAP_POLL_S
                    s.write(f"pc map {self.map_index}\n".encode())
                if not got_info and now - asked_info > 2.0:
                    asked_info = now
                    s.write(b"pc info\npc on\n")
                chunk = s.read(4096)
                if chunk:
                    last_rx = now
                    buf += chunk
                    while b"\n" in buf:
                        line, buf = buf.split(b"\n", 1)
                        got_info |= self._line(line.decode("utf-8", "replace").strip())
                elif now - last_rx > 5.0:
                    raise RuntimeError("плата мовчить по кабелю (стара прошивка без команди pc?)")
        finally:
            try:
                s.write(b"pc off\n")
                s.flush()
            except Exception:  # noqa: BLE001
                pass
            s.close()

    def _line(self, line: str) -> bool:
        if not line:
            return False
        if line.startswith("@L "):
            self.q.put(("live", json.loads(line[3:])))
        elif line.startswith("@M "):
            self.q.put(("map", json.loads(line[3:])))
        elif line.startswith("@I "):
            info = json.loads(line[3:])
            self.q.put(("info", info))
            self.q.put(("state", "on"))
            self.q.put(("log", f"Кабель: плата {info.get('name')} {info.get('fw')}"))
            return True
        else:
            self.q.put(("log", line))
        return False


# ---------------------------------------------------------------------------
# Інтерфейс
# ---------------------------------------------------------------------------
def fmt(v, unit="В", nd=3):
    return "—" if v is None else f"{v:.{nd}f} {unit}"


class Tile(QtWidgets.QFrame):
    def __init__(self, title: str):
        super().__init__()
        self.setFrameShape(QtWidgets.QFrame.StyledPanel)
        self.setObjectName("tile")
        lay = QtWidgets.QVBoxLayout(self)
        lay.setContentsMargins(10, 6, 10, 6)
        self.t = QtWidgets.QLabel(title)
        self.t.setObjectName("tileTitle")
        self.v = QtWidgets.QLabel("—")
        self.v.setObjectName("tileValue")
        self.s = QtWidgets.QLabel("")
        self.s.setObjectName("tileSub")
        for w in (self.t, self.v, self.s):
            lay.addWidget(w)

    def set(self, value: str, sub: str = ""):
        self.v.setText(value)
        self.s.setText(sub)


class MapView(QtWidgets.QWidget):
    """Карта 16×16: тиск (рядки, вгорі — більший) × оберти (стовпці), як сторінка /map на платі."""
    VIEWS = ["ДМРВ", "VanKo", "Різниця", "Кадри"]

    def __init__(self, on_map_change):
        super().__init__()
        self.info: dict | None = None
        self.data: dict | None = None
        lay = QtWidgets.QVBoxLayout(self)
        top = QtWidgets.QHBoxLayout()
        self.map_box = QtWidgets.QComboBox()
        self.map_box.addItems(MAPS)
        self.map_box.currentIndexChanged.connect(on_map_change)
        self.view_box = QtWidgets.QComboBox()
        self.view_box.addItems(self.VIEWS)
        self.view_box.currentIndexChanged.connect(self.redraw)
        self.save_btn = QtWidgets.QPushButton("Зберегти CSV…")
        self.save_btn.clicked.connect(self.save_csv)
        self.note = QtWidgets.QLabel("")
        top.addWidget(QtWidgets.QLabel("Карта:"))
        top.addWidget(self.map_box)
        top.addWidget(QtWidgets.QLabel("Показ:"))
        top.addWidget(self.view_box)
        top.addStretch(1)
        top.addWidget(self.note)
        top.addWidget(self.save_btn)
        lay.addLayout(top)
        self.table = QtWidgets.QTableWidget(16, 16)
        self.table.setEditTriggers(QtWidgets.QAbstractItemView.NoEditTriggers)
        self.table.horizontalHeader().setSectionResizeMode(QtWidgets.QHeaderView.Stretch)
        self.table.verticalHeader().setSectionResizeMode(QtWidgets.QHeaderView.Stretch)
        f = self.table.font()
        f.setPointSize(f.pointSize() - 1)
        self.table.setFont(f)
        lay.addWidget(self.table, 1)
        lay.addWidget(QtWidgets.QLabel(
            "Рядки — тиск у колекторі (кПа за шкалою VanKo, наш ДАД — орієнтовно), стовпці — оберти. "
            "Комірка в рамці — де двигун зараз. Лише перегляд: на вихід G19 не впливає."))

    def set_info(self, info):
        self.info = info
        self.table.setHorizontalHeaderLabels([str(x) for x in info["rpm"]])
        self.table.setVerticalHeaderLabels([f"{info['kpa'][r]:.0f} кПа" for r in range(15, -1, -1)])
        self.redraw()

    def set_data(self, d):
        self.data = d
        self.redraw()

    def cell(self, r, c):
        """Повертає (текст, значення для кольору 0..1 або None, підказка)."""
        n = 16
        cells = self.data["c"] if self.data else None
        van = self.info["vanko"][r * n + c] if self.info else None
        mean, frames, mn, mx = cells[r * n + c] if cells else (0, 0, 0, 0)
        view = self.view_box.currentIndex()
        has = frames > 0
        tip = f"{self.info['rpm'][c]} об/хв, {self.info['kpa'][r]:.0f} кПа" if self.info else ""
        if has:
            tip += f"\nДМРВ {mean / 1000:.3f} В (мін {mn / 1000:.3f}, макс {mx / 1000:.3f}), кадрів {frames}"
        if van is not None:
            tip += f"\nVanKo {van / 1000:.3f} В"
        if view == 0:
            return (f"{mean / 1000:.2f}" if has else "", mean / 5000 if has else None, tip)
        if view == 1:
            return (f"{van / 1000:.2f}" if van is not None else "", van / 5000 if van is not None else None, tip)
        if view == 2:
            if not has or van is None:
                return ("", None, tip)
            d = (mean - van) / 1000
            return (f"{d:+.2f}", 0.5 + max(-1.0, min(1.0, d / 1.0)) / 2, tip)
        return (str(frames) if has else "", min(1.0, frames / 200) if has else None, tip)

    @staticmethod
    def color(x, diverging=False):
        if x is None:
            return QtGui.QColor(0, 0, 0, 0)
        x = max(0.0, min(1.0, x))
        if diverging:  # синій (нижче VanKo) — білий — червоний (вище)
            if x < 0.5:
                k = x / 0.5
                return QtGui.QColor(int(60 + 195 * k), int(110 + 145 * k), 255)
            k = (x - 0.5) / 0.5
            return QtGui.QColor(255, int(255 - 165 * k), int(255 - 175 * k))
        # 0 → синій, 0.5 → зелений, 1 → червоний
        h = (1.0 - x) * 0.66
        return QtGui.QColor.fromHsvF(h, 0.55, 0.95)

    def redraw(self):
        if not self.info:
            return
        view = self.view_box.currentIndex()
        cur = self.data.get("cur") if self.data else None
        for r in range(16):
            row = 15 - r
            for c in range(16):
                text, x, tip = self.cell(row, c)
                it = self.table.item(r, c)
                if it is None:
                    it = QtWidgets.QTableWidgetItem()
                    it.setTextAlignment(QtCore.Qt.AlignCenter)
                    self.table.setItem(r, c, it)
                it.setText(text)
                it.setToolTip(tip)
                col = self.color(x, diverging=(view == 2))
                it.setBackground(col)
                it.setForeground(QtGui.QColor("black") if x is not None else self.palette().text().color())
                f = it.font()
                f.setBold(bool(cur and cur[0] == row and cur[1] == c))
                it.setFont(f)
                if cur and cur[0] == row and cur[1] == c:
                    it.setBackground(QtGui.QColor(255, 220, 0))
        if self.data:
            cm = self.data.get("cm", -1)
            run = self.data.get("run")
            self.note.setText(("Двигун працює" if run else "Двигун стоїть") +
                              (f", збір у «{MAPS[cm]}»" if cm in (0, 1) else ", збору немає"))

    def save_csv(self):
        if not (self.info and self.data):
            return
        name = f"digimap_map_{MAPS[self.map_box.currentIndex()]}_{datetime.now():%Y%m%d-%H%M}.csv"
        path, _ = QtWidgets.QFileDialog.getSaveFileName(self, "Зберегти карту", name, "CSV (*.csv)")
        if not path:
            return
        with open(path, "w", newline="") as f:
            w = csv.writer(f)
            w.writerow(["row", "col", "kpa", "rpm", "maf_v_mean", "maf_v_min", "maf_v_max", "frames", "vanko_v"])
            for r in range(16):
                for c in range(16):
                    mean, n, mn, mx = self.data["c"][r * 16 + c]
                    w.writerow([r, c, f"{self.info['kpa'][r]:.1f}", self.info["rpm"][c],
                                f"{mean / 1000:.3f}" if n else "", f"{mn / 1000:.3f}" if n else "",
                                f"{mx / 1000:.3f}" if n else "", n, f"{self.info['vanko'][r * 16 + c] / 1000:.3f}"])


class Main(QtWidgets.QMainWindow):
    def __init__(self):
        super().__init__()
        self.setWindowTitle(APP)
        self.resize(1200, 820)
        self.q: queue.Queue = queue.Queue()
        self.link: Link | None = None
        self.info: dict | None = None
        self.rec_file = None
        self.rec_writer = None
        self.rec_rows = 0
        self.t0 = time.monotonic()
        self.hist = {k: deque(maxlen=HISTORY_S * 12) for k in ("t", "rpm", "map", "maf", "g19", "lam")}
        self.settings = QtCore.QSettings("DigifantMAP", "pc")

        central = QtWidgets.QWidget()
        self.setCentralWidget(central)
        root = QtWidgets.QVBoxLayout(central)

        # --- підключення ---
        conn = QtWidgets.QHBoxLayout()
        self.mode = QtWidgets.QComboBox()
        self.mode.addItems(["Wi-Fi", "Кабель USB"])
        self.host = QtWidgets.QComboBox()
        self.host.setEditable(True)
        self.host.addItems(["192.168.4.1", "digimap.local"])
        self.host.setCurrentText(self.settings.value("host", "192.168.4.1"))
        self.port = QtWidgets.QComboBox()
        self.port.setMinimumWidth(260)
        self.refresh_btn = QtWidgets.QPushButton("⟳")
        self.refresh_btn.setToolTip("Оновити список портів")
        self.refresh_btn.clicked.connect(self.refresh_ports)
        self.conn_btn = QtWidgets.QPushButton("Підключити")
        self.conn_btn.clicked.connect(self.toggle_connect)
        self.state_lbl = QtWidgets.QLabel("● не підключено")
        self.fw_lbl = QtWidgets.QLabel("")
        self.rec_btn = QtWidgets.QPushButton("● Запис на ПК")
        self.rec_btn.setCheckable(True)
        self.rec_btn.toggled.connect(self.toggle_record)
        self.mode.currentIndexChanged.connect(self.mode_changed)
        for w in (QtWidgets.QLabel("Зв'язок:"), self.mode, self.host, self.port, self.refresh_btn,
                  self.conn_btn, self.state_lbl):
            conn.addWidget(w)
        conn.addStretch(1)
        conn.addWidget(self.fw_lbl)
        conn.addWidget(self.rec_btn)
        root.addLayout(conn)

        # --- плитки ---
        tiles = QtWidgets.QGridLayout()
        self.t_rpm = Tile("Оберти")
        self.t_map = Tile("ДАД")
        self.t_maf = Tile("ДМРВ (штатний)")
        self.t_lam = Tile("Лямбда")
        self.t_g19 = Tile("Вихід G19")
        self.t_eng = Tile("Стан")
        for i, t in enumerate((self.t_rpm, self.t_map, self.t_maf, self.t_lam, self.t_g19, self.t_eng)):
            tiles.addWidget(t, 0, i)
        root.addLayout(tiles)
        self.flags_lbl = QtWidgets.QLabel("")
        self.flags_lbl.setObjectName("flags")
        root.addWidget(self.flags_lbl)

        # --- вкладки ---
        tabs = QtWidgets.QTabWidget()
        root.addWidget(tabs, 1)
        pg.setConfigOptions(antialias=True)
        gw = pg.GraphicsLayoutWidget()
        self.p_rpm = gw.addPlot(row=0, col=0, title="Оберти, об/хв")
        self.p_v = gw.addPlot(row=1, col=0, title="Напруги, В")
        self.p_v.setXLink(self.p_rpm)
        self.p_v.addLegend(offset=(10, 10))
        for p in (self.p_rpm, self.p_v):
            p.showGrid(x=True, y=True, alpha=0.25)
            p.setLabel("bottom", "с")
        self.p_v.setYRange(0, 5)
        self.c_rpm = self.p_rpm.plot(pen=pg.mkPen("#e8590c", width=2))
        self.c_map = self.p_v.plot(pen=pg.mkPen("#1c7ed6", width=2), name="ДАД")
        self.c_maf = self.p_v.plot(pen=pg.mkPen("#2f9e44", width=2), name="ДМРВ")
        self.c_g19 = self.p_v.plot(pen=pg.mkPen("#ae3ec9", width=2, style=QtCore.Qt.DashLine), name="G19")
        self.c_lam = self.p_v.plot(pen=pg.mkPen("#f08c00", width=1.5), name="Лямбда")
        tabs.addTab(gw, "Графіки")
        self.map_view = MapView(self.map_changed)
        tabs.addTab(self.map_view, "Карта 16×16")
        self.console = QtWidgets.QPlainTextEdit()
        self.console.setReadOnly(True)
        self.console.setMaximumBlockCount(3000)
        tabs.addTab(self.console, "Журнал")

        self.setStyleSheet("""
            #tile { border-radius: 8px; }
            #tileTitle { color: palette(mid); font-size: 12px; }
            #tileValue { font-size: 26px; font-weight: 600; }
            #tileSub { color: palette(mid); font-size: 12px; }
            #flags { padding: 2px 4px; }
        """)
        self.mode.setCurrentIndex(int(self.settings.value("mode", 0)))
        self.mode_changed()
        self.refresh_ports()

        self.timer = QtCore.QTimer(self)
        self.timer.timeout.connect(self.pump)
        self.timer.start(50)
        self.plot_timer = QtCore.QTimer(self)
        self.plot_timer.timeout.connect(self.update_plots)
        self.plot_timer.start(200)

    # --- підключення ---
    def mode_changed(self):
        wifi = self.mode.currentIndex() == 0
        self.host.setVisible(wifi)
        self.port.setVisible(not wifi)
        self.refresh_btn.setVisible(not wifi)

    def refresh_ports(self):
        self.port.clear()
        if serial is None:
            self.port.addItem("pyserial не встановлено")
            return
        ports = sorted(serial.tools.list_ports.comports(), key=lambda p: p.device)
        # На Mac ESP32 видно як /dev/cu.usbserial-… (CP210x) або /dev/cu.wchusbserial… (CH340)
        good = [p for p in ports if "usb" in p.device.lower() or "wch" in p.device.lower()]
        for p in good + [p for p in ports if p not in good]:
            if p.device.startswith("/dev/tty.") and sys.platform == "darwin":
                continue  # на Mac — лише /dev/cu.*
            self.port.addItem(f"{p.device}  {p.description or ''}".strip(), p.device)
        last = self.settings.value("port", "")
        i = self.port.findData(last)
        if i >= 0:
            self.port.setCurrentIndex(i)

    def toggle_connect(self):
        if self.link:
            self.link.stop()
            self.conn_btn.setEnabled(False)
            return
        self.q = queue.Queue()
        if self.mode.currentIndex() == 0:
            host = self.host.currentText()
            self.settings.setValue("host", host)
            self.link = WifiLink(self.q, host)
        else:
            dev = self.port.currentData()
            if not dev:
                self.log("Не вибрано порт. Підключіть плату кабелем і натисніть ⟳.")
                return
            self.settings.setValue("port", dev)
            self.link = SerialLink(self.q, dev)
        self.settings.setValue("mode", self.mode.currentIndex())
        self.link.map_index = self.map_view.map_box.currentIndex()
        self.mode.setEnabled(False)
        self.conn_btn.setText("Відключити")
        self.state_lbl.setText("● підключаюсь…")
        self.link.start()

    def map_changed(self, i):
        if self.link:
            self.link.map_index = i

    # --- запис на ПК ---
    def toggle_record(self, on):
        if on:
            name = f"digimap_pc_{datetime.now():%Y%m%d-%H%M%S}.csv"
            folder = self.settings.value("rec_dir", os.path.expanduser("~/Documents"))
            path, _ = QtWidgets.QFileDialog.getSaveFileName(self, "Куди писати лог", os.path.join(folder, name),
                                                            "CSV (*.csv)")
            if not path:
                self.rec_btn.setChecked(False)
                return
            self.settings.setValue("rec_dir", os.path.dirname(path))
            self.rec_file = open(path, "w", newline="")
            self.rec_writer = csv.writer(self.rec_file)
            self.rec_writer.writerow(["# " + APP + " PC log", self.info.get("fw", "") if self.info else ""])
            self.rec_writer.writerow(["pc_time", "board_ms", "rpm", "hz", "map_v", "kpa_est", "maf_v", "g19_v",
                                      "lambda_v", "g19_mode", "engine", "bypass", "flags", "mode"])
            self.rec_rows = 0
            self.rec_btn.setText("■ Зупинити запис")
            self.log(f"Запис на ПК: {path}")
        else:
            if self.rec_file:
                self.rec_file.close()
                self.log(f"Запис зупинено, рядків: {self.rec_rows}")
            self.rec_file = self.rec_writer = None
            self.rec_btn.setText("● Запис на ПК")

    # --- події з каналу ---
    def pump(self):
        try:
            while True:
                kind, val = self.q.get_nowait()
                if kind == "live":
                    self.on_live(val)
                elif kind == "map":
                    self.map_view.set_data(val)
                elif kind == "info":
                    self.info = val
                    self.fw_lbl.setText(f"{val.get('name', '')} {val.get('fw', '')}")
                    self.map_view.set_info(val)
                elif kind == "log":
                    self.log(val)
                elif kind == "error":
                    self.log("ПОМИЛКА: " + val)
                    self.state_lbl.setText("● помилка")
                elif kind == "state":
                    if val == "on":
                        self.state_lbl.setText("● підключено (" + self.mode.currentText() + ")")
                    else:
                        if not self.state_lbl.text().endswith("помилка"):
                            self.state_lbl.setText("● не підключено")
                        self.link = None
                        self.conn_btn.setText("Підключити")
                        self.conn_btn.setEnabled(True)
                        self.mode.setEnabled(True)
        except queue.Empty:
            pass

    def on_live(self, d):
        if d.get("none"):
            return
        self.t_rpm.set(f"{d['rpm']:.0f}", f"{d['hz']:.1f} Гц")
        kpa = d.get("kpa")
        self.t_map.set(fmt(d.get("map")), "байпас — не опитується" if d.get("byp") and d.get("map") is None
                       else (f"≈{kpa:.0f} кПа" if kpa is not None else ""))
        self.t_maf.set(fmt(d.get("maf")))
        lam = d.get("lam")
        rich = self.info.get("lam_rich", 0.45) if self.info else 0.45
        if not d.get("lamon"):
            self.t_lam.set("—", "вимкнено")
        else:
            self.t_lam.set(fmt(lam), "" if lam is None else ("поза діапазоном" if lam > 1.1 else
                                                             ("багата" if lam > rich else "бідна")))
        self.t_g19.set(fmt(d.get("g19")), G19M.get(d.get("g19m"), ""))
        self.t_eng.set(ENG.get(d.get("eng"), "?"),
                       ("працює" if d.get("run") else "стоїть") +
                       (" · БАЙПАС" if d.get("byp") else "") +
                       (f" · лог плати {d.get('file')}" if d.get("log") else " · лог плати вимкн."))
        fl = d.get("fl", 0)
        probs = [txt for bit, txt in FLAGS if fl & bit and not (bit == 0x04 and not d.get("run") and d["rpm"] == 0)]
        self.flags_lbl.setText(("⚠ " + "; ".join(probs)) if probs else "Сигнали в нормі")
        self.flags_lbl.setStyleSheet("color: #e03131;" if probs else "color: #2f9e44;")

        t = time.monotonic() - self.t0
        h = self.hist
        h["t"].append(t)
        h["rpm"].append(d["rpm"])
        for k in ("map", "maf", "g19", "lam"):
            v = d.get(k)
            h[k].append(float("nan") if v is None else v)

        if self.rec_writer:
            self.rec_writer.writerow([f"{datetime.now():%Y-%m-%d %H:%M:%S.%f}"[:-3], d.get("t"), f"{d['rpm']:.0f}",
                                      d.get("hz"), d.get("map"), d.get("kpa"), d.get("maf"), d.get("g19"), lam,
                                      d.get("g19m"), d.get("eng"), int(bool(d.get("byp"))), fl, d.get("mode")])
            self.rec_rows += 1
            if self.rec_rows % 50 == 0:
                self.rec_file.flush()

    def update_plots(self):
        h = self.hist
        if not h["t"]:
            return
        t = list(h["t"])
        now = t[-1]
        x = [v - now for v in t]
        self.c_rpm.setData(x, list(h["rpm"]))
        self.c_map.setData(x, list(h["map"]), connect="finite")
        self.c_maf.setData(x, list(h["maf"]), connect="finite")
        self.c_g19.setData(x, list(h["g19"]), connect="finite")
        self.c_lam.setData(x, list(h["lam"]), connect="finite")
        self.p_rpm.setXRange(-60, 0, padding=0)

    def log(self, s: str):
        self.console.appendPlainText(f"{datetime.now():%H:%M:%S}  {s}")

    def closeEvent(self, e):
        if self.link:
            self.link.stop()
            if self.link.thread:
                self.link.thread.join(timeout=1.5)
        if self.rec_file:
            self.rec_file.close()
        super().closeEvent(e)


def main():
    app = QtWidgets.QApplication(sys.argv)
    app.setApplicationName(APP)
    w = Main()
    w.show()
    sys.exit(app.exec())


if __name__ == "__main__":
    main()
