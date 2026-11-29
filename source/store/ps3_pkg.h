// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.
//
// PS3 packages (.pkg): reading the header, metadata and file table, and single
// entries such as PARAM.SFO (a package's title and version). Installing is the
// console's own job (store/ps3_install_task.*). The layout is the documented
// PKG format (psdevwiki.com "PKG files"), as RPCS3 and the PC package tools
// read it.
//
// The data area is encrypted with AES-128 in counter mode (finalized
// packages) or with a SHA-1 keystream (debug packages, most homebrew).
#pragma once
#include <stdint.h>

#include <functional>
#include <string>
#include <vector>

namespace store::ps3pkg {

struct Entry {
    std::string name;     // relative path, "USRDIR/EBOOT.BIN"
    uint64_t offset = 0;  // from the start of the data area
    uint64_t size = 0;
    uint32_t flags = 0;
    bool folder() const { return (flags & 0xFF) == 0x04 || (flags & 0xFF) == 0x12; }
    // Entries of PS1 and PSP classics that use the PSP package key (their
    // file table always does: Info::platform 2).
    bool psp_key() const { return (flags & 0x10000000) != 0; }
};

struct Info {
    std::string content_id;   // "EP0102-NPEB00026_00-1942XXXXX0123456"
    std::string install_dir;  // the folder the package names, if any (some DLC)
    bool debug = false;       // a debug (non-finalized) package
    uint16_t platform = 0;    // 1 PS3, 2 PSP/PS Vita
    uint32_t content_type = 0;
    uint64_t data_offset = 0, data_size = 0;
    uint8_t iv[16] = {};      // the counter's start (finalized packages)
    uint8_t digest[16] = {};  // the keystream's seed (debug packages)
    std::vector<Entry> entries;

    // The folder under /dev_hdd0/game it installs to: "NPEB00026".
    std::string title_folder() const;
    // Total bytes of the files.
    uint64_t file_bytes() const;
};

// Where a package is read from: `size` bytes at `offset` into `out`. A file
// on disk, or a package on the web read with range requests.
using Reader = std::function<bool(uint64_t offset, size_t size, uint8_t* out)>;

// Reads the header, metadata and decrypted file table. False with `problem`.
bool read_info(const std::string& path, Info& info, std::string& problem);
// The same from a reader; `package_size` is the whole package's size.
bool read_info(const Reader& read, uint64_t package_size, Info& info, std::string& problem);

// The decrypted contents of the entry called `name` (at most `max_bytes`).
bool read_entry(const std::string& path, const Info& info, const std::string& name, std::string& out,
                uint64_t max_bytes = 1 << 20);
// Part of an entry: `length` bytes from `offset` into it (fewer at its end).
bool read_entry_part(const Reader& read, const Info& info, const Entry& entry, uint64_t offset, uint64_t length,
                     std::string& out);

// The package's PARAM.SFO, if it has one.
bool read_sfo(const std::string& path, std::string& out);

// The ciphers, exposed for the regression tests.
void aes128_encrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
void aes128_decrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
void sha1(const uint8_t* data, size_t size, uint8_t out[20]);
// XORs `data`, which starts `offset` bytes into the data area, with the
// package's keystream: encrypts and decrypts alike.
void crypt(const Info& info, bool psp_key, uint64_t offset, uint8_t* data, size_t size);

}  // namespace store::ps3pkg
