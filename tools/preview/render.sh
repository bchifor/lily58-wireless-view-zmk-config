#!/usr/bin/env bash
# Renders the left screen by running the firmware's own drawing code against real LVGL 8.
# Needs Docker, and a volume "zmk-v03-ws" that holds a west workspace of ZMK v0.3.
# Usage: tools/preview/render.sh
set -euo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd)
out=$(mktemp -d)
docker run --rm -v zmk-v03-ws:/ws:ro -v "$repo":/repo:ro -v "$out":/out zmkfirmware/zmk-dev-arm:3.5 bash -c '
set -e
L=/ws/modules/lib/gui/lvgl; M=/repo/boards/shields/nice_view_dual_battery/widgets; P=/repo/tools/preview
mkdir /tmp/o; cd /tmp/o
{ echo "#include <zephyr/kernel.h>"; echo "#include \"util.h\""; echo "#include \"icons.h\""
  sed -n "/^#define MIDDLE_CANVAS_Y/,/^#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)/p" $M/status.c | sed "\$d"
  cat $P/sim_main.c; } > sim.c
F="-O1 -DLV_CONF_SKIP -DLV_COLOR_DEPTH=1 -DLV_FONT_MONTSERRAT_12=1 -DLV_FONT_MONTSERRAT_14=1 -DLV_FONT_MONTSERRAT_16=1 -DLV_FONT_MONTSERRAT_18=1 -DLV_USE_THEME_DEFAULT=0 -DLV_USE_THEME_BASIC=0 -I$L -I$L/src -I$P/stubs -I$M"
gcc -w $F -c $(find $L/src -name "*.c") $M/util.c $M/bolt.c
gcc -Wall $F -c sim.c
gcc *.o -lm -o sim
./sim 50 -1 85 0 0 1 Base  > /out/1
./sim 64 -1  0 0 1 0 Lower > /out/2
./sim 40 -1 90 0 2 0 Raise > /out/3
./sim 90 65 85 1 0 1 Base  > /out/4
./sim 90 125 85 1 0 1 Base > /out/5'
python3 "$repo/tools/preview/to_png.py" "$repo/preview-v3.png" "$out"/[1-5]
