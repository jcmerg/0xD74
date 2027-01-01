# Changelog

Versions are shown on the radio in **Menu → Configuration → System → 991 Version**. Flash both images (DSP and ARM) when
you update: see [Flash](README.md#flash).

## V2.17 (2026-12-31)

### Fixed
- **No reception in DMR, YSF, NXDN, M17 and P25 until a restart, with the battery saver on (V2.12 to V2.16):** the S-meter moved, but the
  radio stayed silent. The receivers waited for the end of a sleep that never came. Now they only pause while the processor really runs
  slower.
- **M17 over a hotspot or repeater:** the display showed the hotspot's callsign for every call. Now it shows who is talking, if the
  hotspot sends that along (extended callsign data).

### Changed
- **Weak signals:** caller and talkgroup of DMR and P25 calls are repaired with the error correction that these modes send along, so they
  show up on weaker signals; in P25 they appear about 0.06 seconds later. YSF, NXDN and M17 weigh uncertain bits better, which helps a
  little at the edge of the range. (The gains are from simulations.)
- **`install.py` on Linux:** when access to the radio's port is refused, it names the group the port really belongs to (`uucp` on
  Arch-based systems, not always `dialout`), and it tries again for 3 seconds while the port is being set up (by Sam Grimee,
  from OpenD74).
- **Codeplug editor:** **Write to radio** can be clicked after reading the radio and says when there is nothing to write yet
  (idea from OpenD74).

## V2.16 (2026-12-30)

### Fixed
- **Text messages over DMR:** a received text of more than 160 characters lost its end without a sign; now it ends in `...`. Two long
  texts that differ only behind the cut are no longer taken for a repeat, so the second one is shown too.
- **Text messages over DMR:** the pop-up of a received text closed again at once, because the radio's own acknowledgement closed it. Now
  pop-up and beep come when the acknowledgements are out, usually a few seconds later; the text is in the list at once. A message pop-up
  that is open while the radio sends data by itself (an acknowledgement, your position) comes back after it.

## V2.15 (2026-12-27)

### Added
- **Text messages over DMR:** a pop-up tells when your text has to wait for the channel (`Waits: channel in use.`) and when it is delivered
  after that. Pressing Send or Re-TX again for the same text is no longer refused with the deny beep; it is not sent twice.

### Fixed
- **Text messages over DMR:** a text was refused or held back while somebody talked on the other timeslot. Only a call on your own
  timeslot holds it back now; the same goes for your position sent with the **[BCN]** key.
- **DMR on a repeater or duplex hotspot:** after changing from one DMR channel to another, the first call could still use the timing of the
  old channel's repeater and go out on the wrong timeslot.
- **DMR on a repeater or duplex hotspot:** with a very weak signal the timeslots could be mixed up, so that a call went out on the other one.

## V2.14 (2026-12-26)

### Added
- **Your position on APRS from DMR (BrandMeister):** with 654 On, a short data call with your position follows a DMR call, at most
  every 5 minutes. See [Position TX](README.md). Menu **655 DMR APRS ID** sets another gateway ID; `Auto` takes the one of your country.
  The **[BCN]** key sends it at once while the operating band is on a DMR channel; elsewhere it stays the APRS beacon key. 654 can also
  send it every 1 to 60 minutes without a call: **the radio then transmits by itself.** Off by default.
- **Text messages over DMR (SMS):** send one from the APRS message screen to `DM` and the DMR ID (`DM2631234`), or with Reply.
  Texts to your DMR ID come into the message list and are confirmed automatically: **the radio transmits briefly by
  itself for that**, on the operating band. Made for BrandMeister's text service (`DM262993`) and radios that use the Motorola
  format. See [Text messages over DMR](README.md).

### Changed
- **Menu 654 is now called Position TX** (was YSF/M17 Position) and covers DMR too. New values: `Manual` (only the key sends it) and the
  intervals. **If you had it On for YSF or M17, your DMR calls
  now send your position as well.** The default stays Off.
- **The submenu 65x is now called Digital Modes** (was Digital Audio). The menu numbers and your settings stay the same.

