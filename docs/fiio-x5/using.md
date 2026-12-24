# Using PodBox on the FiiO X5

The guides in [`docs/podbox`](../podbox) describe the interface as it is on an iPod. This page has
what differs on the X5.

## Buttons

| Button | Lists and menus | Now Playing |
|---|---|---|
| Wheel | move | volume |
| Select (center) | open; hold for the context menu | play and pause; hold for the context menu |
| Back | back; hold for the main menu | back |
| Shortcuts | Now Playing; hold for the Quick Screen | the list the music came from; hold for the Quick Screen |
| Previous, Next | back, open | previous and next track; hold to seek |
| Volume | volume | volume |
| Power | tap: screen off and on; hold: switch off | the same |

On every screen:

- **Shortcuts + Power**, held: restart. Keep Shortcuts held to come back to PodBox, let go for the
  stock firmware.
- **System → Restart PodBox**: the same without holding a button. If the player hangs at it, press RESET.
- **Select + Shortcuts + Back**, held for a second: stop in recovery mode.

## USB modes

**USB: ...** in the main menu shows the mode and changes it.

- **Files**: both cards appear on the computer. A screen shows the speed, how full the cards are
  and how much was read and written. Eject on the computer, then press **Back**; the player goes
  back to the mode it had before.
- **Charge Only**: nothing but charging.
- **DAC**: a sound card for a computer or an Android phone, with level meters. Hold **Shortcuts**
  to record what is played to the card, hold **Select** for the menu.
- **Dev / Debug**: a serial port for [development](development.md).

`Settings > System > USB` has the charging current, whether to charge at all, the USB speed, and
**Pure DAC**, which leaves the sound as the computer sends it.

## Themes

`Settings > Appearance > Load Theme`:

- **scrim** and **scrim_p**, PodBox's own, laid out for 400×360 with larger fonts;
- **vinyl**, only here: a record turns at 33⅓ with the cover on its label, the arm follows the
  track and lifts off for a pause.

Without album art there is a gradient behind the screens. Choose it in
`Settings > Appearance > Interface Colours > Default Background`.

## Games

**Arcade** appears in the main menu once the player has made its file index; open **Books** once if
it does not. The games fill the width of the screen, and the wheel steers. Leave Brick Mania's
Steering on **Spin**: **Dial** needs a touch wheel.

## Power

- The panel itself is switched off 5 seconds after the backlight.
- On battery, in the dark: the USB transceiver goes off after 10 seconds, and the DAC, the
  headphone amplifier and their clock after 10 seconds without sound. All come back by themselves.
- The sleep timer and `Settings > Battery & Power > Idle Poweroff` switch the player off, but not
  while it is on external power.

Settings with nothing behind them on the X5 are not in the menus.
