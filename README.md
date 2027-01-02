# MeshBoot

*by [Multitool Studio](https://multitool.studio)*

MeshBoot is a multi-firmware launcher for ESP32-S3 LoRa boards with 16 MB of
flash. One board holds several firmwares and several identities, and you pick
which one to run from the OLED at power-on. Each identity keeps its own keys,
contacts, channels and settings across power cycles, firmware switches and
firmware updates.

You install stock firmware images exactly as published. MeshBoot swaps the data
partitions underneath them, so Meshtastic, MeshCore and RNode never know
anything else is on the board. The one thing it changes, in the installed copy,
is the number that gives each profile its own
[Bluetooth address](#bluetooth-and-profile-switching).

```
power on / RST --> MeshBoot bootloader --> launcher menu (OLED)
                                             |  saves the last session's data
                                             |  loads the chosen profile's data
                                             v
                                       firmware in slot N
                     (its own restarts and deep sleep stay in that firmware)
```

One launcher binary runs on every supported board. What differs between boards
is a small descriptor that `update.sh` writes to the device:

| Board | Descriptor | Status |
|---|---|---|
| LilyGO T-Beam 1W | `tbeam-1w` | verified on hardware |
| Heltec WiFi LoRa 32 V4 and V4-R8 | `heltec-v4`, `heltec-v4-r8` | from Meshtastic's pin maps; launcher not yet run on hardware |
| any other ESP32-S3 board with 16 MB flash | `esp32s3-generic` | headless: drives no pins at all |
| Station G3 | `station-g3` | verified on hardware |

MeshBoot is an independent project and is not affiliated with or endorsed by
Meshtastic LLC, the MeshCore project or the Reticulum project. "Meshtastic" is
a registered trademark of Meshtastic LLC.

## Contents

- [Validation status](#validation-status)
- [Requirements](#requirements)
- [Install](#install)
- [First run](#first-run)
- [Concepts](#concepts)
- [Using the menu](#using-the-menu)
- [Adding and updating firmware](#adding-and-updating-firmware)
- [Boards without a display](#boards-without-a-display)
- [Backups](#backups)
- [Bluetooth and profile switching](#bluetooth-and-profile-switching)
- [Layouts](#layouts)
- [Never do these on a MeshBoot board](#never-do-these-on-a-meshboot-board)
- [Troubleshooting](#troubleshooting)
- [Building from source](#building-from-source)
- [License](#license)
- [AI Disclosure](#ai-disclosure)

## Validation status

- MeshBoot 1.0.1 has been validated on the LilyGO T-Beam 1W.
- MeshBoot is confirmed working on Station G3 hardware.
- Bluetooth addresses per profile (1.1.0) are confirmed working on hardware.
- The `bigdata` layout, the Station G3 button and the longer wait for a display
  (1.1.1) have been tested in the emulator or by comparison with Meshtastic's and
  MeshCore's sources, not yet on hardware.
- The web flasher has also been reported working on all listed hardware.

## Requirements

- An ESP32-S3 board with 16 MB of flash, an antenna attached, and a USB-C data
  cable. Never power a LoRa radio without an antenna.
- Python 3 with esptool: `pip install esptool`.
- Firmware images for the board: Meshtastic, MeshCore, RNode, or your own
  ESP32-S3 build.

## Install

`bootstrap` erases the whole chip and writes the bootloader, the partition
table and the launcher. It saves a full 16 MB backup first, and checks that the
chip matches the board you named.

```
tools/update.sh boards                     # what descriptors exist
tools/update.sh bootstrap tbeam-1w         # erases everything, backup taken first
```

If esptool cannot connect, hold the boot button (PRG on the Heltec, BOOT on the
T-Beam), tap RST, release the boot button, and try again.

To keep the firmware and identity already on the board, point `bootstrap` at a
backup of it:

```
tools/update.sh backup old.bin
tools/update.sh bootstrap tbeam-1w --import old.bin
```

The firmware goes into slot 0 and its `nvs` and `spiffs` partitions are copied
byte for byte into the workspace. On the first start the launcher turns them
into a profile called "Meshtastic (imported)". This works when the old
partitions are the same size as MeshBoot's workspace, so with `--import`
`update.sh` picks the layout that matches: `tbeam1w` for stock Meshtastic on the
T-Beam 1W, `bigdata` for it on the Station G3, Heltec V4 and V4-R8. If no layout
matches, it stops before erasing anything, and the firmware's own export and
import is the way across.

Later versions of the launcher go on with `tools/update.sh launcher`, which
keeps every profile and its data.

## First run

1. Press RST. The launcher prepares its storage and shows the menu.
2. Add a firmware through USB drive mode or Wi-Fi mode, described under
   [Adding and updating firmware](#adding-and-updating-firmware).
3. Pick the profile and hold the button to start it.

## Concepts

**Profile.** One identity: a name, a firmware family, and its saved data. This
is what the menu lists.

**Firmware slot.** Where a firmware image lives. Profiles point at slots, and
several profiles can share one image. Slots are managed for you, and an image
nobody uses any more is freed.

**Workspace.** The `nvs` and `spiffs` partitions the firmware sees. One
profile's data is there at a time. At power-on the launcher saves it back to
that profile, then copies the chosen profile's data in.

**Family lock.** Every image is fingerprinted as Meshtastic, MeshCore, RNode or
unrecognised. A profile can only be updated with firmware of the same family,
because the saved data would mean nothing to anything else. A Meshtastic file
dropped on a MeshCore profile is refused with an explanation, and the profile
is left as it was. "Force" exists for unrecognised firmware.

## Using the menu

| Button | Action |
|---|---|
| Short press | next item |
| Hold (0.7 s) | select |

The button is PRG on the Heltecs, BOOT on the T-Beam 1W and the user button on the
Station G3. The boot button works on every board.

At power-on the default profile, marked `*`, starts after a five second
countdown. Any press stops the countdown. A `!` means the profile cannot start
right now, and Wi-Fi mode explains why.

Press **RST** to get back to the menu. Restarts the firmware makes itself,
including settings changes, app reboots and deep-sleep wake, stay in that
firmware.

## Adding and updating firmware

Download the build for your board. Either the plain app `.bin` or the merged
"factory" `.bin` works; the launcher extracts the app from a merged image.
Check a file before using it:

```
tools/update.sh inspect firmware-t-beam-1w-2.7.26.54e0d8d.bin
```

Tested with Meshtastic 2.7.26, MeshCore 1.17.1 and RNode 1.86. If a file name
says it is for a different board, the launcher installs it and shows a warning.
Firmware built for QIO flash mode is refused, because the MeshBoot bootloader
runs flash in DIO mode; every official release is DIO.

### USB drive mode

Choose **USB drive mode** in the menu. The board appears as a small drive.

- `NEW\`: copy a `.bin` here to create a profile named after the file.
- Make a folder with the name you want and copy a `.bin` into it for a new
  profile with that name.
- Copy a new `.bin` into a profile's folder to update it. Data is kept.
- Rename a folder to rename the profile.
- Delete a folder to delete the profile and its data. The device asks you to
  confirm with the button, hold to delete and press to keep. Only one profile
  can be deleted per session: if several folders are missing, nothing is
  deleted.
- Put `force` in a file name to install firmware MeshBoot cannot identify.

Eject the drive when you are done. The board applies the changes and shows the
results on the OLED and in `RESULTS.TXT`.

Copying a profile folder does not copy its identity. Folders are matched by the
`PROFILE.ID` file inside them, which you should leave alone. The drive area is
temporary: it is reformatted at the start of every USB or Wi-Fi session, with
only `RESULTS.TXT` carried over, so keep nothing else on it.

### Wi-Fi mode

Choose **Wi-Fi mode**, join `MeshBoot-XXXX` with the password on the screen,
and open http://192.168.4.1. The page adds, updates, renames and deletes
profiles, sets the default, reuses installed firmware for a new identity, and
starts a profile.

The password is new for every session. For a fixed one:

```
tools/update.sh wifi-password "my-password"     # 8 to 63 characters
tools/update.sh wifi-password                   # show the current one
tools/update.sh wifi-password --random          # back to one per session
```

It is stored in the board descriptor, so it survives launcher updates and does
not touch profiles. Anyone who knows it can manage profiles while the board is
in Wi-Fi mode.

### From a computer

With the board in Wi-Fi mode and your computer joined to its hotspot:

```
tools/update.sh list
tools/update.sh new firmware-t-beam-1w-2.7.26.bin "Meshtastic Home"
tools/update.sh update "Meshtastic Home" firmware-t-beam-1w-2.7.27.bin
tools/update.sh rename "Meshtastic Home" "Field kit"
tools/update.sh default "Field kit"
tools/update.sh delete "Old test"
tools/update.sh start "Field kit"
```

`new` and `update` take `--force` for firmware MeshBoot cannot identify.

### Several identities, one firmware

Add the same `.bin` twice, or use "reuse installed firmware" on the web page.
Both profiles share the image and keep separate identities. Updating one moves
only that profile to the new version, and the other keeps the old one until you
update it too.

### Updates are safe to interrupt

A new image goes into a free slot first, and the profile switches only once the
image is written and verified. If no slot is free and the profile is the only
user of its slot, that slot is updated in place, and an interrupted write
leaves the profile blocked until you upload again. Saved data is untouched
either way.

## Boards without a display

For about five seconds after power-on or RST, the boot button chooses:

| Button | Action |
|---|---|
| nothing | the default profile starts |
| short press | USB drive mode |
| hold (0.7 s) | Wi-Fi mode |

If the default profile cannot start, or there are no profiles yet, the board
opens Wi-Fi mode, where the page explains why. Use Wi-Fi mode to set the
default and to delete profiles: USB drive mode cannot ask for confirmation
without a screen, so it never deletes. `update.sh wifi-password` reads the
password back.

A board also runs headless when its descriptor is missing, damaged, or does not
match the chip, and when its display does not answer. The web page says which.

## Backups

`tools/update.sh backup [file]` saves the whole 16 MB chip: launcher, firmware
slots and every profile's saved data. `tools/update.sh restore <file>` puts it
all back. Take one before a launcher update.

To see what a backup holds, and to keep each identity as plain files
(`pip install littlefs-python` first):

```
tools/emu/inspect_store.py backup.bin --layout tbeam1w
tools/emu/inspect_store.py backup.bin --layout tbeam1w --export profiles/
```

This lists the profiles, checks each saved snapshot against its checksum, and
writes `nvs.bin` and `spiffs.bin` per profile: the firmware's own partitions,
holding its identity, keys, contacts and settings. Use `--layout 4slot` on a
Heltec. Damaged snapshots are reported and not written.
`tools/nvs_dump.py profiles/*/nvs.bin` shows what each profile's NVS holds.

Each firmware can also export its own identity, which does not depend on
MeshBoot at all. Start the profile, then:

- Meshtastic: `meshtastic --export-config > node.yaml`
- MeshCore: in the app, Settings, Manage Identity Key, Export Private Key

## Bluetooth and profile switching

Each profile whose firmware has Bluetooth gets a Bluetooth address of its own.
Pair your phone once with each profile. After that you can switch without
forgetting the device: the phone sees one device per profile.

A phone keeps one pairing, and one cached list of services, per address. Every
ESP32-S3 firmware uses the chip's address plus one, and that "plus one" is a
single instruction. MeshBoot changes its number in the installed copy, from 1
to 15, along with the image's checksum and hash. Files you download and
install stay stock, and nothing else in the image changes. Profiles that share
one firmware slot take turns: starting one rewrites two 4 KB blocks of the
slot, and a power cut in between is finished at the next start.

- **Node identity stays the same.** Meshtastic takes its node number from the
  chip's own address, and MeshCore uses its key.
- **Two Meshtastic profiles** on one board can show up with the same name. Give
  them different short names in the Meshtastic app.
- **RNode** checks a hash of its own firmware and uses the Bluetooth address in
  its device signature. A new RNode profile has its address from the start, so
  set it up with `rnodeconf` as usual. Changing the address later means setting
  the firmware hash again (and the device signature, if you use one).
- **Firmware without Bluetooth**, such as a MeshCore repeater, is not touched.
- **If MeshBoot doesn't recognise the code** in a firmware, it installs it
  unchanged and says so. That profile uses the stock address, and the phone may
  have to forget the device when you switch. `tools/update.sh inspect` tells
  you beforehand.

After updating from a launcher older than 1.1.0, the profile that ran last
keeps the stock address and its pairing. Existing RNode profiles also keep the
stock address; if there is one, the others all move. Each profile that moved
has to be paired once more, and the old entry on the phone can be deleted if no
profile uses it.

In Wi-Fi mode, each profile has an "Own Bluetooth address" box. Clearing it goes
back to the stock address.

## Layouts

| | `4slot` (default) | `3slot` | `tbeam1w` (T-Beam 1W default) | `bigdata` |
|---|---|---|---|---|
| Firmware slots | 4 x 2.5 MB | 3 x 3 MB | 3 x 2.5 MB | 3 x 2.5 MB |
| Workspace spiffs | 1 MB | 1 MB | 1.5 MB (Meshtastic's on the T-Beam 1W) | 3.4 MB (Meshtastic's on the Station G3 and Heltecs) |
| Saved profile data | 1 MB | 1.25 MB | 2.6 MB | 1.1 MB |
| USB drive | 2.6 MB | 3.4 MB | 3 MB | 2.6 MB |

Meshtastic's standard builds for these boards, 2.1 to 2.4 MB, fit every layout.
Meshtastic's Heltec TFT builds, around 3.5 MB, fit none. Changing layout means
a fresh `bootstrap`.

Saved profile data is stored sparsely: empty 256-byte pages are not stored, and
unchanged data is not rewritten. For LittleFS data areas, which Meshtastic
uses, only the blocks the filesystem is actually using are saved, found with a
read-only look at the filesystem and checked by reading every file back. Stale
blocks LittleFS left behind come back erased, which LittleFS expects. MeshCore
uses SPIFFS, which keeps deleted pages around until it needs the room; their
contents are not saved, and blocks holding nothing else come back erased. A
MeshCore profile costs about 100 KB plus its files. Every snapshot carries a
SHA-256 that is checked before anything is restored, so a damaged snapshot is refused rather than loaded. A snapshot
replaces the previous one in place, after a space check, so no extra room is
needed while saving. The web page shows each profile's saved size. If the store
fills up, the launcher keeps the unsaved data in place and only lets you start
that profile until you delete something. The notice about it closes by itself
after 30 seconds and that profile starts, so an unattended node keeps running.

## Never do these on a MeshBoot board

- The Meshtastic, MeshCore or RNode **web flashers**, or `rnodeconf
  --autoinstall`. They overwrite the launcher, the partition table, or both.
- `esptool erase_flash`, unless you mean to start over, which is
  `update.sh bootstrap`.
- `pio run -t upload` for a firmware project: it writes into the launcher's
  slot.
- **Over-the-air updates from inside a firmware**, such as Meshtastic OTA. They
  can write into another profile's slot. If it happens, the launcher notices
  the changed slot at the next power-on and blocks the affected profiles
  instead of booting the wrong firmware.

If the launcher is overwritten, `tools/update.sh launcher` puts it back without
touching profiles, as long as the partition table survived.

## Troubleshooting

| Symptom | Cause and fix |
|---|---|
| Screen says "Can't read profiles" | The launcher found its profile store unreadable and changed nothing. Back up, then `tools/update.sh reset-store` erases the saved profiles only. At the next start the firmware in the slots becomes profiles again, and the first one keeps the data live on the board. |
| The menu never appears, but a profile starts anyway | The board is running headless: its descriptor is missing or does not match the chip, or the display does not answer. Open Wi-Fi mode, where the page says which. |
| The Station G3's button does nothing in the menu | Installed before 1.1.1, with the wrong button pin. Run `tools/update.sh board station-g3`, or Update on the web flasher. Profiles are kept. |
| A profile shows `!` and will not start | Wi-Fi mode gives the reason: firmware missing, a slot changed behind the launcher's back, or data from another profile that could not be saved. |
| "Storage full" when saving a profile | Launchers before 1.0.1 needed twice the room to save and kept deleted MeshCore data, so update first: `tools/update.sh launcher`. `tools/diagnose.py backup.bin` shows what takes the space. Otherwise the profile store is full. Delete a profile in Wi-Fi or USB drive mode. The unsaved data stays on the device meanwhile, and only that profile can start until there is room. |
| A firmware file is refused | `tools/update.sh inspect file.bin` says why: wrong chip, QIO flash mode, not an ESP32 image, or a family that does not match the profile. |
| The crash notice names a step after a restart | The launcher restarted itself and recovered. The "while:" text is the step it was on, which is what to report. |
| Bluetooth will not connect after switching profiles | Pair with the profile once: each has its own Bluetooth address. If Wi-Fi mode shows no "Own Bluetooth address" box for it, forget the device on the phone and pair again. |
| esptool cannot connect | Hold the boot button, tap RST, release the boot button, retry. On Fedora, ModemManager can grab `/dev/ttyACM*` for a few seconds after plug-in. |

## Building from source

The launcher builds with PlatformIO:

```
cd launcher && pio run
```

That produces `.pio/build/esp32s3/firmware.bin` and a partition table per
layout in `.pio/build/esp32s3/layouts/`. The toolchain and libraries are
pinned, so a rebuild gives the same launcher. The build fails if the launcher
outgrows its partition less the 4 KB board descriptor.

The bootloader needs ESP-IDF 5.x in the shell:

```
. esp-idf/export.sh && bootloader/build.sh
```

It copies ESP-IDF's `bootloader_override` example, applies
`patch_bootloader.py` so a power-on reset goes to the factory partition, and
writes `bootloader/bootloader.bin`.

`tools/emu/` holds the emulator harness: building flash images, running them in
Espressif's QEMU, reading the profile store, and the profile-switching
scenario. `AGENTS/AGENT_BRIEF.md` is the handoff document, covering the
architecture, the invariants, the test commands and the bug history.

Adding a board is a matter of writing its descriptor; see
[boards/README.md](boards/README.md).

## License

Copyright 2026 Multitool Studio. MeshBoot is released under the GNU General
Public License, version 3 (see [LICENSE](LICENSE)).

It includes or builds on:

- [littlefs](https://github.com/littlefs-project/littlefs) v2.11.3
  (BSD-3-Clause), vendored unmodified in `launcher/src/vendor/littlefs/` and
  compiled read-only with its symbols renamed.
- [Arduino-ESP32](https://github.com/espressif/arduino-esp32) (LGPL-2.1) and
  [ESP-IDF](https://github.com/espressif/esp-idf) (Apache-2.0), including the
  `bootloader_override` example the bootloader is built from.
- [U8g2](https://github.com/olikraus/u8g2) (BSD-2-Clause) and
  [ArduinoJson](https://arduinojson.org) (MIT).

Meshtastic, MeshCore and RNode are separate projects under their own licenses.
MeshBoot runs their release images, changing only the Bluetooth address number
in the installed copy, and contains none of their code.

## AI Disclosure

This codebase was developed with AI-assisted tooling. AI was used during
development for research, boilerplate, and implementation support.

All architectural decisions, code review, and final implementation are my own.
Every commit was audited and verified by me before merge. That said, I am a
human.

Licensed under GPLv3. No warranty is provided; see LICENSE for full terms.