### Fixed
- **DMR on a repeater or duplex hotspot:** a call could fail after an earlier one had been broken off (PTT released) while the radio
  was waiting for the repeater: it kept sending the wake-up until PTT was released.
- **DMR on a repeater or duplex hotspot:** the first call after switching on or changing the mode could go out on the other timeslot in rare
  cases, and with DMR repeaters on both bands the timing of the wrong one could be used.

## V2.13 (2026-12-25)

### Added
- **Mode icon POC:** an FM or NFM channel shows POC once a page is received on it, until you change the frequency. With
  662 Pager RX off it stays FM.

### Changed
- **The DMR name list is now called `DMR.DB`** (was `USERS.DB`), like `NXDN.DB`. It holds the names for DMR and P25.
  **When you update, rename the file on the SD card or make it again** with the codeplug editor (Names for the SD card);
  `USERS.DB` is no longer read. The old folder `/KENWOOD/TH-D74/DMR/` isn't either: all files belong in
  `/KENWOOD/TH-D74/0XD74/`. You can delete the old file and folder yourself.
- **QSO log (180):** signals received on a channel shown as POC are no longer logged there. The pages are in `PAGES.CSV`,
  and your own transmissions are logged as before.
- **`PAGES.CSV`:** DAPNET rubric news and names are written decoded and in full, for example `28/3: DARC: …` (rubric 28,
  slot 3), no longer in the shifted code in which they are sent. Lines already in the file stay as they are.

## V2.12 (2026-12-25)

