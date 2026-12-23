# Building PodBox for the FiiO X5

Made on Linux. `build-hw.sh` and the release scripts in the root directory are the original
project's, for the iPod; for the X5 use `build-x5.sh`.

## What you need

- Rockbox's bare-metal MIPS toolchain, `mipsel-elf-gcc` 9.5.0 with binutils 2.38, on the `PATH`.
  `tools/rockboxdev.sh` builds it. A distribution's `mipsel-linux-gnu` compiler does not do.
- Python 3 with Pillow and NumPy, and Google's Noto Sans and Noto Sans CJK in
  `/usr/share/fonts/noto` and `/usr/share/fonts/noto-cjk`, to draw the larger fonts.
- Node.js for the games, `zip`, `unzip`, and what Rockbox itself needs (Perl, make, gcc).
- The recovery stub for `factory.x5`. It is not in this repository; take
  [`release/sd-factory-v5/factory.x5`](https://github.com/shaggitza/fiio-x5-open/blob/main/release/sd-factory-v5/factory.x5)
  of fiio-x5-open, which has it, and the packager takes it out and checks it.

## The build

```sh
export PATH=/path/to/toolchain/bin:$PATH
./build-x5.sh "$PWD/build-hw-fiiox5" /path/to/sd-factory-v5/factory.x5
```

It makes the directory anew and takes a minute or two. Everything for the card is then in
`build-hw-fiiox5/card`; see [installing](installing.md). To pack it for download:

```sh
python3 tools/x5_release/make_release.py build-hw-fiiox5/card NUMBER OUTDIR
```

`rockbox.x5` may be 0x2FC000 bytes at most, or it would run into the recovery stub.

## The simulator

```sh
./build-sim.sh x5
cd build-sim-fiiox5 && ./rockboxui
```

It runs the interface on the computer, with the X5's screen and buttons. Shortcuts is Space or S.
