#!/bin/bash
# Збірка окремого застосунку «Digifant MAP.app» (на Mac, один раз). Результат — у dist/.
set -e
cd "$(dirname "$0")"
python3 -m venv .build-venv
.build-venv/bin/pip install -q --upgrade pip
.build-venv/bin/pip install -q -r requirements.txt pyinstaller
.build-venv/bin/pyinstaller --noconfirm --windowed --name "Digifant MAP" \
  --osx-bundle-identifier ua.digifant.map digimap_pc.py
echo "Готово: dist/Digifant MAP.app — перетягніть у «Програми»."