### Added
- **NXDN calls show the caller's callsign and first name,** in the call display, the RX history and `LASTHEARD.CSV`, from
  a new list on the SD card, `NXDN.DB` (RadioID.net's NXDN IDs). Without the list or an entry the ID is shown as before.
- **Codeplug editor, Names for the SD card:** it also takes RadioID.net's `nxdn.csv`. On the command line:
  `tools/dmrdb.py --nxdn`.
- **NXDN talk groups with five digits and a RAN:** `N` works for `NX`, so `N26363/6` fits in the UR call. For a two-digit RAN
  a word like `RAN26` in the memory name sets it, as `CC7` does for DMR. The editor writes it when there is no room. `NXP41280` also works for a unit call, like `NXPC4128`.

### Fixed
- **The radio could stop reacting to keys and PTT** (no key beep either) while the display and USB still worked, or
  restart by itself, minutes or hours after power-on. Our entry code on the DSP loaded the stack
  pointer in two steps. An interrupt exactly between the two saved its registers to an invalid address, the DSP crashed
  and started over without its settings. All earlier versions have this fault. The stack pointer now changes in one
  step, and the build refuses code that does it in two.
- **Battery Saver:** our receivers pause while the radio sleeps. It then runs at a sixth of its clock speed, too slow for
  some of their steps.

## V2.11 (2026-12-25)

### Added
- **DMR from simplex hotspots and other radios is received.** They mark their bursts with another sync pattern than
  repeaters and duplex hotspots do; up to V2.10 only the latter was recognised, so DMR on simplex stayed silent.
- **Codeplug editor: Names for the SD card.** It makes the lists of callsigns (RadioID.net) and talkgroup names
  (BrandMeister) and copies them to the radio's card. No Python script is needed for them any more.

### Changed
- **DMR simplex or duplex follows the channel:** with a transmit shift the radio wakes the repeater and waits for it,
  without one it sends right away. The settings "DMR Duplex" and "DMR Simplex" in menu 997 are gone; the menu is now called
  **MMDVM** with Off, Terminal and Hotspot. A radio set to either of the old values reads Off.

### Fixed
- **Every caller gets an entry in the RX history.** When callers followed each other almost without a pause, the radio
  carried on the same entry and only the last of them was left. `LASTHEARD.CSV` had them all.
- **DMR hotspots that send like a repeater but without its timeslot marks** (some simplex hotspots): the radio took noise
  for the marks and could drop parts of a call as the wrong timeslot. Such calls now play on either timeslot setting.
- **DMR calls from a radio or simplex hotspot no longer stay silent when the receiver starts with the wrong signal
  polarity:** it is recognised after about two seconds of speech. Before, only a repeater's idle bursts gave it away.

## V2.10 (2026-12-25)

### Changed
- **Less peak load on the DSP again**, with DMR and the pager receiver on: the text of a page is put together while it
  is received, no longer all at once at its end; decoding a DMR burst is spread over two 0.5 ms blocks; and the start of
  each voice frame now runs from fast internal memory. Measured: 68 % of a block at worst in runs of up
  to 15 minutes; V2.09 reached 90 % in a run of 5 hours.

## V2.09 (2026-12-24)

### Changed
- **Less peak load on the DSP** while receiving with the pager receiver on: the heaviest steps of the receivers and of the
  voice decoder no longer fall into the same 0.5 ms block. Measured with DMR and the pager receiver: at most 88 % of a
  block in a short run and 92 % in longer ones, 93 % before. A block that takes too long is heard as a click.

### Fixed
- **A possible cause of a frozen radio:** with DMR and the pager receiver on, a radio lost its key beep after 1 to 2 hours
  and then stopped reacting to keys. The cause is not proven. This version removes the places where our code could wait
  forever for a free message buffer, and where several tasks could change the call display at the same time. If your radio still
  freezes, please report the mode and the settings in use.
- **NXDN receive:** short gaps (5 ms) in the voice, because the next voice frames came with no reserve left. NXDN voice now
  starts about 30 ms later, as YSF and P25 already do.
- **Last heard, YSF:** when one caller followed another without a pause, the second one was missing in `LASTHEARD.CSV`.

## V2.08 (2026-12-24)

### Added
- **Build it yourself:** `python3 build.py` builds the firmware in docker. There is no finished firmware to download any more:
  the voice codecs may be covered by patents in some countries, and this project grants no licence. The codec xombe is fetched
  from its own project (pinned to v0.1.0).
- **Your position in YSF (DN) and M17 calls:** new menu 654 **YSF/M17 Position**, `Off` (default) or `On`. It sends the
  position chosen in 401 My Position at the moment you press PTT, less the digits hidden by 402. Everybody on the reflector can see it.
- **Transmit YSF in VW** (voice FR mode): new menu 653 **YSF TX**, `DN` (default) or `VW`. The codeplug editor shows and
  sets it.

### Changed
- **M17 sounds clearer:** received M17 speech no longer has Codec2's 3 dB bass boost, which made it dull and seem
  quieter than DMR.
- **YSF transmits 8 dB louder:** a reflector rated it too quiet. It is now 4 dB below DMR instead of 12, as YSF radios are.
- **Pager RX (662)** no longer has `Skyper`, which did the same as `On` with your RIC set in 995; a radio set to it is now
  on `On`. Without a RIC in 995, `On` puts every page in the message list: set a RIC, or use `Monitor`. `Monitor` also
  shows the news of rubrics you have not selected, as a pop-up only and at most twice per text.
- **Digital TX Trim (996)** no longer has `Auto`: its measurement was too inexact. The default is 0 Hz, also for a radio set
  to Auto. If Auto worked for you, note its value before you update and set it by hand.

### Fixed
- **P25 transmit:** the first words of a call and the speech after a pause were distorted for about 0.1 s.
- **YSF transmissions broke up at a hotspot** although the signal was strong: menu 996 Auto had learned a wrong frequency
  trim (−179 Hz) and used it on every channel.
- **YSF and NXDN transmit swallowed the first word:** the header before the voice is now 0.4 s (YSF, was 1 s) and
  0.32 s (NXDN, was 0.8 s).

## V2.07 (2026-12-24)

### Added
- **Full message list:** a page or rubric news that finds no room in the list says `(list full)` in its pop-up, and after
  sending a page a pop-up tells you that it is not in the list. Nothing is deleted.
- **Rubric names stay after power-off:** all names heard are kept on the SD card (`RUBRICS.TXT`), so the rubric menus
  list them right after power-on.
- **Numeric pages:** a message to `PG208N` goes out as a numeric page (digits only) on sub-RIC A, without your callsign.
- **Tone-only pages:** a message to `PG208T` with the text `A`, `B`, `C` or `D` sends a page without text on that sub-RIC.
  Received ones to your own RIC (995) show as `(tone B) 24.12. 13:45:10`.

### Changed
- **Power-on logo:** only `0xD74` and the cursor on black.
- **Large call pop-up:** the repeater lines of DMR, YSF, NXDN, M17 and P25 calls showed `DIRECT`. They now show the
  talkgroup's name (`Worldwide`, else `TG 26299`, or `Private Call`) and the call's details (`TS1 CC1`, `NAC 293`,
  `DG-ID 10`, `RAN 1`, `CAN 0`), and the message line has the caller's name alone. The small pop-up and the scrolling
  line are unchanged.

## V2.06 (2026-12-24)

### Added
- **Codeplug editor:** backups can be deleted, one by one or all, and the dialog says what they contain.

### Fixed
- **APRS messages to Dutch stations such as `PG5B`** (PG, one digit, one letter A to D) went out as a page (since V2.05).
  With a sub-RIC, a one-digit RIC now needs a zero: `PG05B`. List entries of V2.05 to or from RIC 1 to 9 still read `PG5B`: do not use Reply or Re-send
  on them, they would go out as APRS.
- **Reply to a numeric page** went to sub-RIC A, where pagers show text as digits (since V2.05). Numeric pages now show
  no letter behind the RIC, and Reply goes to D again.
- **Codeplug editor:** the radio was written without a backup, and without a word, when the browser could not store it.
  Now nothing is written until the backup is stored, or saved as a file with a click. Tries that reach no radio no longer push out older backups.

## V2.05 (2026-12-24)

### Added
- **662 Pager RX: Monitor.** As On, and pages to other RICs show as a pop-up marked `oM` (other message), without a beep
  and without an entry in the message list. The codeplug editor shows and sets it.
- **Sub-RIC of a page:** `PG208B` sends to sub-RIC B (A to D, none = D as before); a 7-digit RIC then without the G,
  `P1234567B`. Received pages show the sub-RIC behind the RIC, and Reply answers on it.
- Pages sent from the radio are written to `PAGES.CSV` too, with the type `sent`.

## V2.04 (2026-12-24)

### Added
- **POCSAG pages from the radio:** an APRS message to `PG<RIC>` (or Reply on a received page) is sent as an
  alphanumeric page on the band the last page came in on, once, instead of APRS. New menus **660 Pager TX Rate**
  (512 / 1200 / 2400 bit/s) and **661 Pager TX Call** (your callsign in front of the text, On / Off). The codeplug
  editor shows and sets both.
- **Pager RX switch, Skyper rubrics and DAPNET clock** in new submenus Digital → Pager (66x) and Rubrics (67x):
  **662 Pager RX** (Off / On / Named: only on memories named `PG…` / `POCSAG…` / Skyper: only the own RIC and the
  selected rubrics in the list), **663 Pager Clock** (sets the clock from RIC 2504), **670–679 Rubric 1–10** (the
  menus list the rubrics whose name was heard on RIC 4512; news from RIC 4520 in the message list, one entry per
  slot, repeats ignored, a change replaces the entry). The codeplug editor shows and sets them.
- **Pager hotspot in the MMDVM hotspot mode (997):** MMDVMHost with POCSAG on and DAPNETGateway send POCSAG pages
  through the radio over USB (MMDVM `0x50`, 1200 bit/s, preamble and idle fill by the radio). Band A is tuned to the
  POCSAG frequency in FM, tone and shift off, the stock way (as CAT FO applies a record), and goes back to its
  D-STAR channel after the burst, also when the host goes away (10 s after the last batch); a VFO tuned by hand since
  is left alone. It is not retuned while PTT is pressed. A D-STAR call from the host right after a burst waits until
  band A is back in DV (up to 5 s). With band B as the PTT band the radio takes no pages.
- A page sent from the radio on an NFM VFO band goes out in FM and the band returns to NFM after it.

### Changed
- A received page no longer draws its own `PG …` line on the band: it shows only as the stock APRS message pop-up,
  as an APRS message does.

### Fixed
- **Pager pop-up:** the top line (where the clock is) showed only "nM" for a page; it now shows the sender, `PG` and
  the RIC, as an APRS message shows its sender.

## V2.03 (2026-12-23)

### Added
- **Menu 652 DMR OVCM** (Off / On, default Off): with On, DMR calls that have OVCM set (open voice channel mode)
  pass the TG filter of menu 651. The codeplug editor shows and sets it.

### Fixed
- **DMR on a repeater or duplex hotspot with traffic on both timeslots:** the embedded LC (who calls whom, sent
  across a call's voice bursts) of the two slots got mixed, so neither came through. A call joined after its header
  stayed unknown, and with a TG or private-call filter it stayed muted (for example the parrot's answer to a private
  call while the other slot was busy). Each slot now has its own.

## V2.02 (2026-12-22)

### Added
- **Codeplug editor in the browser** (`editor/web/`, attached to the release as `0xd74-editor.html`): the same editor without Python or a server. It talks to the
  radio over USB with Web Serial (Chrome or Edge on a desktop computer). `0xd74-editor.html` holds the whole editor in
  one file that opens with a double click. Backups before writing are kept in the browser (the last 10, under
  **Backups**, each one can be downloaded). Frequencies may be typed with a decimal
  comma. Tests check it against `editor/codeplug.py`.

### Removed
- **The Python codeplug editor** (`editor/editor.py`, its page and `make editor`): the browser editor replaces it.
  `editor/codeplug.py` and its tests stay, as the reference the browser editor is checked against.

### Changed
- **The release no longer has the development CAT commands** (screenshots, memory writes, key presses, SD-card
  access over USB) or the caller-ID diagnostics. It keeps `ZV` and `ZR` (read-only), which the codeplug editor and
  the installer need. `make DEBUG=1` and `make CRASHLOG=1` builds still have them all.
- Code cleanup: the unused D-STAR transcoder path, the old call line and options no build used are gone; comments
  describe the code as it is now. README updated to V2.01.
- **Credits** corrected: mbelib and mbelib-neo are gone entirely; the speech AGC is a port of urfd-ng tcd's AGC.
  `src/vocoder/xombe/SOURCE` lists every changed xombe file.
- **Build:** `tools/l1p_check.py` now tells a call inside a loop from a single call, and a release or crash-log
  DSP build fails when a call in a loop shares L1P cache lines with its caller. The divisions in Codec2's loops and
  xombe's per-sample high-pass are inline now, so where the linker puts them no longer matters.

### Fixed
- **Quick re-key on TS1** (PTT again within 1 s) could be timed up to 72 symbols off.
- The DSP's frequency-offset report for the auto trim shared a cache line with settings the ARM writes; writing it
  back could in rare cases restore an old copy of those settings. It now has a cache line of its own.

## V2.01 (2026-12-22)

### Changed
- **New name: 0xD74.** The project continues on its own as 0xD74 (based on OpenD74, still GPL-2.0-or-later), with a
  new power-on logo. Versions continue at V2.01 (Kenwood never released a V2 for the TH-D74, so the
  programming-mode screen can't mistake it for stock firmware); the last OpenD74 release was V0.07b.
  The patch file is now `firmware/0xd74.patch`, the images `build/0xd74_dsp.bin` and `build/0xd74_fw.bin`.
  The installer accepts radios running OpenD74 as before.
- **DMR timeslot in the call display, always.** UR shows the received talkgroup or ID with its timeslot. When the
  slot does not fit in the 8-character UR field (5+ digit talkgroups, private calls), it leads the message line:
  `TS1 Name (…)`. A simplex hotspot sends no CACH; its calls show TS2, the only slot MMDVMHost uses in simplex. A slot
  not yet known when the call starts is filled in within 1.5 s.
- **P25: own IMBE error correction and dequantization** (TIA-102.BABA) in place of the mbelib port; mbelib is no
  longer part of OpenD74. One step size in mbelib's table was wrong (L = 23, G5: 0.068 instead of 0.058, checked
  against two other decoders): P25 voices with 23 harmonics now decode and encode with the standard's value.
- **P25 receive timing.** The IMBE decode is about a third of its former cost, and the voice decoder's start of a
  call runs in a step of its own: no DSP block runs late any more during P25 receive (worst block 125k cycles, was
  152k, budget 139k).
- **DSP built with TI's C6000 compiler only** (GCC is gone from the build), v8.5.0.LTS: faster vocoders, TI's
  DSPLIB FFT and MATHLIB sines. See [Build](README.md#build).
- **DMR, YSF, NXDN and P25 transmit: new voice encoder.** xombe's AMBE+2 encoder now works straight from the
  microphone, in steps inside the DSP's time budget, instead of transcoding the stock D-STAR encoder's frames; P25
  re-quantizes its voice model as IMBE. Clearer than before.
- **Faster TX encoder:** its voicing fits, pitch refinement and pitch errors take a quarter to a third fewer cycles
  (restrict pointers, division without a helper call, a paired real-FFT post-pass), with bit-identical output. Half
  as many DSP blocks run late while transmitting. No transmit block goes over the DSP's 0.5 ms budget any more
  (worst 123k cycles, was 145k-165k): the encoder's start is spread over the blocks after the key-up, and its steps
  are scheduled by each part's worst cost instead of an average.
- **SD card: all files in `/KENWOOD/TH-D74/0XD74/`** (was `DMR/`). `USERS.DB` and `TGS.DB` are still found in the
  old folder; move them when convenient.
- Source tree `dmr/` renamed to `src/` (it holds every mode).

### Fixed
- **Transmitting on TS2 while someone talks on TS1** often failed: the hotspot heard the call on TS1 or not at all.
  The receivers kept decoding during our own transmission and delayed the transmitter, which then lost up to 41
  blocks (100 symbols) per call. The receivers now pause while we transmit in any digital mode (as M17 already did).
- **Auto digital TX trim (menu 996) learned a wrong value** (+1320 Hz once, after which the hotspot ignored every
  key-up). It now learns only from the band you transmit on, ignores values beyond ±1000 Hz, and stores a value
  only after three measurements in a row agree within 150 Hz.
- **MMDVM hotspot mode in dual band:** a host call could be refused when band B had been handled last by the radio
  (the check asked for the last-handled band instead of the PTT band).
- **DMR call display no longer flips** between two calls when both timeslots are busy: the call shown keeps the
  display while it lasts.
- **No crack in the speaker at PTT** while someone is talking: the received voice fades out over 4 ms.
- **No crackle or missed frames on transmit** with the TI build (a compiler option slowed the encoder down).

### Added
- **Crash-log build** (`make CRASHLOG=1`): after a reset, what ran before it is written to
  `/KENWOOD/TH-D74/0XD74/CRASH.LOG` on the microSD.

## V0.08b (2026-12-20)

Never released in OpenD74: offered there as a pull request, then continued as 0xD74.

### Added
- **Received calls in the stock D-STAR call display.** DMR, YSF, NXDN, P25 and M17 calls now appear just like a
  D-STAR call, with the caller, the UR field and a message line, in DV and DR. They also go into the radio's RX history.
  - DMR UR shows the talkgroup with its timeslot, e.g. `TG91/1`. The message line shows the name and the talkgroup
    name, e.g. `Name (WORLD-WIDE)`.
  - YSF shows `YSF` and the DG-ID, with the mode: `DG-ID 10 (DN)` / `(VW)`.
  - NXDN shows the RAN, P25 the NAC, M17 the CAN.
  - The old OpenD74 caller-ID line is gone (the pager line stays).
- **Mode icons** DMR, YSF, NXD, M17 and P25 in place of DV/DR while one of these calls is on the band, or while UR
  selects the mode.
- **YSF Voice/Fullrate (VW) receive**, next to DN.
- **Voice AGC** for the digital modes (menu 650: Off, Low, Normal, High; default Normal).
- **DMR RX filter** (menu 651: TG Filter, TS Filter, TG+TS Filter, Monitor; default Monitor). TG Filter plays only
  the talkgroup in UR, TS Filter only its timeslot. Late entry uses the embedded LC.

### Changed
- **AMBE+2 transmit now uses xombe's D-STAR → AMBE+2 transcoder** (MIT) in place of mbelib-neo. mbelib-neo is no longer
  part of OpenD74. P25 receive is played by xombe as well.
- **YSF transmits 12 dB lower than DMR.** YSF radios play the same voice frame louder than DMR radios, so YSF sounded
  far too loud. Measured against a Yaesu radio's own transmission (same speaker, decoded at the hotspot).
- **Yaesu radios now show the caller's callsign on YSF.** They show it only when the call also carries a radio ID and
  a data record, so OpenD74 now sends both (the radio ID is made from your callsign). Tested with a Yaesu radio.
- Key beeps during a call now come from the stock tone generator, at the menu Beep Volume, as in D-STAR.
- **Digital voice now goes into the stock mixer like D-STAR audio.** The volume knob, the A/B balance and the other
  band work as for D-STAR: an FM call on band A stays audible while a digital call plays on band B. The level matches
  D-STAR.

### Fixed
- After switching DV → DR during a call, the call stayed muted until the next one.
- **Menu 617 FM Auto Det. on DV no longer needs to be on.** With it off, DMR, YSF, NXDN, M17 and P25 calls on a DV
  channel used to decode but play silently. OpenD74 now opens the band's audio itself during the call.
- YSF voice quality (likely OpenD74 issue #7): xombe decoder, AGC, VW frames.
- **Short dropouts with Battery Saver on** (S-meter and busy LED collapsing during DMR/YSF/NXDN/M17/P25 traffic). The
  stock counts a carrier on a DV/DR band as idle after 2 s without D-STAR sync and put the radio to sleep. A carrier on
  a band set to one of our modes now counts as busy, as on FM.
- A short "pip" at the start of a YSF call (the 4FSK noise before the first voice frame), heard in dual band.
- Turning the channel knob no longer makes digital voice louder.
- The mode icon of a DR band no longer falls back to DR at the end of a call when UR selects one of our modes.
- Lower DSP load during digital voice (the voice AGC runs from fast internal memory).
- **Crackling in quiet passages and at the start and end of DMR and YSF overs.** The voice output dropped to exact
  digital zero there, and the speaker path crackled each time it did. Our voice now keeps an inaudible noise floor, as
  D-STAR does. It also enters the speaker only after the amplifier has powered up and leaves before it powers down.
- **Cleaner DMR, YSF, NXDN and P25 transmissions**: the AMBE+2 transcoder's work is spread more evenly, so the
  transmit signal no longer comes out late about fifty times a second.
- **M17 transmissions broke up at an MMDVM hotspot** (dropouts after a second, garbled echo): the AMBE+2 transcoder
  kept running during M17 transmit, on top of the Codec2 encoder, and the DSP ran out of time.
- **M17 was far too quiet with the Voice AGC on, and loud stations clipped.** The AGC now aims at the same speaker
  level for Codec2 as for AMBE+2, and the Codec2 output has headroom.

## Codeplug editor hotfix: Windows (2026-12-18)

The firmware is still V0.07b.

- **The editor now finds the radio on Windows.** It looked only for macOS and Linux port names, so on Windows it always
  said "No radio found". Now it finds the radio by its USB ID, the same way `install.py` does, on every system.
  Start it on Windows with `.venv\Scripts\python editor\editor.py`.
- If another program (MCP-D74, a terminal) has the port open on Windows, the editor now says so.

## Codeplug editor: the whole codeplug (2026-12-18)

The firmware is still V0.07b. This is the editor on your computer (`make editor`).

- **Everything the radio stores, not just channels:** scan limits, the priority and call channels, group names, every
  menu setting by its menu number, your MY callsigns and TX messages, the D-STAR callsign list and repeater list, DTMF
  and EchoLink memories, APRS phrases and status texts, and the FM radio memories. See
  [Codeplug editor](README.md#codeplug-editor).
- **Safer writes.** Settings share storage with values the radio changes by itself, so the editor writes only the bytes
  you changed. It checks the repeater and callsign lists before every write, because the radio would empty or erase a
  list with broken links.
- Tested on a TH-D74A: one change of each kind written, then read back and checked on the radio's own screens.

## V0.07b (2026-12-18)

### Added
- **Standalone APRS digipeater** (OpenD74 issue #5): Digipeat(MyCall), UIcheck, UIdigipeat with up to four
  aliases, UIflood with ID / NOID / First substitution, and UItrace, in APRS menu 590–598. It
  keeps a duplicate check, and sends through the stock APRS transmitter. See
  [APRS digipeater](README.md#aprs-digipeater). Tested on the air with UIdigipeat, UItrace and the duplicate check;
  the rest by host tests.

### Fixed
- **The flashing tool could pick a programming key the radio ignores.** Some images can't be sent with every key. The
  tool then fell back to a key the radio acknowledges but then ignores, so the flash stopped with "no answer" before
  anything was erased. It now uses only the three keys that work, and `make` checks every image it builds.

### Tools
- `tools/aprs_gen.py` and `tools/aprs_demod.py`: make APRS test packets for a HackRF or a sound card, and decode
  captures.
- `tools/dstar_rf.py`: decodes a D-STAR key-up from a HackRF capture (header, checksum, voice frame sync).

The digipeater starts with every function off.

## Installer (2026-12-17)

The firmware is still V0.06b.

- **Installer** (`python3 install.py`): give it Kenwood's V1.11 updater and it guides you through the whole installation. No
  compilers needed. `--stock` puts Kenwood's firmware back.
- The flashing tool tries again when the radio misses the first command, and says what to do if it can't connect.

## V0.06b (2026-12-17)

### Check this before you update
- **The radio now respects DMR color codes.** Earlier versions played any color code and always transmitted on 1. If your
  repeater or hotspot uses another code, set it (menu 992 or the channel name), or the radio will stay silent on it.
- **Set your DMR ID** in menu 993 if you have not. The radio no longer transmits DMR without one. Earlier versions fell back
  to a test ID that was built in, so calls from a radio without an ID went out under someone else's.
- **Set menu 112 Mic Sensitivity to Medium** if you had turned it up for DMR, YSF or NXDN. These modes used to be sent
  6 dB too quiet.

### Added
- **DMR color code**, 0 to 15: menu 992 for the whole radio, or `CC7` in a memory name for one channel. `TS1` / `TS2` in
  the name sets the timeslot. The UR line shows the code when it is not 1.
- **Codeplug editor** (`make editor`): reads the radio over USB, edits channels of every mode with their own fields,
  backs up, writes and checks them. See [Codeplug editor](README.md#codeplug-editor).
- **MMDVM terminal mode for YSF, P25, DMR and NXDN**, besides D-STAR. YSF and P25 are tested with parrots. DMR and NXDN
  are not tested yet.

### Fixed
- **Voice levels.** DMR, YSF and NXDN are transmitted 6 dB louder, at the level of the microphone. Received voice in these
  modes was about 17 dB too loud and clipped, because one gain term came out wrong on the DSP; it is now clean, and about as
  loud as FM over the air and as D-STAR in terminal mode.
- **DMR calls in single-band mode** woke the hotspot but never sent the call.
- **Freezes during terminal-mode key-ups**, most likely. Seen in test builds: the serial task's stack was too small, and
  sending to a slow host could block. No freeze in about 30 key-ups since.
- Typing 999 in the menu opens Reset again, not P25 NAC.

### Known issues
- The display may stay dark when you key up in terminal mode in the new modes.
- Keep menu 617 FM Auto Det. on DV on, or received digital voice can be silent.

## V0.05b (2026-12-14)
- **MMDVM hotspot mode** (menu 997): the radio is the RF side of a D-STAR hotspot.

## V0.04b (2026-12-13)
- **MMDVM terminal mode** for D-STAR (menu 997), over USB and Bluetooth, with the
  transmitter off.

## V0.03b (2026-12-13)
- **Dual D-STAR receive**: both bands decode D-STAR at the same time.

## V0.02b (2026-12-13)
- **P25 Phase 1** receive and transmit, with group and unit calls.
- Menu 998 P25 NAC, automatic or fixed.
- **DMR walks the repeater** with one PTT press, with talk-permit and deny beeps. Menu 997 chooses duplex or simplex.
- **Automatic digital TX trim** (menu 996).
- Stock beeps are heard on digital channels, and the display stays lit while transmitting.

## V0.01b (2026-12-12)
- First public version: DMR, YSF, NXDN48 and M17 receive and transmit, POCSAG pager receive, caller ID, per-channel
  receive modes, UR-field targets, SD-card names and logs, power-on logo, flashing tool.
