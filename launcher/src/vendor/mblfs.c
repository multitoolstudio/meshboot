// Builds the private read-only littlefs (see mblfs.h). The files in
// littlefs/ are excluded from the normal build (platformio.ini) and only
// compiled here, with MeshBoot's configuration and symbol names.
#include "mblfs.h"
#include "littlefs/lfs.c"
#include "littlefs/lfs_util.c"
