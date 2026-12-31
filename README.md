# Lily58 Wireless ZMK config

ZMK `v0.3` firmware for a Lily58 Wireless with two nice!nano v2 boards and a nice!view on the
**left half only**.

![connected, not connected, empty profile, USB](preview-v3.png)

## Left screen, top to bottom

- **L / R:** battery level of each half. While the left half has USB power, it shows a bolt and the time
  since you plugged it in (hours:minutes) instead of a level. The bolt becomes a check mark after 2 hours,
  about the time an empty 110 mAh battery needs. `OFF` means the
  right half is not connected.
- **Picture:** `icon_art` in `boards/shields/nice_view_dual_battery/widgets/icons.h`.
- **Connection:** Bluetooth = connected, cross = paired but not connected, plus = empty profile
  ready to pair, USB = typing over the cable.
- **1-5:** Bluetooth profiles. Active = filled, paired = outlined, empty = number only.
- **Layer name.**

The screen is the shield `nice_view_dual_battery`, a modified copy of ZMK's nice!view shield (MIT
license, see its folder). It needs ZMK `v0.3`; newer versions use a different graphics library.

`tools/preview/render.sh` draws the screen on a computer from the firmware code.

## Flash

1. Download the firmware from the latest run in the Actions tab.
2. Connect one half with USB.
3. Press its reset button twice.
4. Copy that half's `.uf2` file to the `NICENANO` drive.
5. Repeat for the other half.
