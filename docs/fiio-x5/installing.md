# Installing PodBox on the FiiO X5

Only for the **first-generation FiiO X5**. For an iPod, see the
[original PodBox](https://github.com/anthonyfletcher/podbox).

Nothing is written to the player's internal memory. The stock firmware looks for `factory.x5` on
the first card when **Shortcuts** is held at power-on, loads it into RAM and starts it.

## What you need

- `podbox-fiio-x5-N.zip` from the
  [releases](https://github.com/Nioctris/podbox-fiio-x5/releases), or the `card` directory made by
  [the build](building.md), with `factory.x5` in it;
- a card formatted as FAT32, for the first slot (TF1). exFAT is not read.

`factory.x5` and `.rockbox` belong together: always copy both from the same build.

## Installing

1. If the card has a `.rockbox` directory from another Rockbox, rename it, for example to
   `.rockbox-old`. Its settings do not suit PodBox.
2. Unpack the archive into the root of the card, or copy `card/.rockbox` and `card/factory.x5`
   there. `.rockbox` is hidden on Linux and macOS.
3. Eject the card properly and put it in the first slot.
4. Hold **Shortcuts** and switch the player on.

Your music can be on either card.

## Updating

Copy both over the old ones; your settings, library and playlists stay. You can do it from the
player: choose **USB: Files** in the main menu, copy, eject, press **Back**, then choose
**System → Restart PodBox**. Builds before 39 do not have that: hold **Shortcuts and Power** instead,
and keep Shortcuts held until the player starts.

## Removing

Switch the player on without holding Shortcuts and it is the stock player. To remove PodBox from
the card, delete `factory.x5` and `.rockbox`.

## If it hangs

Hold **Select, Shortcuts and Back** together for a second: the player stops and waits for a
computer in a recovery mode (hwstub). If that does nothing, press **RESET**.
