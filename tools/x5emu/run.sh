# run.sh SCRIPT [LIMIT] : fresh copy of the card, emulated
S=${X5EMU:-/tmp/x5emu}; id=${3:-a}; mkdir -p $S/emu/$id
cp --reflink=auto --sparse=always $S/${CARD:-card.img} $S/run-$id.img
timeout 100 uv run --offline --no-project --with unicorn python -I $S/x5emu.py ${ELF:-rockbox.elf} ${NM:-nm.txt} $S/run-$id.img $S/emu/$id "$1" --limit=${2:-50} $OPT
rc=$?; [ $rc = 0 ] || echo "emulator rc=$rc"
