#pragma once

#define MESHBOOT_VERSION "1.1.1"

// Board pins are not compiled in: they come from the board descriptor that
// update.sh writes (boards/*.json, read by board.cpp).

// ---------------------------------------------------------------------------
// Partition labels owned by the launcher. Every other data partition (except
// otadata/phy/coredump) is "workspace" and gets swapped per profile.
// ---------------------------------------------------------------------------
#define STORE_LABEL     "lstore"
#define DRIVE_LABEL     "drive"
#define STORE_MOUNT     "/lstore"

// ---------------------------------------------------------------------------
// Behaviour
// ---------------------------------------------------------------------------
#define AUTOBOOT_MS         5000   // countdown before booting the last profile
#define NOTICE_MS           30000  // start-up notices close by themselves after this
#define LONG_PRESS_MS       700    // hold at least this long to select
#define DISPLAY_WAIT_MS     1000   // how long a display may take to answer after power-up
#define AP_SSID_PREFIX      "MeshBoot-"
// Only for a board with neither a display nor a descriptor (i.e. not
// installed with update.sh): there's no other way to tell anyone a password.
#define AP_FALLBACK_PASSWORD "meshboot"
#define MAX_PROFILES        24
#define MAX_NAME_LEN        40

// Present only in the launcher binary; lets the installer refuse to put the
// launcher itself into a firmware slot.
#define LAUNCHER_MARKER     "meshboot-launcher-image-7f3a"  // lower case
