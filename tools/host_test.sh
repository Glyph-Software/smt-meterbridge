#!/bin/sh
# Builds and runs the desktop tests (tools/host_render.c) with the system C compiler and converts
# the rendered frames to PNG (macOS `sips`; skipped if unavailable). Output: build-host/.
# Uses cJSON from the installed ESP-IDF tree ($IDF_PATH, default ~/esp/esp-idf) and, for the QR
# code, qrcodegen from managed_components/ (downloaded by the first `idf.py build`).
set -eu
cd "$(dirname "$0")/.."
IDF="${IDF_PATH:-$HOME/esp/esp-idf}"
CJSON="$IDF/components/json/cJSON"
[ -f "$CJSON/cJSON.c" ] || { echo "cJSON not found at $CJSON (set IDF_PATH)"; exit 1; }
QR=managed_components/espressif__qrcode
QRFLAGS=""; QRSRC=""
if [ -f "$QR/qrcodegen.c" ]; then QRFLAGS="-DHAVE_QRCODEGEN -I$QR"; QRSRC="$QR/qrcodegen.c"; fi

out=build-host
mkdir -p "$out/frames"
# shellcheck disable=SC2086
cc -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-parameter $QRFLAGS \
   -Imain/config -Imain/display -Imain/net -Imain/smt -Imain/ui -I"$CJSON" \
   main/display/gfx.c main/display/font.c main/smt/smt_parse.c main/smt/smt_logic.c main/ui/pm_ui.c main/net/mdns_pkt.c \
   "$CJSON/cJSON.c" $QRSRC tools/host_render.c -lm -o "$out/host_render"
"./$out/host_render" tools/fixtures "$out"
if command -v sips >/dev/null 2>&1; then
    for f in "$out"/frames/*.ppm "$out/contact_sheet.ppm"; do
        sips -s format png "$f" --out "${f%.ppm}.png" >/dev/null 2>&1
    done
    echo "PNG previews: $out/frames/*.png, $out/contact_sheet.png"
fi
