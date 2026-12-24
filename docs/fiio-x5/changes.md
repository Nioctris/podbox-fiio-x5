# Changes in the FiiO X5 port

Newest first. The numbers are those of the test builds; 31 is the first release. The original's
changes are in [`docs/podbox/upgrade-notes.md`](../podbox/upgrade-notes.md).

**39**
- System → Restart PodBox starts it again without the Shortcuts button: `factory.x5` is loaded into the
  RAM and started from there, with no reset. An update restarts that way too, both times. Reboot still
  is a reset, and leads to the stock firmware unless Shortcuts is held.
- Runs on the player; there, the restart from the menu was tried, that of an update not yet.

**38**
- An update that appears on the drive while it is plugged in is found.

**37**
- An update keeps the short name of `factory.x5` on the card. The boot loader did not find the file
  after the first one.

**35**
- Updates from a drive on the OTG adapter: the main menu offers a newer build, System → Update
  installs one and goes back to the build before. Packages are signed, only files that differ are
  copied, and a loss of power in between does no harm. The internal memory is not touched.

**34**
- A skip silences the old track at once. It was heard until the next file was open.

**33**
- An album's image is found whatever its name: `Front.jpg`, `cover8.jpg`, or the only image in the
  folder. It is used when there is no `cover` or `folder` image and none inside the file.
- The vinyl theme takes the gaps between songs from the cuesheet of an album in one file.

**32**
- The vinyl theme: the cover keeps its brightness as it turns (it was three quarters of a step too
  dark) and is dithered; a still light and a shade at the edge lie on the label; a little dust and a
  hair turn with the record.
- The gaps on the record are those between the songs of the album, by their lengths, and the arm
  stands where the song is on it. This needs the library in memory; without it there are three gaps
  and the arm crosses the record with the song, as before. The needle is drawn where it is reckoned
  to be now: it was seven pixels nearer the middle.
- The arm is redrawn only when it moves.
- Appearance → Now Playing Screen → Turning Record: Battery Saver draws 31 pictures a second
  instead of 62.
- Fixed, from 31: after the start of a song the record could be drawn over itself, which left
  another arm on the screen and a dark ring round the record.

**31**
- Merged with the original PodBox as of 3eed7dcdb0, 683 commits: Signal Path, On Repeat,
  Radio (stations made of the library), rounded dialogs, tracks numbered by disc, a scroll bar
  in the lists (Scroll Bar, off by default), sound and firmware fixes. See
  [`docs/podbox/upgrade-notes.md`](../podbox/upgrade-notes.md).
- The Scrim and vinyl themes follow the original's new Scrim, the Radio's tuner included.
- The volume of a USB DAC uses the original's code now, with what the X5 port had besides.
- Runs on the player.

**30**
- The volume of a USB DAC follows the player's, where the DAC can set it. Before, the DAC stayed at
  its maximum and the player turned the samples down, so headphones with buttons announced "maximum
  volume" at each press.

**29**
- The buttons of a USB headphone adapter work: play and pause, next, previous, stop, volume. Hold a
  volume button to go on.
- The player's own DAC and amplifier are switched off while a USB DAC plays.

**28**
- A USB DAC or headphone adapter on an OTG adapter plays the music: 44.1 and 48 kHz, USB Audio Class 1
  and 2. Other rates are converted. Playback pauses when it is pulled out and goes on when it is back.
  Works on the player with a full speed headphone adapter; class 2 was tried in the emulator only.
- USB OTG Test has a line for the sound; the center button moves it to the headphone socket and back.

**27**
- 26 still went on and off: the contact can only be read while the PHY is that of a host. The port now
  waits as a host, without 5 V, while there is no cable and the screen is lit.
- The DAC screen no longer says "Playing" after the cable was pulled out.

**26**
- Without a cable or an adapter 25 went on and off as a USB host every 2.5 seconds: the ID contact
  has its pull-up in the PHY, which a device has off. It is switched on now to look at the contact.

**25**
- A flash drive on an OTG adapter is one more drive: `<USB8>` under Files, read only, FAT32. The
  player becomes a USB host when an adapter is plugged in and a device again when it is taken out.
- USB OTG Test only shows the state now. Of the four ways back to a device the first one works on the
  player: the session has to end while the PHY is still that of a host.

**24**
- USB OTG Test: on leaving, the player tries four ways to be a USB device again until the computer
  sees it, and notes which one worked. The one of 23 did not.

**23**
- USB OTG Test: the player goes back to being a USB device afterwards. It took a restart, as the
  controller believed that it was still running at high speed.

**22**
- USB OTG Test: 5 V stays on while the adapter is in, and devices can be changed.

**21**
- System → USB OTG Test: the player as a USB host. It switches 5 V on for a device on an OTG adapter
  and shows what the device says about itself. Nothing uses the device yet. On the player it found
  a flash drive and a USB headphone adapter.
- One script builds everything for the card, `factory.x5` included.
- The About screen says that this is an unofficial port and links to it.

**20**
- The games fill the width of the screen, 400×300 instead of 320×240 in a corner, and so do the
  score tables.
- The wheel works in the games.
- Settings for hardware the X5 lacks are gone: accessories, hardware click, disk spindown, pause on
  unplug, backlight on hold, LCD sleep delay, skipping the iPod's games.

**19**
- The record no longer drops frames (0 of 2915 late on the player, 1% before). A finished frame
  waits in line for the panel instead of the processor waiting for it: 41% load instead of 92%.

**18**
- The cause of the record's stutter: sending its frame marked the whole screen for redrawing five
  times a second.

**14 to 17**
- Steadier record: one frame for each scan of the panel, started by its mark, with only the changed
  parts converted. Debug commands `lcd-pace`, `lag` and `lag-pc`.

**13**
- The **vinyl** theme.
- Loading a theme no longer makes the font smaller.

**12**
- A tap of Power switches the screen off and on, on any screen, while the music plays on.
- The sleep timer and the idle timer switch the player off. They never did, as the USB driver always
  reported a cable.
- Idle power saving: the panel, the USB transceiver and the audio path are switched off.

**11**
- Gradients instead of black where there is no album art.

**10**
- The USB DAC screen in the theme's look.
- USB Files reads at 7.3 MB/s; its screen sends only what changed.

**4 to 9**
- USB Files has a screen of its own, in the theme's look: speed, how full the cards are, amounts read
  and written. It opens as soon as the mode is chosen, and leaving it returns to the mode before.

**3**
- USB: Files, Charge Only, Dev / Debug and DAC, with recording.
- Holding Power on the DAC screen switches the player off and closes the recording.

**2**
- Sound. Text, rows and icons 8% larger. The selector and the lists move smoothly.

**1**
- First image that starts on the player.
