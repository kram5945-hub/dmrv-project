#!/bin/bash
# Подвійне клацання у Finder запускає програму. Перший запуск ставить бібліотеки (потрібен інтернет).
cd "$(dirname "$0")" || exit 1
PY=python3
command -v $PY >/dev/null 2>&1 || { echo "Потрібен Python 3: https://www.python.org/downloads/macos/"; read -r -p "Enter — закрити"; exit 1; }
VENV="$HOME/Library/Application Support/Digifant MAP Studio/venv"
if [ ! -x "$VENV/bin/python3" ]; then
  echo "Перший запуск: готую середовище…"
  mkdir -p "$(dirname "$VENV")" && $PY -m venv "$VENV" || exit 1
fi
"$VENV/bin/python3" -c "import serial, webview, keyring" 2>/dev/null || {
  echo "Встановлюю pyserial, pywebview і keyring…"
  "$VENV/bin/python3" -m pip install --quiet --upgrade pip
  "$VENV/bin/python3" -m pip install --quiet -r requirements.txt || echo "Не вдалося встановити все — програма відкриється в браузері."
}
exec "$VENV/bin/python3" digimap_studio.py
