# Developing the FiiO X5 port

## Where things are

| | |
|---|---|
| `firmware/export/config/fiiox5.h` | what the player has |
| `firmware/target/mips/ingenic_jz47xx/` | JZ4760B: clocks, sound DMA, cards, USB controller |
| `.../fiio_x5/` | the X5: screen, buttons, sound path, power, idle states, debug port |
| `.../fiio_x5/usbstack/` | the X5's own USB stack: Files, UAC2 DAC, serial |
| `apps-ipod/input/keymap_x5.c` | buttons |
| `apps-ipod/screens/system/fiiox5_*.c` | the USB Files and USB DAC screens |
| `apps-ipod/skin/vinyl.c` | the turning record |
| `tools/x5_theme.py`, `tools/x5_fonts.py` | make the 400×360 theme from the 320×240 one |
| `tools/x5_factory/` | makes `factory.x5` |
| `tools/x5_update/` | makes a signed update that the player installs from a drive |
| `tools/x5emu/` | the emulator |

The interface stays as close to the original as possible, so that its changes can be merged.

## The screen

The panel scans at 62 Hz, 16.2 ms, and sends a mark at each scan. Sending a frame takes 14.2 ms and
is always the whole frame. There are two buffers: a finished frame waits in line, and the mark's
interrupt starts it. `lcd_update_rects()` converts only what changed.

## The emulator

`tools/x5emu/x5emu.py` runs a whole `rockbox.elf` with [Unicorn](https://www.unicorn-engine.org):
memory, tick, card, buttons, sound DMA, a USB host. The drivers for the card, the I2C bus and the
panel are replaced; the rest is the real code. It does not know how long things take on the player.

```sh
cd build-hw-fiiox5
mipsel-elf-nm rockbox.elf > nm.txt
mkdir -p /tmp/x5emu
sh ../tools/x5emu/mkcard.sh /tmp/x5emu/card.img card ~/some-music
OPT="--usb --audio --marks" sh ../tools/x5emu/run.sh "w:2500,s:menu,d,w:30,k:SELECT,w:200,s:music"
```

`X5_OTG=0` puts a flash drive on an OTG adapter; `h:22` in the script plugs the adapter in and `l:22`
pulls it out; `X5_OTG_IMG` is the image on it. `X5_OTG_DEV=uac1` or `uac2` makes it a DAC. The faults it can have are listed in `x5otg.py`.

Screenshots go to `/tmp/x5emu/emu/a`. In the script, `w:N` waits N ticks of 10 ms, `k:BUTTON[:N]`
presses a button, `u` and `d` turn the wheel, and `s:NAME` takes a screenshot. `run.sh` starts it
through [uv](https://docs.astral.sh/uv/), which fetches Unicorn.

- `emu_lcdpb.py rockbox.elf nm.txt` tests the screen driver against a model of its controller.
- `emu_loader.py DECODED ROCKBOX RECOVERY` tests the loader; DECODED is `factory.x5` with its
  encoding removed (`code()` in `make_factory.py`).

## The debug port

In the USB mode **Dev / Debug** the player is a serial port that takes a command a line. `help`
lists them. Some that only read:

- `idle`: battery current with the screen on, with music in the dark, in the dark, and idle;
- `lcd-pace`: how many scans passed between the frames of an animation, since the last call;
- `lag`: how much of the time each thread runs, and for how long without a break;
- `lag-pc`: where a thread is that has not let go of the processor for more than 6 ms;
- `charge`, `storage`, `audioclk`, `clock`: state of the charger, the cards and the clocks.

Others write to the hardware. Read `debug-fiio_x5.c` before using one you do not know.

## Restart without a reset

After a reset the boot loader starts the stock firmware unless Shortcuts is held. `fiiox5_restart()`
in `restart-fiio_x5.c` does without it: `factory.x5` is decoded into RAM that nothing uses (from
0x82400000), the display controller, DMA, interrupts, cards and the socket are stopped by hand, and a
few instructions outside of it all copy it to 0x80001000 and jump there. What the drivers need for that
is in `fiiox5_lcd_quiet()`, `fiiox5_sd_quiet()` and `fiiox5_power_hold()`. On the JZ4760 PXFLGC is
PXDATS as well: never clear the flags of a whole port. The emulator follows the jump, if the program is
the same one.

## Updates from a drive

`tools/x5_update/make_update.py CARD NUMBER OUT.x5u` packs a build. The player finds it on a drive on
its OTG adapter as `/X5 Link/Player update.x5u` and offers it in the main menu when NUMBER is higher
than its own `FIIOX5_BUILD`; System → Update installs it at any time and goes back to the build
before. Only packages signed with the key in `fiiox5_update_key.h` are taken: a fork puts its own
there, `make_update.py --key`. How it is made safe against a loss of power is told at the top of
`apps-ipod/screens/system/fiiox5_update.c`. `X5_CUT=N` stops the emulator after N written sectors.

The boot loader finds the player by the short name `FACTORY.X5`. A `rename()` over an existing
`factory.x5` leaves `FACTOR~1.X5`, which it does not start: use `file_take_over()`, and look at the
short name (`mdir`) after a test, as the emulator does not run the boot loader.

## Not done yet

- lowering the processor's clock, or suspending it, when idle;
- 24-bit output, 176.4 and 192 kHz, S/PDIF;
- USB DACs on an OTG adapter play (`usb-host-fiio_x5.c`, `usbstack/usb_host_audio.c`), but only at 44.1
  and 48 kHz with 16-bit samples. Their buttons are read in `usb-keys-fiio_x5.c`. Flash drives are read only
  (`usb-drive-fiio_x5.c`), FAT32. System → USB OTG Test shows the state and keeps a journal in
  `/.rockbox/otg.txt`.
- Writing to a flash drive, and exFAT.