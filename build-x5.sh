#!/bin/sh
# Build PodBox for the first-generation FiiO X5: everything that goes on its
# card, in BUILDDIR/card.
#
# Usage: build-x5.sh [BUILDDIR] [RECOVERY]
#
# RECOVERY is for factory.x5; see tools/x5_factory/make_factory.py. Without it
# the card has all but that file. BUILDDIR is build-hw-fiiox5 by default and is
# made anew. What this needs: docs/fiio-x5/building.md.
set -e
ROOT="$(cd "$(dirname "$0")" && pwd)"
RECOVERY="${2:+$(realpath "$2")}"
BUILDDIR="${1:-$ROOT/build-hw-fiiox5}"

if [ -e "$BUILDDIR" ] && [ ! -f "$BUILDDIR/autoconf.h" ]; then
    echo "$0: $BUILDDIR is there and is not a build directory" >&2
    exit 1
fi
rm -rf "$BUILDDIR"
mkdir -p "$BUILDDIR"
cd "$BUILDDIR"

"$ROOT/tools/configure" --target=fiiox5 --type=n --appsdir=apps-ipod
make -j"$(nproc 2>/dev/null || echo 4)"
make zip
sh "$ROOT/tools/check-zip-langs.sh" rockbox.zip
for part in theme help trim speech font games; do
    "$ROOT/bundle-$part.sh"
done

# The theme is drawn for 320x240: the X5 has a copy for 400x360, with larger fonts
python3 "$ROOT/tools/x5_theme.py" "$ROOT/themes/scrim" theme-x5
python3 "$ROOT/tools/x5_fonts.py" "$ROOT/themes/scrim/.rockbox/fonts" theme-x5/.rockbox/fonts

mkdir card
unzip -q rockbox.zip -d card
cp -R theme-x5/.rockbox card/
# no tuner
rm -f card/.rockbox/wps/*.fms card/.rockbox/wps/*/dial_needle.bmp
rm card/.rockbox/rockbox.x5     # it is inside factory.x5
if [ -n "$RECOVERY" ]; then
    python3 "$ROOT/tools/x5_factory/make_factory.py" rockbox.x5 "$RECOVERY" card/factory.x5
fi
echo "The card's files are in $BUILDDIR/card"
