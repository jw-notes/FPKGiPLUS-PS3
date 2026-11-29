// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.
//
// FPKGi+'s own NPDRM data file (EDAT/SDAT) decrypter, by jw-notes. See
// ps3_edat.h for the layout. The AES and SHA-1 are the package reader's
// (ps3_pkg.cpp); AES-CMAC (RFC 4493) and HMAC-SHA1 (RFC 2104) are built on
// them here.

#include "store/ps3_edat.h"

#include <string.h>

#include <algorithm>

#include "store/ps3_pkg.h"

namespace store::ps3edat {

namespace {

// The format's published constants (psdevwiki.com "Keys", NPDRM section).
// Each is checked against the file before it is trusted: the title hash
// proves kOmacTitle, a block's hash proves the licence key and kDataKey,
// and (free licences only) the header hash proves kFreeLicence with
// kOmacHeader. Checked on real avatar and theme packages (2026-11-18):
// kOmacTitle, kDataKey[0] and a RAP's licence key; versions 2 and 3.
constexpr uint8_t kOmacTitle[16] = {0x9B, 0x51, 0x5F, 0xEA, 0xCF, 0x75, 0x06, 0x49,
                                    0x81, 0xAA, 0x60, 0x4D, 0x91, 0xA5, 0x4E, 0x97};
constexpr uint8_t kOmacHeader[16] = {0x6B, 0xA5, 0x29, 0x76, 0xEF, 0xDA, 0x16, 0xEF,
                                     0x3C, 0x33, 0x9F, 0xB2, 0x97, 0x1E, 0x25, 0x6B};
constexpr uint8_t kFreeLicence[16] = {0x72, 0xF9, 0x90, 0x78, 0x8F, 0x9C, 0xFF, 0x74,
                                      0x57, 0x25, 0xF0, 0x8E, 0x4C, 0x12, 0x83, 0x87};
constexpr uint8_t kSdatKey[16] = {0x0D, 0x65, 0x5E, 0xF8, 0xE6, 0x74, 0xA9, 0x8A,
                                  0xB8, 0x50, 0x5C, 0xFA, 0x7D, 0x01, 0x29, 0x33};
// When the file says its keys are encrypted (flag 0x04), both a block's
// data key and its hash key are decrypted with this: versions up to 3, and
// version 4. (Measured: the hash key uses this key too.)
constexpr uint8_t kDataKey[2][16] = {
    {0xBE, 0x95, 0x9C, 0xA8, 0x30, 0x8D, 0xEF, 0xA2, 0xE5, 0xE1, 0x80, 0xC6, 0x37, 0x12, 0xA9, 0xAE},
    {0x4C, 0xA9, 0xC1, 0x4B, 0x01, 0xC9, 0x53, 0x09, 0x96, 0x9B, 0xEC, 0x68, 0xAA, 0x0B, 0xC0, 0x81}};

// Flags (EDAT header, offset 0x80).
constexpr uint32_t kCompressed = 0x01;
constexpr uint32_t kPlainData = 0x02;      // blocks are not encrypted
constexpr uint32_t kEncryptedKeys = 0x04;  // block keys go through kDataKey
constexpr uint32_t kHashTwice = 0x10;      // HMAC-SHA1 hashes, keyed with a second AES pass
constexpr uint32_t kInterleaved = 0x20;    // each block's metadata sits just before it
constexpr uint32_t kDebug = 0x80000000;    // neither encrypted nor hashed

constexpr size_t kDataStart = 0x100;  // first block metadata

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
uint64_t be64(const uint8_t* p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }

void xor16(uint8_t* out, const uint8_t* a, const uint8_t* b) {
    for (int i = 0; i < 16; ++i) out[i] = a[i] ^ b[i];
}

// The CMAC subkey step: shift left one bit, folding in 0x87 on carry.
void double_block(uint8_t b[16]) {
    const uint8_t carry = b[0] >> 7;
    for (int i = 0; i < 15; ++i) b[i] = (uint8_t)(b[i] << 1 | b[i + 1] >> 7);
    b[15] = (uint8_t)(b[15] << 1);
    if (carry) b[15] ^= 0x87;
}

// AES-128-CBC decryption in place (whole 16-byte blocks).
void cbc_decrypt(const uint8_t key[16], const uint8_t iv_in[16], uint8_t* data, size_t size) {
    uint8_t iv[16], next[16], plain[16];
    memcpy(iv, iv_in, 16);
    for (size_t at = 0; at + 16 <= size; at += 16) {
        memcpy(next, data + at, 16);
        ps3pkg::aes128_decrypt_block(key, data + at, plain);
        xor16(data + at, plain, iv);
        memcpy(iv, next, 16);
    }
}

bool same(const uint8_t* a, const uint8_t* b, size_t size) { return memcmp(a, b, size) == 0; }

}  // namespace

void aes_cmac(const uint8_t key[16], const uint8_t* data, size_t size, uint8_t out[16]) {
    uint8_t k1[16] = {0}, k2[16];
    ps3pkg::aes128_encrypt_block(key, k1, k1);
    double_block(k1);
    memcpy(k2, k1, 16);
    double_block(k2);
    const size_t blocks = size == 0 ? 1 : (size + 15) / 16;
    const bool whole = size != 0 && size % 16 == 0;
    uint8_t x[16] = {0}, block[16];
    for (size_t i = 0; i < blocks; ++i) {
        const size_t at = i * 16;
        if (i + 1 < blocks) {
            memcpy(block, data + at, 16);
        } else {
            // The last block: XOR with K1 when whole, else padded 10..0 and XOR with K2.
            memset(block, 0, 16);
            const size_t left = size - at;
            memcpy(block, data + at, left);
            if (whole) {
                xor16(block, block, k1);
            } else {
                block[left] = 0x80;
                xor16(block, block, k2);
            }
        }
        xor16(x, x, block);
        ps3pkg::aes128_encrypt_block(key, x, x);
    }
    memcpy(out, x, 16);
}

void hmac_sha1(const uint8_t* key, size_t key_size, const uint8_t* data, size_t size, uint8_t out[20]) {
    uint8_t k[64] = {0};
    if (key_size > 64) ps3pkg::sha1(key, key_size, k);
    else memcpy(k, key, key_size);
    std::string inner(64 + size, '\0');
    for (int i = 0; i < 64; ++i) inner[i] = (char)(k[i] ^ 0x36);
    if (size) memcpy(&inner[64], data, size);
    uint8_t inner_hash[20];
    ps3pkg::sha1((const uint8_t*)inner.data(), inner.size(), inner_hash);
    uint8_t outer[64 + 20];
    for (int i = 0; i < 64; ++i) outer[i] = k[i] ^ 0x5c;
    memcpy(outer + 64, inner_hash, 20);
    ps3pkg::sha1(outer, sizeof outer, out);
}

bool read_header(const std::string& file, Header& h, std::string& problem) {
    if (file.size() < kDataStart || memcmp(file.data(), "NPD\0", 4) != 0) {
        problem = "not an NPDRM data file";
        return false;
    }
    const uint8_t* p = (const uint8_t*)file.data();
    h.version = be32(p + 4);
    h.license = be32(p + 8);
    h.type = be32(p + 12);
    h.content_id.assign((const char*)p + 16, strnlen((const char*)p + 16, 0x30));
    h.flags = be32(p + 0x80);
    h.block_size = be32(p + 0x84);
    h.file_size = be64(p + 0x88);
    if (h.version < 1 || h.version > 4) {
        problem = "unknown NPDRM version " + std::to_string(h.version);
        return false;
    }
    if (h.block_size == 0 || h.block_size > (1u << 20) || h.block_size % 16) {
        problem = "unusable block size";
        return false;
    }
    return true;
}

bool Opened::open(const Reader& read_file, uint64_t size, const std::string& file_name, const Key* licence_key,
                  std::string& problem) {
    read = read_file;
    edat_size = size;
    std::string head(kDataStart, '\0');
    if (size < kDataStart || !read(0, kDataStart, (uint8_t*)&head[0])) {
        problem = "the file is cut short";
        return false;
    }
    if (!read_header(head, header, problem)) return false;
    const uint8_t* p = (const uint8_t*)head.data();
    memcpy(iv, p + 0x40, 16);           // the blocks' IV
    memcpy(header_hash, p + 0x60, 16);  // CMAC of the first 0x60 bytes

    // The file name must be the one it was made under: CMAC of content ID + name.
    {
        std::string signed_name((const char*)p + 16, 0x30);
        signed_name += file_name;
        uint8_t mac[16];
        aes_cmac(kOmacTitle, (const uint8_t*)signed_name.data(), signed_name.size(), mac);
        if (!same(mac, p + 0x50, 16)) {
            problem = "the file name does not match the file";
            return false;
        }
    }

    // The key the blocks are made with.
    licensed = false;
    if (header.sdat()) {
        xor16(crypt_key, kSdatKey, header_hash);
    } else if (header.license == kFree) {
        // A free file is made with a key its game holds; the common free key
        // fits many. The header hash says whether it fits this one.
        memcpy(crypt_key, kFreeLicence, 16);
        uint8_t omac_key[16], mac[16];
        xor16(omac_key, crypt_key, kOmacHeader);
        aes_cmac(omac_key, p, 0x60, mac);
        if (!same(mac, header_hash, 16)) {
            problem = "it needs its game's key";
            return false;
        }
    } else if (licence_key) {
        // A licensed file's header hash is made with its game's key, not the
        // licence: the first block's hash proves the licence instead.
        memcpy(crypt_key, licence_key->data(), 16);
        licensed = true;
    } else {
        problem = "it needs a licence (RAP), and none was supplied";
        return false;
    }
    if (header.compressed()) {
        problem = "compressed NPDRM files are not supported";
        return false;
    }
    blocks = (header.file_size + header.block_size - 1) / header.block_size;
    return true;
}

bool Opened::read_block(uint64_t i, std::string& out, std::string& problem) const {
    const Header& h = header;
    const bool interleaved = (h.flags & kInterleaved) != 0;
    const uint32_t meta_size = interleaved ? 0x20 : 0x10;
    const bool hash_twice = (h.flags & kHashTwice) != 0;
    // Hash kinds: CMAC (0x10), HMAC-SHA1 cut to 0x10, or full HMAC-SHA1 (0x14).
    const size_t hash_len = hash_twice && interleaved ? 20 : 16;
    const int key_set = h.version == 4 ? 1 : 0;

    const uint64_t length = i + 1 == blocks && h.file_size % h.block_size ? h.file_size % h.block_size : h.block_size;
    const uint64_t padded = (length + 15) & ~(uint64_t)15;
    uint64_t meta_at, data_at;
    if (interleaved) {
        meta_at = kDataStart + i * (meta_size + h.block_size);
        data_at = meta_at + meta_size;
    } else {
        meta_at = kDataStart + i * meta_size;
        data_at = kDataStart + blocks * meta_size + i * h.block_size;
    }
    uint8_t meta[0x20];
    std::string block((size_t)padded, '\0');
    uint8_t* data = (uint8_t*)&block[0];
    if (i >= blocks || data_at + padded > edat_size || !read(meta_at, meta_size, meta) ||
        !read(data_at, (size_t)padded, data)) {
        problem = "the file is cut short";
        return false;
    }
    if (!(h.flags & kDebug)) {
        // The block's hash. Interleaved metadata keeps it folded: the first
        // 0x10 bytes XOR the second, then the last 4 bytes as they are.
        uint8_t expected[20] = {0};
        if (interleaved) {
            for (int j = 0; j < 16; ++j) expected[j] = meta[j] ^ meta[j + 16];
            memcpy(expected + 16, meta + 16, 4);
        } else {
            memcpy(expected, meta, 16);
        }
        // The block key: the header hash's first 12 bytes (zeros before
        // version 2) and the block number, encrypted with the crypt key.
        uint8_t block_key[16] = {0}, data_key[16], hash_key[16];
        if (h.version > 1) memcpy(block_key, header_hash, 12);
        block_key[12] = (uint8_t)(i >> 24);
        block_key[13] = (uint8_t)(i >> 16);
        block_key[14] = (uint8_t)(i >> 8);
        block_key[15] = (uint8_t)i;
        ps3pkg::aes128_encrypt_block(crypt_key, block_key, data_key);
        if (hash_twice) ps3pkg::aes128_encrypt_block(crypt_key, data_key, hash_key);
        else memcpy(hash_key, data_key, 16);
        if (h.flags & kEncryptedKeys) {
            ps3pkg::aes128_decrypt_block(kDataKey[key_set], data_key, data_key);
            ps3pkg::aes128_decrypt_block(kDataKey[key_set], hash_key, hash_key);
        }
        // The hash covers the encrypted block.
        uint8_t mac[20];
        if (hash_twice) hmac_sha1(hash_key, 16, data, (size_t)padded, mac);
        else aes_cmac(hash_key, data, (size_t)padded, mac);
        if (!same(mac, expected, hash_len)) {
            // A wrong licence shows on every block: say so rather than "damaged".
            problem = licensed ? "the licence (RAP) does not fit it, or the file is damaged"
                               : "block " + std::to_string(i) + " does not check out";
            return false;
        }
        if (!(h.flags & kPlainData)) cbc_decrypt(data_key, iv, data, (size_t)padded);
    }
    out.append(block, 0, (size_t)length);
    return true;
}

bool Opened::read_range(uint64_t offset, uint64_t length, std::string& out, std::string& problem) const {
    out.clear();
    if (offset >= header.file_size || length == 0) return true;
    length = std::min(length, header.file_size - offset);
    const uint64_t first = offset / header.block_size, last = (offset + length - 1) / header.block_size;
    std::string blocks_read;
    for (uint64_t i = first; i <= last; ++i)
        if (!read_block(i, blocks_read, problem)) return false;
    out = blocks_read.substr((size_t)(offset - first * header.block_size), (size_t)length);
    return true;
}

bool decrypt(const std::string& file, const std::string& file_name, const Key* licence_key, std::string& out,
             std::string& problem, uint64_t max_bytes) {
    out.clear();
    Opened edat;
    const Reader from_memory = [&file](uint64_t at, size_t size, uint8_t* to) {
        if (at > file.size() || size > file.size() - at) return false;
        memcpy(to, file.data() + at, size);
        return true;
    };
    if (!edat.open(from_memory, file.size(), file_name, licence_key, problem)) return false;
    if (edat.header.file_size > max_bytes) {
        problem = "the file is larger than allowed here";
        return false;
    }
    out.reserve((size_t)edat.header.file_size);
    for (uint64_t i = 0; i < edat.blocks; ++i)
        if (!edat.read_block(i, out, problem)) {
            out.clear();
            return false;
        }
    return true;
}

}  // namespace store::ps3edat
