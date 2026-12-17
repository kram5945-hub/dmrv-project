#!/bin/sh
# Збірка прошивки з номером збірки (прохання власника 16.12.2026: кожна прошивка має назву).
# Використання: tools/build.sh [папка_виводу] [додаткові аргументи arduino-cli]
# Результат: <папка>/dmrv_logger_<версія>_<РРРРММДД-ГГХХ>-<коміт>[-dirty].bin — назва, яку плата
# показує як «Зараз стоїть» (у вебі «+» замість першого «_» після версії).
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT/firmware"
OUT=${1:-"$ROOT/firmware/build"}
[ $# -gt 0 ] && shift
HASH=$(git rev-parse --short=7 HEAD)
DIRTY=$(git diff --quiet HEAD -- . && echo "" || echo "-dirty")
STAMP=$(TZ=Europe/Kiev date +%Y%m%d-%H%M)
BUILD="$STAMP-$HASH$DIRTY"
VER=$(sed -n 's/^#define FW_VERSION "\([^"]*\)".*/\1/p' dmrv_logger/config.h)
arduino-cli compile --fqbn esp32:esp32:esp32:PartitionScheme=min_spiffs --warnings all \
  --build-property "compiler.cpp.extra_flags=-DFW_BUILD=\"$BUILD\"" --output-dir "$OUT" "$@" dmrv_logger
BIN="$OUT/dmrv_logger_${VER}_${BUILD}.bin"
cp "$OUT/dmrv_logger.ino.bin" "$BIN"
echo "BUILD=$VER+$BUILD"
echo "BIN=$BIN"
