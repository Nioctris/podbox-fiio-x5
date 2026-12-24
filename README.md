# PodBox for the FiiO X5 (unofficial port)

> **This is not the original PodBox, and it does not run on an iPod.**
> It is an unofficial port of [PodBox](https://github.com/anthonyfletcher/podbox) by
> Anthony Fletcher to one other player: the **first-generation FiiO X5**.
>
> - Have an iPod Classic or iPod Video? Get the original:
>   **[anthonyfletcher/podbox](https://github.com/anthonyfletcher/podbox)**.
> - Trouble with this port? Please do not report it to PodBox, Rockbox or FiiO. None of them
>   made it or supports it.

PodBox is Rockbox with a reworked interface: album covers beside every list, colours taken from
the art of what is playing, playlists made from how the music sounds, listening reports, lyrics,
audiobooks and games. This port brings it to the X5's 400×360 screen and adds what the X5 has and
an iPod does not: two card slots and an asynchronous USB DAC.

<img src="docs/fiio-x5/images/screens.png" alt="Main menu, the vinyl and scrim playback screens, USB DAC, USB Files and Brick Mania" width="100%"/>

*Screenshots from the emulator, with made-up music.*

## Which player

| Player | |
|---|---|
| FiiO X5, first generation (JZ4760B, 400×360 screen, two card slots) | yes |
| FiiO X5 II, X5 III, X3 or any other FiiO | **no** |
| iPod | no, use the [original](https://github.com/anthonyfletcher/podbox) |

It runs from RAM: the stock firmware loads it from a memory card, and the player's internal
memory is never written. Without the card, or without holding **Shortcuts** at power-on, the
player starts its stock firmware as before.

It has been tried on **one** player, with stock firmware 2.7. It comes with no warranty; use it at
your own risk.

## What works

Checked on the player:

- playback from both card slots (FAT32), with sound from the PCM1792;
- the interface at up to 62 frames a second, in step with the panel;
- USB Files, a USB DAC (16-bit, up to 96 kHz, asynchronous), charging only, and a debug port;
- the **vinyl** theme, a record that turns with the cover on its label;
- power-off, reboot, a restart into PodBox from its menu, and switching the screen, the USB transceiver and the audio path off when
  they are not needed.

Tried in the emulator so far: the games at the full width of the screen, steered with the wheel,
the USB DAC screen in the theme's look, and the gradients shown when there is no album art.

Battery current measured on the player: about 335 mA with music and the screen on, 276 mA with
music in the dark, 114 mA idle.

## What does not

- 24-bit output, 176.4 and 192 kHz, DSD, and the S/PDIF output;
- exFAT cards: format them as FAT32;
- anything that needs iPod hardware: dock accessories, the hold switch, pausing when the
  headphones are unplugged, and controls that read where a finger lies on the wheel, such as
  Brick Mania's **Dial** steering;
- installing it in the player's internal memory, which is not planned.

## Documentation

- [Installing, updating and removing](docs/fiio-x5/installing.md)
- [Using it on the X5](docs/fiio-x5/using.md): buttons, USB modes, themes, power
- [Building](docs/fiio-x5/building.md)
- [Development](docs/fiio-x5/development.md): emulator, debug port, how the port is laid out
- [Changes](docs/fiio-x5/changes.md)

For everything else the interface does, see the
[original README](https://github.com/anthonyfletcher/podbox#readme) and the guides in
[`docs/podbox`](docs/podbox). They are written for the iPod: its Menu button is the X5's **Back**,
its Play button is **Shortcuts**.

Ready-made packages are under
[Releases](https://github.com/Nioctris/podbox-fiio-x5/releases): unpack one into the root of the
card.

## Branches

- `x5`: the port, and the default branch.
- `master`: the original PodBox, unchanged.

## Credits

- [Anthony Fletcher](https://github.com/anthonyfletcher), for PodBox. If you enjoy the interface,
  support [the original project](https://github.com/anthonyfletcher/podbox).
- [shaggitza/fiio-x5-open](https://github.com/shaggitza/fiio-x5-open), for the Rockbox port to the
  X5 whose drivers and card loader this builds on.
- The [Rockbox](https://www.rockbox.org) contributors, for everything underneath.

The port was written with the help of an AI assistant and tested by its owner on their player.

Licensed under the GPL, version 2 or later, as Rockbox and PodBox are; see
[`docs/COPYING`](docs/COPYING). FiiO, iPod and Apple are trademarks of their owners, who have
nothing to do with this project.
