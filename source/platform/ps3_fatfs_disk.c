// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.
//
// FatFs's disk layer on the PS3 (for exFAT USB drives): FatFs drive N is
// USB port N (/dev_usb00N). Sectors go through libntfs_ext's PS3 storage
// functions (third_party/libntfs_ext/source/ps3_io.c), which open the drive
// with the lv2 storage calls and handle buffer alignment; the drive's sector
// size and count come from sys_storage_get_device_info. Callers hold the
// lock in core/usb_ext_ps3.cpp.

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "ff.h"
#include "diskio.h"
#include "storage.h"

// libntfs_ext's PS3 sector access (ps3_io.c); not in its public header.
typedef uint32_t sec_t;
extern bool PS3_NTFS_Startup(uint64_t id, int fd);
extern bool PS3_NTFS_ReadSectors(int fd, sec_t sector, sec_t count, void* buffer);
extern bool PS3_NTFS_WriteSectors(int fd, sec_t sector, sec_t count, const void* buffer);

// The lv2 storage device of each USB port, as ps3_io.c numbers them.
static const uint64_t kUsbDevice[8] = {0x010300000000000AULL, 0x010300000000000BULL, 0x010300000000000CULL,
                                       0x010300000000000DULL, 0x010300000000000EULL, 0x010300000000000FULL,
                                       0x010300000000001FULL, 0x0103000000000020ULL};

static DSTATUS g_status[8] = {STA_NOINIT, STA_NOINIT, STA_NOINIT, STA_NOINIT,
                              STA_NOINIT, STA_NOINIT, STA_NOINIT, STA_NOINIT};
static uint32_t g_sector_size[8];
static uint64_t g_sector_count[8];

DSTATUS disk_status(BYTE pdrv) { return pdrv < 8 ? g_status[pdrv] : STA_NOINIT; }

DSTATUS disk_initialize(BYTE pdrv) {
    if (pdrv >= 8) return STA_NOINIT;
    device_info_t info;
    info.sector_size = 0;
    info.total_sectors = 0;
    if (sys_storage_get_device_info(kUsbDevice[pdrv], &info) != 0 || info.sector_size < FF_MIN_SS ||
        info.sector_size > FF_MAX_SS || (info.sector_size & (info.sector_size - 1)) ||
        !PS3_NTFS_Startup(kUsbDevice[pdrv], pdrv)) {
        g_status[pdrv] = STA_NOINIT | STA_NODISK;
        return g_status[pdrv];
    }
    g_sector_size[pdrv] = info.sector_size;
    g_sector_count[pdrv] = info.total_sectors;
    g_status[pdrv] = 0;
    return 0;
}

// The storage calls take 32-bit sector numbers: 2 TB at 512-byte sectors.
static int in_range(BYTE pdrv, LBA_t sector, UINT count) {
    return pdrv < 8 && !(g_status[pdrv] & STA_NOINIT) && count > 0 && (uint64_t)sector + count <= 0xFFFFFFFFull &&
           (g_sector_count[pdrv] == 0 || (uint64_t)sector + count <= g_sector_count[pdrv]);
}

DRESULT disk_read(BYTE pdrv, BYTE* buff, LBA_t sector, UINT count) {
    if (!in_range(pdrv, sector, count)) return RES_PARERR;
    return PS3_NTFS_ReadSectors(pdrv, (sec_t)sector, (sec_t)count, buff) ? RES_OK : RES_ERROR;
}

DRESULT disk_write(BYTE pdrv, const BYTE* buff, LBA_t sector, UINT count) {
    if (!in_range(pdrv, sector, count)) return RES_PARERR;
    return PS3_NTFS_WriteSectors(pdrv, (sec_t)sector, (sec_t)count, buff) ? RES_OK : RES_ERROR;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void* buff) {
    if (pdrv >= 8 || (g_status[pdrv] & STA_NOINIT)) return RES_NOTRDY;
    switch (cmd) {
        case CTRL_SYNC: return RES_OK;  // writes go straight to the drive
        case GET_SECTOR_SIZE: *(WORD*)buff = (WORD)g_sector_size[pdrv]; return RES_OK;
        case GET_SECTOR_COUNT: *(LBA_t*)buff = (LBA_t)g_sector_count[pdrv]; return RES_OK;
        case GET_BLOCK_SIZE: *(DWORD*)buff = 1; return RES_OK;
        default: return RES_PARERR;
    }
}

// Times for new and changed files: the console's local time.
DWORD get_fattime(void) {
    const time_t now = time(NULL);
    struct tm t;
    if (now == (time_t)-1 || !localtime_r(&now, &t) || t.tm_year < 80) return (DWORD)(1 << 21 | 1 << 16);  // 1980-01-01
    return (DWORD)(t.tm_year - 80) << 25 | (DWORD)(t.tm_mon + 1) << 21 | (DWORD)t.tm_mday << 16 |
           (DWORD)t.tm_hour << 11 | (DWORD)t.tm_min << 5 | (DWORD)(t.tm_sec / 2);
}

// Forgets a port's drive (it was unplugged or is no longer used).
void ps3_fatfs_disk_forget(BYTE pdrv) {
    if (pdrv < 8) g_status[pdrv] = STA_NOINIT;
}

// A port's sector size in bytes, or 0 when no drive answers there.
uint32_t ps3_usb_sector_size(int port) {
    if (port < 0 || port >= 8) return 0;
    device_info_t info;
    info.sector_size = 0;
    if (sys_storage_get_device_info(kUsbDevice[port], &info) != 0) return 0;
    return info.sector_size;
}
