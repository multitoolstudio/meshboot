#!/usr/bin/env python3
"""Turn ESP-IDF's bootloader_override example into the MeshBoot bootloader.

    python3 patch_bootloader.py <copy-of-bootloader_override>

The only behavioural change: on a cold start (power-on or the RST button)
the bootloader always starts the launcher in the "factory" partition. Every
other reset - software restart, watchdog, deep-sleep wake, brownout - keeps
following otadata, so a firmware's own reboots stay inside that firmware.
"""
import pathlib
import sys

ANCHOR = "    return bootloader_utility_get_selected_boot_partition(bs);"
REPLACEMENT = """    int selected = bootloader_utility_get_selected_boot_partition(bs);

    // MeshBoot: a cold start always opens the launcher (factory partition).
    // Software resets, watchdog resets and deep-sleep wakes keep running
    // whatever otadata selects, i.e. the firmware that was already running.
    if (esp_rom_get_reset_reason(0) == RESET_REASON_CHIP_POWER_ON &&
        bs->factory.offset != 0) {
        ESP_LOGI(TAG, "MeshBoot: power-on reset, starting launcher");
        return FACTORY_INDEX;
    }
    return selected;"""
INCLUDE_AFTER = '#include "bootloader_common.h"'
INCLUDE = '#include "bootloader_common.h"\n#include "esp_rom_sys.h"'
MARK = "MeshBoot: a cold start"


def main(root):
    src = pathlib.Path(root) / "bootloader_components/main/bootloader_start.c"
    text = src.read_text()
    if MARK in text:
        print("already patched")
        return 0
    if ANCHOR not in text or INCLUDE_AFTER not in text:
        print("ERROR: this ESP-IDF version's bootloader_start.c looks different from the one\n"
              "this patch was written for (IDF 5.x). Apply the change by hand: in\n"
              "select_partition_number(), return FACTORY_INDEX when\n"
              "esp_rom_get_reset_reason(0) == RESET_REASON_CHIP_POWER_ON.")
        return 1
    text = text.replace(ANCHOR, REPLACEMENT).replace(INCLUDE_AFTER, INCLUDE, 1)
    text = text.replace('esp_rom_printf("[%s] %s\\n", TAG, CONFIG_EXAMPLE_BOOTLOADER_WELCOME_MESSAGE);',
                        'esp_rom_printf("[%s] MeshBoot bootloader\\n", TAG);')
    src.write_text(text)
    print("patched", src)
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(2)
    sys.exit(main(sys.argv[1]))
