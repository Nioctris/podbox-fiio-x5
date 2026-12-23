#!/bin/sh
# run.sh SCRIPT [LIMIT] [ID] : a fresh copy of the card, emulated. Run it in the
# build directory. In $X5EMU, /tmp/x5emu by default: card.img (or $CARD) from
# mkcard.sh, and the screenshots, in emu/ID.
S=${X5EMU:-/tmp/x5emu}; id=${3:-a}; mkdir -p "$S/emu/$id"
cp --reflink=auto --sparse=always "$S/${CARD:-card.img}" "$S/run-$id.img"
timeout 100 uv run --no-project --with unicorn python -I "$(dirname "$0")/x5emu.py" \
    ${ELF:-rockbox.elf} ${NM:-nm.txt} "$S/run-$id.img" "$S/emu/$id" "$1" --limit=${2:-50} $OPT
rc=$?; [ $rc = 0 ] || echo "emulator rc=$rc"
