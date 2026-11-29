// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.
//
// NPDRM data files (EDAT and SDAT): FPKGi+'s own decrypter, written by
// jw-notes from the public description of the format (psdevwiki.com "EDAT
// files" / "NPDRM"). It is used to show what an avatar or theme looks like:
// those packages keep their picture in an EDAT (an avatar's image, a theme's
// .p3t with its preview).
//
// A file is a 0x80-byte NPD header (magic, version, licence type, content ID,
// IV, title hash, header hash), a 0x10-byte EDAT header (flags, block size,
// file size), block metadata (hashes) and the AES-128-CBC encrypted blocks.
// Every key is checked against a hash in the file before anything is
// decrypted: the title hash (the format's key), the header hash (the licence
// key) and each block's hash (the data).
#pragma once
#include <stdint.h>

#include <array>
#include <functional>
#include <string>

namespace store::ps3edat {

using Key = std::array<uint8_t, 16>;

enum License : uint32_t { kNetwork = 1, kLocal = 2, kFree = 3 };

struct Header {
    uint32_t version = 0;
    uint32_t license = 0;
    uint32_t type = 0;
    std::string content_id;
    uint32_t flags = 0;
    uint32_t block_size = 0;
    uint64_t file_size = 0;
    bool sdat() const { return (flags & 0x01000000) != 0; }
    bool compressed() const { return (flags & 0x01) != 0; }
};

// Reads the NPD and EDAT headers. False with `problem` when it is not one.
bool read_header(const std::string& file, Header& header, std::string& problem);

// Where the encrypted file is read from: `size` bytes at `offset`.
using Reader = std::function<bool(uint64_t offset, size_t size, uint8_t* out)>;

// An EDAT whose header and key have checked out, read a block at a time:
// only the blocks asked for are read (a theme's preview without the rest).
struct Opened {
    Header header;
    uint64_t blocks = 0;
    // `file_name` is the name it is stored under (the title hash covers it).
    // `licence_key` is the key a RAP gives (license::rap_to_key); a free or
    // SDAT file needs none.
    bool open(const Reader& read, uint64_t edat_size, const std::string& file_name, const Key* licence_key,
              std::string& problem);
    // Appends block `index`, checked and decrypted, to `out`.
    bool read_block(uint64_t index, std::string& out, std::string& problem) const;
    // `length` decrypted bytes from `offset` (fewer at the end).
    bool read_range(uint64_t offset, uint64_t length, std::string& out, std::string& problem) const;

private:
    Reader read;
    uint64_t edat_size = 0;
    bool licensed = false;
    uint8_t iv[16] = {}, header_hash[16] = {}, crypt_key[16] = {};
};

// The whole decrypted contents of an EDAT or SDAT held in `file` (at most
// `max_bytes`).
bool decrypt(const std::string& file, const std::string& file_name, const Key* licence_key, std::string& out,
             std::string& problem, uint64_t max_bytes = 32 << 20);

// The primitives, exposed for the regression tests.
void aes_cmac(const uint8_t key[16], const uint8_t* data, size_t size, uint8_t out[16]);
void hmac_sha1(const uint8_t* key, size_t key_size, const uint8_t* data, size_t size, uint8_t out[20]);

}  // namespace store::ps3edat
