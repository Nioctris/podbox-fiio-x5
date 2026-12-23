PodBox for the FiiO X5, build @N@ (@COMMIT@)

Only for the FIRST-GENERATION FiiO X5. Not for the X5 II, X5 III, any other
player, or an iPod. An unofficial port of PodBox by Anthony Fletcher, which is
made from Rockbox. PodBox, Rockbox and FiiO have nothing to do with it: please
do not report its problems to them.

It comes with NO WARRANTY; you use it at your own risk. It has been tried on
one player, with stock firmware 2.7.

INSTALLING
1. You need a card formatted as FAT32 (not exFAT), for the first slot (TF1).
2. If the card has a .rockbox directory from another Rockbox, rename it.
3. Unpack this archive into the root of the card: factory.x5 and .rockbox go
   side by side there. .rockbox is hidden on Linux and macOS.
4. Eject the card properly, put it in the first slot, hold Shortcuts and
   switch the player on.
The player's internal memory is never written. Switch on without Shortcuts
and it is the stock player.

UPDATING
Unpack over the old files, always all of them. Your settings stay.

REMOVING
Delete factory.x5 and .rockbox from the card.

IF IT HANGS
Hold Select, Shortcuts and Back together for a second: the player stops and
waits for a computer in a recovery mode (hwstub).

SOURCE CODE AND LICENCES
PodBox and Rockbox are free software under the GNU General Public License,
version 2 or later: .rockbox/docs/COPYING.txt. Parts under other licences are
in .rockbox/docs/LICENSES.txt, and the fonts', games' and dictionary's
licences are beside them. Source of this build:
  https://github.com/Nioctris/podbox-fiio-x5/tree/@COMMIT@
factory.x5 also holds a recovery stub: Rockbox's hwstub (GPL 2 or later,
(C) 2013 Amaury Pouly) as built by the fiio-x5-open project. Its source:
  https://github.com/shaggitza/fiio-x5-open/tree/9e9aa09b1dba012f14b17b98dafe0d3d98e9be26/utils/hwstub
