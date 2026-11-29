// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.
//
// core/usb_ext where there is nothing to mount (the host build): no path is
// ever on such a drive. The PS3's is source/platform/usb_ext_ps3.cpp.

#include "core/usb_ext.h"

namespace lib::usb_ext {

void start() {}
void shutdown() {}
std::vector<Volume> volumes() { return {}; }
bool handles(const std::string&) { return false; }
std::string describe(const std::string&) { return ""; }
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
bool free_space(const std::string&, uint64_t&) { return false; }

}  // namespace lib::usb_ext
