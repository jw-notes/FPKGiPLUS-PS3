// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.
#pragma once
// USB drives the PS3 cannot read itself: NTFS (libntfs_ext by Estwald, on
// NTFS-3G) and exFAT (FatFs by ChaN). The console mounts only FAT32 drives,
// as /dev_usb000..007; FPKGi+ opens the others with the lv2 storage calls and
// mounts them inside the app:
//   /ntfs<port><partition>:   "/ntfs0a:", "/ntfs3b:" (NTFS, MBR or GPT)
//   /exfat<port>:             "/exfat1:"
// A drive keeps its name while it stays in its port, so a download queued
// onto it finds it again. core/fs sends every such path here, as it sends the
// PS4's FTP paths to usb_ftp. A background thread mounts drives as they are
// plugged in and lets go of them when they are pulled out; shutdown()
// unmounts them cleanly, which NTFS needs before a drive is unplugged.
// The XMB cannot read these drives either: a PKG on one is copied to the
// console before it is handed to the XMB.
#include <stdint.h>
#include <stdio.h>

#include <string>
#include <vector>

#include "core/fs.h"

namespace lib::usb_ext {

struct Volume {
    std::string root;   // "/ntfs0a:"
    int port = 0;       // 0..7 (/dev_usb000..007)
    std::string kind;   // "NTFS" or "exFAT"
    std::string label;  // the volume's own name, if it has one
    bool writable = false;  // false: a Windows volume left hibernated (Fast Startup), mounted read-only
};

// Starts watching the USB ports (PS3; once, before downloads start).
void start();
// Closes open files and unmounts every drive, flushing what NTFS caches.
void shutdown();
std::vector<Volume> volumes();
// True when `path` is on such a drive.
bool handles(const std::string& path);
// "USB drive 2 (NTFS)", or "" when `path` is not on one.
std::string describe(const std::string& path);

bool list(const std::string& dir, std::vector<DirEntry>& out);
bool is_dir(const std::string& path);
// A file's size; `found` says whether it exists at all (a file may be empty).
uint64_t size(const std::string& path, bool* found = nullptr);
bool read_all(const std::string& path, std::string& out, uint64_t max_bytes);
bool write_all(const std::string& path, const std::string& data);
bool make_dir(const std::string& path);
bool remove_file(const std::string& path);
bool remove_dir(const std::string& path);
// Replaces `to`; both on the same drive.
bool rename(const std::string& from, const std::string& to);
// A read-only stream with seeking; null when the file cannot be opened.
FILE* open_read(const std::string& path);
// A new file, or more at the end of one.
FILE* open_write(const std::string& path, bool append = false);
bool free_space(const std::string& path, uint64_t& bytes);

}  // namespace lib::usb_ext
