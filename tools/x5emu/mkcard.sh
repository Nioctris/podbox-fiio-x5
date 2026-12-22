# mkcard.sh IMAGE CARD_DIR : a partitioned FAT32 card with the music of the simulator
set -e
img=$1; card=$2; rm -f $img; truncate -s 600M $img
printf 'label: dos\nstart=2048, type=c\n' | sfdisk -q $img
mkfs.fat -F 32 -s 8 --offset 2048 $img $(( (600*1024*1024 - 2048*512) / 1024 )) >/dev/null
export MTOOLS_SKIP_CHECK=1
mcopy -Qsi $img@@1M $card/.rockbox ::/
mcopy -Qsi $img@@1M build-sim-fiiox5/simdisk/Music ::/
mdir -i $img@@1M ::/ | tail -4
