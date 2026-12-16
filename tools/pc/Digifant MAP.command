#!/bin/bash
# Запуск програми Digifant MAP на Mac подвійним клацанням.
# Перший запуск ставить потрібні бібліотеки (хвилина-дві, потрібен інтернет), далі — одразу.
cd "$(dirname "$0")" || exit 1
VENV="$HOME/Library/Application Support/DigifantMAP/venv"
if ! command -v python3 >/dev/null 2>&1; then
  echo "Немає python3. Встановіть Python з https://www.python.org/downloads/macos/ і запустіть знову."
  read -r -p "Enter — закрити"; exit 1
fi
if [ ! -x "$VENV/bin/python" ] || ! "$VENV/bin/python" -c "import PySide6, pyqtgraph, serial" 2>/dev/null; then
  echo "Перший запуск: ставлю бібліотеки…"
  python3 -m venv "$VENV" && "$VENV/bin/pip" install -q --upgrade pip && "$VENV/bin/pip" install -q -r requirements.txt \
    || { echo "Не вдалося поставити бібліотеки."; read -r -p "Enter — закрити"; exit 1; }
fi
exec "$VENV/bin/python" digimap_pc.py
