// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.
//
// The PS3 build's core/usb_ftp: never enabled. On the PS4, USB drives inside
// the app sandbox are reached through GoldHEN's FTP server (usb_ftp.cpp); the
// PS3 opens /dev_usbNNN directly, so every path goes to the file system.

#include "core/usb_ftp.h"

namespace lib::usb_ftp {

void enable(const std::string&, const std::string&) {}
bool enabled() { return false; }
bool handles(const std::string&) { return false; }
std::string address() { return ""; }
bool reachable() { return false; }
int answering() { return 0; }
bool list(const std::string&, std::vector<DirEntry>&) { return false; }
bool is_dir(const std::string&) { return false; }
uint64_t size(const std::string&, bool* found) {
    if (found) *found = false;
    return 0;
}
bool read_all(const std::string&, std::string&, uint64_t) { return false; }
bool write_all(const std::string&, const std::string&) { return false; }
bool make_dir(const std::string&) { return false; }
bool remove_file(const std::string&) { return false; }
bool remove_dir(const std::string&) { return false; }
bool rename(const std::string&, const std::string&) { return false; }
FILE* open_read(const std::string&) { return nullptr; }
FILE* open_write(const std::string&, bool) { return nullptr; }

}  // namespace lib::usb_ftp
