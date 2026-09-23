#include "drive.h"

#include <esp_partition.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include "config.h"
#include "diskio_impl.h"

namespace drive {

static constexpr uint32_t BLOCK = 4096;  // flash erase unit
static constexpr uint32_t SECT = 512;    // what USB hosts and FatFs see

static const esp_partition_t* s_part = nullptr;
static uint8_t s_cache[BLOCK];
static int32_t s_cacheBlk = -1;
static bool s_dirty = false;
static uint32_t s_lastWrite = 0;
static SemaphoreHandle_t s_mtx = nullptr;

static FATFS s_fs;
static BYTE s_pdrv = 0xFF;
static bool s_mounted = false;
static String s_root;

// --- raw layer ----------------------------------------------------------------

static bool flushLocked() {
  if (!s_dirty || s_cacheBlk < 0) return true;
  uint32_t off = (uint32_t)s_cacheBlk * BLOCK;
  bool ok = esp_partition_erase_range(s_part, off, BLOCK) == ESP_OK &&
            esp_partition_write(s_part, off, s_cache, BLOCK) == ESP_OK;
  s_dirty = !ok;  // keep the data (and report the error) rather than drop it
  vTaskDelay(1);  // an erase plus a write is long; let everything else run
  return ok;
}

static bool loadLocked(int32_t blk) {
  if (blk == s_cacheBlk) return true;
  // flushLocked() failing keeps the old block cached and dirty; the caller
  // gets an error instead of the block being silently replaced.
  if (!flushLocked()) return false;
  if (esp_partition_read(s_part, (uint32_t)blk * BLOCK, s_cache, BLOCK) != ESP_OK) {
    s_cacheBlk = -1;
    return false;
  }
  s_cacheBlk = blk;
  return true;
}

bool begin() {
  s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, DRIVE_LABEL);
  if (!s_mtx) s_mtx = xSemaphoreCreateMutex();
  return s_part != nullptr;
}

uint32_t sectorCount() { return s_part ? s_part->size / SECT : 0; }

bool readBytes(uint32_t addr, uint8_t* buf, uint32_t len) {
  if (!s_part || addr + len > s_part->size) return false;
  xSemaphoreTake(s_mtx, portMAX_DELAY);
  bool ok = true;
  while (ok && len) {
    int32_t blk = addr / BLOCK;
    uint32_t off = addr % BLOCK;
    uint32_t n = min(len, BLOCK - off);
    if (blk == s_cacheBlk)
      memcpy(buf, s_cache + off, n);
    else
      ok = esp_partition_read(s_part, addr, buf, n) == ESP_OK;
    addr += n;
    buf += n;
    len -= n;
  }
  xSemaphoreGive(s_mtx);
  return ok;
}

bool writeBytes(uint32_t addr, const uint8_t* buf, uint32_t len) {
  if (!s_part || addr + len > s_part->size) return false;
  xSemaphoreTake(s_mtx, portMAX_DELAY);
  bool ok = true;
  while (ok && len) {
    int32_t blk = addr / BLOCK;
    uint32_t off = addr % BLOCK;
    uint32_t n = min(len, BLOCK - off);
    ok = loadLocked(blk);
    if (ok && memcmp(s_cache + off, buf, n) != 0) {
      memcpy(s_cache + off, buf, n);
      s_dirty = true;
    }
    addr += n;
    buf += n;
    len -= n;
  }
  s_lastWrite = millis();
  xSemaphoreGive(s_mtx);
  return ok;
}

void flush() {
  if (!s_mtx) return;
  xSemaphoreTake(s_mtx, portMAX_DELAY);
  flushLocked();
  xSemaphoreGive(s_mtx);
}

void flushIfIdle(uint32_t idleMs) {
  if (s_dirty && millis() - s_lastWrite > idleMs) flush();
}

// --- FatFs driver ---------------------------------------------------------------

static DSTATUS d_init(unsigned char) { return s_part ? 0 : STA_NOINIT; }
static DSTATUS d_status(unsigned char) { return s_part ? 0 : STA_NOINIT; }
static DRESULT d_read(unsigned char, unsigned char* buf, uint32_t sector, unsigned count) {
  return readBytes(sector * SECT, buf, count * SECT) ? RES_OK : RES_ERROR;
}
static DRESULT d_write(unsigned char, const unsigned char* buf, uint32_t sector, unsigned count) {
  return writeBytes(sector * SECT, buf, count * SECT) ? RES_OK : RES_ERROR;
}
static DRESULT d_ioctl(unsigned char, unsigned char cmd, void* buff) {
  switch (cmd) {
    case CTRL_SYNC:
      flush();
      return RES_OK;
    case GET_SECTOR_COUNT:
      *static_cast<LBA_t*>(buff) = sectorCount();
      return RES_OK;
    case GET_SECTOR_SIZE:
      *static_cast<WORD*>(buff) = SECT;
      return RES_OK;
    case GET_BLOCK_SIZE:
      *static_cast<DWORD*>(buff) = BLOCK / SECT;
      return RES_OK;
  }
  return RES_PARERR;
}
static const ff_diskio_impl_t kImpl = {d_init, d_status, d_read, d_write, d_ioctl};

