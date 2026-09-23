#pragma once
// MeshBoot's private copy of littlefs (v2.11.3, unmodified, in littlefs/).
//
// It is compiled read-only and with every public symbol renamed, so it can
// neither write to a firmware's filesystem nor clash with (or depend on the
// struct layout of) the littlefs build inside the Arduino core, which the
// launcher uses separately for its own lstore partition.
#define LFS_READONLY
#define LFS_NO_ASSERT  // a damaged filesystem must return an error, not abort
#define LFS_NO_DEBUG
#define LFS_NO_WARN
#define LFS_NO_ERROR

#define lfs_crc mb_lfs_crc
#define lfs_dir_close mb_lfs_dir_close
#define lfs_dir_open mb_lfs_dir_open
#define lfs_dir_read mb_lfs_dir_read
#define lfs_dir_rewind mb_lfs_dir_rewind
#define lfs_dir_seek mb_lfs_dir_seek
#define lfs_dir_tell mb_lfs_dir_tell
#define lfs_file_close mb_lfs_file_close
#define lfs_file_open mb_lfs_file_open
#define lfs_file_opencfg mb_lfs_file_opencfg
#define lfs_file_read mb_lfs_file_read
#define lfs_file_rewind mb_lfs_file_rewind
#define lfs_file_seek mb_lfs_file_seek
#define lfs_file_size mb_lfs_file_size
#define lfs_file_tell mb_lfs_file_tell
#define lfs_fs_size mb_lfs_fs_size
#define lfs_fs_stat mb_lfs_fs_stat
#define lfs_fs_traverse mb_lfs_fs_traverse
#define lfs_getattr mb_lfs_getattr
#define lfs_mount mb_lfs_mount
#define lfs_stat mb_lfs_stat
#define lfs_unmount mb_lfs_unmount

#include "littlefs/lfs.h"
