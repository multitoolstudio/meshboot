#!/usr/bin/env bash
# Boot a flash image in Espressif's ESP32-S3 emulator and capture the log.
#
#   run_qemu.sh image.bin [seconds] [log]      (defaults: 240 s, image.log)
#
# Needs Espressif's QEMU fork (github.com/espressif/qemu releases,
# qemu-xtensa-softmmu-*-x86_64-linux-gnu.tar.xz; Debian/Ubuntu also need
# libslirp0). Point QEMU at it if it isn't on PATH:
#   QEMU=/path/to/qemu/bin/qemu-system-xtensa run_qemu.sh image.bin
#
# The emulator writes back into image.bin, so copy it first if you need the
# original again. Known limits: no USB, no I2C display (expect i2cWrite
# errors), GPIO0 reads as pressed (use the esp32s3_emu build), and the task
# watchdog is NOT enforced. QEMU also segfaults when the guest erases the
# second otadata sector: blank otadata between runs (see AGENTS/AGENT_BRIEF.md).
set -euo pipefail
img="${1:?usage: run_qemu.sh image.bin [seconds] [log]}"
secs="${2:-240}"
log="${3:-${img%.bin}.log}"
qemu="${QEMU:-qemu-system-xtensa}"
timeout "$secs" "$qemu" -nographic -monitor none -machine esp32s3 -m 8M \
  -drive "file=$img,if=mtd,format=raw" -serial "file:$log" < /dev/null > /dev/null 2>&1 || true
grep -a -v -e "i2cWrite" -e "^\s*$" "$log" | grep -a -E "E \(|\[E\]|SELFTEST|Guru|rst:0x|abort|panic" || true
echo "(full log: $log)"