static bool registerDriver() {
  if (s_pdrv != 0xFF) return true;
  if (ff_diskio_get_drive(&s_pdrv) != ESP_OK) return false;
  ff_diskio_register(s_pdrv, &kImpl);
  s_root = String((int)s_pdrv) + ":";
  return true;
}

bool format() {
  if (!registerDriver()) return false;
  void* work = malloc(FF_MAX_SS);
  if (!work) return false;
  MKFS_PARM opt = {FM_FAT, 1, 0, 0, BLOCK};
  FRESULT r = f_mkfs(s_root.c_str(), &opt, work, FF_MAX_SS);
  free(work);
  flush();
  return r == FR_OK;
}

bool mount() {
  if (s_mounted) return true;
  if (!s_part || !registerDriver()) return false;
  FRESULT r = f_mount(&s_fs, s_root.c_str(), 1);
  if (r != FR_OK) {
    log_w("drive: mount failed (%d), formatting", r);
    if (!format()) return false;
    r = f_mount(&s_fs, s_root.c_str(), 1);
  }
  s_mounted = r == FR_OK;
  return s_mounted;
}

void unmount() {
  if (s_mounted) f_mount(nullptr, s_root.c_str(), 0);
  s_mounted = false;
  flush();
}

String path(const String& p) { return s_root + p; }

// --- helpers -----------------------------------------------------------------

bool exists(const String& p) {
  FILINFO fi;
  return f_stat(path(p).c_str(), &fi) == FR_OK;
}

// FIL carries a 4 KB sector buffer (per-file cache is enabled in the Arduino
// core), so file objects are always allocated on the heap, never the stack.
struct HeapFil {
  FIL* f = static_cast<FIL*>(calloc(1, sizeof(FIL)));
  ~HeapFil() { free(f); }
};

String readText(const String& p, size_t max) {
  HeapFil h;
  if (!h.f || f_open(h.f, path(p).c_str(), FA_READ) != FR_OK) return "";
  String s;
  char buf[64];
  UINT got = 0;
  while (s.length() < max && f_read(h.f, buf, sizeof(buf), &got) == FR_OK && got) {
    for (UINT i = 0; i < got; i++) s += buf[i];
  }
  f_close(h.f);
  return s;
}

bool writeText(const String& p, const String& text) {
  if (exists(p) && readText(p, text.length() + 2) == text) return true;
  HeapFil h;
  if (!h.f || f_open(h.f, path(p).c_str(), FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) return false;
  UINT wrote = 0;
  FRESULT r = f_write(h.f, text.c_str(), text.length(), &wrote);
  f_close(h.f);
  return r == FR_OK && wrote == text.length();
}

bool removeTree(const String& p) {
  FILINFO fi;
  if (f_stat(path(p).c_str(), &fi) != FR_OK) return true;
  if (fi.fattrib & AM_DIR) {
    FF_DIR d;
    if (f_opendir(&d, path(p).c_str()) == FR_OK) {
      std::vector<String> kids;
      FILINFO e;
      while (f_readdir(&d, &e) == FR_OK && e.fname[0]) kids.push_back(p + "/" + e.fname);
      f_closedir(&d);
      for (auto& k : kids) removeTree(k);
    }
  }
  return f_unlink(path(p).c_str()) == FR_OK;
}

uint32_t freeBytes() {
  DWORD clusters = 0;
  FATFS* fs = nullptr;
  if (f_getfree(s_root.c_str(), &clusters, &fs) != FR_OK || !fs) return 0;
  return clusters * fs->csize * SECT;
}

FileSource::FileSource(const String& p) {
  fil = static_cast<FIL*>(calloc(1, sizeof(FIL)));
  opened = fil && f_open(fil, path(p).c_str(), FA_READ) == FR_OK;
}
FileSource::~FileSource() {
  if (opened) f_close(fil);
  free(fil);
}
uint32_t FileSource::size() { return opened ? f_size(fil) : 0; }
bool FileSource::read(uint32_t off, uint8_t* buf, uint32_t len) {
  if (!opened || f_lseek(fil, off) != FR_OK) return false;
  UINT got = 0;
  return f_read(fil, buf, len, &got) == FR_OK && got == len;
}

}  // namespace drive
