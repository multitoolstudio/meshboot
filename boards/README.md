# Board descriptors

One launcher binary runs on every ESP32-S3 board with 16 MB flash. What
differs between boards lives here, one JSON file per board. `update.sh
bootstrap <board>` (and `update.sh board <board>`) writes the file into the
device; nothing is compiled.

| field | meaning |
|---|---|
| `name` | shown on the screen and web page |
| `chip` | must be `esp32s3` |
| `psram` | `octal`, `quad`, `none` or `any`; checked against the chip (octal PSRAM owns GPIO33-37) |
| `layout` | default partition layout: `4slot`, `3slot`, `tbeam1w` or `bigdata` (`launcher/partitions/`) |
| `button` | `pin` (active low, pull-up) and `name` of the button the menu uses; the boot button (GPIO0) always works as well |
| `display` | optional: `type` (`ssd1306` or `sh1106`, 128x64), `sda`, `scl`, optional `rst` and `addr` (7-bit I2C address, default 60 = 0x3C) |
| `power` | optional: pins driven at start, `{"pin": N, "level": 0/1}`: radio/PA enables off, display power on, fans off |
| `match`, `reject` | optional: board names as they appear in firmware file names (lower case, letters and digits only); a file naming another board gets a warning |
| `source`, `what` | notes for people; ignored by the launcher |

The launcher refuses the whole descriptor (and runs headless, driving no
pins) if any pin doesn't exist or belongs to flash, PSRAM or USB on the chip,
or if the PSRAM type doesn't match. It also runs headless if no display
answers on I2C.

**Adding a board:** copy the closest file, take the pins from the board's
Meshtastic `variant.h` (`I2C_SDA`, `I2C_SCL`, `RESET_OLED`, `VEXT_ENABLE`,
`BUTTON_PIN`, and any PA/LoRa power enable), and set `source`. Only list
`power` pins you are sure of: a wrong output pin is the one thing here that
can harm hardware. `esp32s3-generic` drives nothing and works on any
ESP32-S3 board with 16 MB flash.
