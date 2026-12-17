@echo off
rem Windows: подвійне клацання. Потрібен Python 3 з python.org (галочка "Add to PATH").
cd /d "%~dp0"
py -3 -m pip install --quiet --user -r requirements.txt
py -3 digimap_studio.py
pause
