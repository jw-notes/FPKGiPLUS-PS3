// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.
//
// See ps3_pkg.h. Header (big-endian):
//   0x00 "\x7FPKG"          0x04 revision (0x8000: finalized)
//   0x06 platform (1: PS3)  0x08 metadata offset, count, size (3 x u32)
//   0x14 entry count        0x18 total size (u64)
//   0x20 data offset (u64)  0x28 data size (u64)
//   0x30 content ID (48)    0x60 digest (16)   0x70 counter start (16)
// The data area starts with the entry table, 32 bytes an entry: name offset,
// name size (u32), data offset, data size (u64, from the data area), flags.

#include "store/ps3_pkg.h"

#include <stdio.h>
#include <string.h>
#include <sys/types.h>

#include <algorithm>

#include "core/fs.h"
#include "core/log.h"

namespace store::ps3pkg {

namespace {

// The package keys every PS3 package tool uses (RPCS3, PKGi, PkgView ...).
const uint8_t kPs3Key[16] = {0x2E, 0x7B, 0x71, 0xD7, 0xC9, 0xC9, 0xA1, 0x4E,
                             0xA3, 0x22, 0x1F, 0x18, 0x88, 0x28, 0xB8, 0xF8};
const uint8_t kPspKey[16] = {0x07, 0xF2, 0xC6, 0x82, 0x90, 0xB5, 0x0D, 0x2C,
                             0x33, 0x81, 0x8D, 0x70, 0x9B, 0x60, 0xE6, 0x2B};

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
uint64_t be64(const uint8_t* p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }
void put_be32(uint8_t* p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = (uint8_t)v; }
void put_be64(uint8_t* p, uint64_t v) { put_be32(p, (uint32_t)(v >> 32)); put_be32(p + 4, (uint32_t)v); }

// ---- AES-128, encryption only (all counter mode needs), with T-tables. ----

uint8_t rotl8(uint8_t x, int s) { return (uint8_t)(x << s | x >> (8 - s)); }
uint8_t xtime(uint8_t x) { return (uint8_t)(x << 1 ^ (x & 0x80 ? 0x1B : 0)); }

struct Tables {
    uint8_t sbox[256];
    uint32_t te[4][256];
    Tables() {
        // The S-box from the multiplicative inverse and the affine transform.
        uint8_t p = 1, q = 1;
        do {
            p = (uint8_t)(p ^ (uint8_t)(p << 1) ^ (p & 0x80 ? 0x1B : 0));
            q ^= (uint8_t)(q << 1);
            q ^= (uint8_t)(q << 2);
            q ^= (uint8_t)(q << 4);
            if (q & 0x80) q ^= 0x09;
            sbox[p] = (uint8_t)(q ^ rotl8(q, 1) ^ rotl8(q, 2) ^ rotl8(q, 3) ^ rotl8(q, 4) ^ 0x63);
        } while (p != 1);
        sbox[0] = 0x63;
        for (int i = 0; i < 256; ++i) {
            const uint8_t s = sbox[i], s2 = xtime(s), s3 = (uint8_t)(s2 ^ s);
            const uint32_t t = (uint32_t)s2 << 24 | (uint32_t)s << 16 | (uint32_t)s << 8 | s3;
            te[0][i] = t;
            te[1][i] = t >> 8 | t << 24;
            te[2][i] = t >> 16 | t << 16;
            te[3][i] = t >> 24 | t << 8;
        }
    }
};
const Tables g_tables;

struct Aes128 {
    uint32_t rk[44];
    explicit Aes128(const uint8_t key[16]) {
        const uint8_t* s = g_tables.sbox;
        for (int i = 0; i < 4; ++i) rk[i] = be32(key + 4 * i);
        uint8_t rcon = 1;
        for (int i = 4; i < 44; ++i) {
            uint32_t t = rk[i - 1];
            if (i % 4 == 0) {
                t = (uint32_t)s[t >> 16 & 0xFF] << 24 | (uint32_t)s[t >> 8 & 0xFF] << 16 |
                    (uint32_t)s[t & 0xFF] << 8 | s[t >> 24];
                t ^= (uint32_t)rcon << 24;
                rcon = xtime(rcon);
            }
            rk[i] = rk[i - 4] ^ t;
        }
    }
    void encrypt(const uint8_t in[16], uint8_t out[16]) const {
        const auto& T = g_tables.te;
        const uint8_t* S = g_tables.sbox;
        uint32_t s0 = be32(in) ^ rk[0], s1 = be32(in + 4) ^ rk[1], s2 = be32(in + 8) ^ rk[2], s3 = be32(in + 12) ^ rk[3];
        for (int r = 1; r < 10; ++r) {
            const uint32_t* k = rk + 4 * r;
            const uint32_t t0 = T[0][s0 >> 24] ^ T[1][s1 >> 16 & 0xFF] ^ T[2][s2 >> 8 & 0xFF] ^ T[3][s3 & 0xFF] ^ k[0];
            const uint32_t t1 = T[0][s1 >> 24] ^ T[1][s2 >> 16 & 0xFF] ^ T[2][s3 >> 8 & 0xFF] ^ T[3][s0 & 0xFF] ^ k[1];
            const uint32_t t2 = T[0][s2 >> 24] ^ T[1][s3 >> 16 & 0xFF] ^ T[2][s0 >> 8 & 0xFF] ^ T[3][s1 & 0xFF] ^ k[2];
            const uint32_t t3 = T[0][s3 >> 24] ^ T[1][s0 >> 16 & 0xFF] ^ T[2][s1 >> 8 & 0xFF] ^ T[3][s2 & 0xFF] ^ k[3];
            s0 = t0; s1 = t1; s2 = t2; s3 = t3;
        }
        const uint32_t* k = rk + 40;
        auto last = [&](uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t key) {
            return ((uint32_t)S[a >> 24] << 24 | (uint32_t)S[b >> 16 & 0xFF] << 16 | (uint32_t)S[c >> 8 & 0xFF] << 8 |
                    S[d & 0xFF]) ^ key;
        };
        put_be32(out, last(s0, s1, s2, s3, k[0]));
        put_be32(out + 4, last(s1, s2, s3, s0, k[1]));
        put_be32(out + 8, last(s2, s3, s0, s1, k[2]));
        put_be32(out + 12, last(s3, s0, s1, s2, k[3]));
    }
};

// ---- SHA-1 ----

uint32_t rotl32(uint32_t x, int s) { return x << s | x >> (32 - s); }

void sha1_block(uint32_t h[5], const uint8_t* block) {
    uint32_t w[80];
    for (int i = 0; i < 16; ++i) w[i] = be32(block + 4 * i);
    for (int i = 16; i < 80; ++i) w[i] = rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; ++i) {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6; }
        const uint32_t t = rotl32(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rotl32(b, 30); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

bool valid_name(const std::string& name) {
    if (name.empty() || name[0] == '/' || name.find('\\') != std::string::npos) return false;
    size_t start = 0;
    while (start <= name.size()) {
        const size_t end = std::min(name.find('/', start), name.size());
        const std::string part = name.substr(start, end - start);
        if (part.empty() || part == "." || part == "..") return false;
        start = end + 1;
    }
    return true;
}

bool read_at(FILE* file, uint64_t at, void* out, size_t size) {
    return fseeko(file, (off_t)at, SEEK_SET) == 0 && fread(out, 1, size, file) == size;
}

std::string c_string(const uint8_t* p, size_t size) {
    size_t n = 0;
    while (n < size && p[n]) ++n;
    return std::string((const char*)p, n);
}

}  // namespace

void aes128_encrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
    Aes128(key).encrypt(in, out);
}

void aes128_decrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
    const Aes128 aes(key);
    uint8_t s[16], inverse[256];
    memcpy(s, in, 16);
    for (int i = 0; i < 256; ++i) inverse[g_tables.sbox[i]] = (uint8_t)i;
    auto add = [&](int round) {
        for (int i = 0; i < 16; ++i) s[i] ^= (uint8_t)(aes.rk[round * 4 + i / 4] >> (24 - 8 * (i % 4)));
    };
    auto mul = [](uint8_t a, uint8_t b) {
        uint8_t result = 0;
        for (; b; b >>= 1, a = xtime(a)) if (b & 1) result ^= a;
        return result;
    };
    add(10);
    for (int round = 9; round >= 0; --round) {
        uint8_t t[16];
        memcpy(t, s, 16);
        for (int col = 0; col < 4; ++col)
            for (int row = 0; row < 4; ++row) s[4*col+row] = inverse[t[4*((col-row+4)%4)+row]];
        add(round);
        if (!round) break;
        for (int col = 0; col < 4; ++col) {
            const uint8_t* p = s + 4*col;
            const uint8_t a = p[0], b = p[1], c = p[2], d = p[3];
            s[4*col]   = mul(a,14) ^ mul(b,11) ^ mul(c,13) ^ mul(d,9);
            s[4*col+1] = mul(a,9) ^ mul(b,14) ^ mul(c,11) ^ mul(d,13);
            s[4*col+2] = mul(a,13) ^ mul(b,9) ^ mul(c,14) ^ mul(d,11);
            s[4*col+3] = mul(a,11) ^ mul(b,13) ^ mul(c,9) ^ mul(d,14);
        }
    }
    memcpy(out, s, 16);
}

void sha1(const uint8_t* data, size_t size, uint8_t out[20]) {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    size_t done = 0;
    for (; size - done >= 64; done += 64) sha1_block(h, data + done);
    uint8_t tail[128] = {};
    const size_t rest = size - done;
    memcpy(tail, data + done, rest);
    tail[rest] = 0x80;
    const size_t blocks = rest + 9 > 64 ? 2 : 1;
    put_be64(tail + blocks * 64 - 8, (uint64_t)size * 8);
    for (size_t i = 0; i < blocks; ++i) sha1_block(h, tail + 64 * i);
    for (int i = 0; i < 5; ++i) put_be32(out + 4 * i, h[i]);
}

void crypt(const Info& info, bool psp_key, uint64_t offset, uint8_t* data, size_t size) {
    uint64_t block = offset / 16;
    size_t skip = (size_t)(offset % 16), done = 0;
    uint8_t stream[20];
    if (info.debug) {
        // SHA-1 of the digest's halves, each twice, and the block number.
        uint8_t seed[64] = {};
        memcpy(seed, info.digest, 8);
        memcpy(seed + 8, info.digest, 8);
        memcpy(seed + 16, info.digest + 8, 8);
        memcpy(seed + 24, info.digest + 8, 8);
        while (done < size) {
            put_be64(seed + 56, block++);
            sha1(seed, sizeof seed, stream);
            const size_t n = std::min<size_t>(16 - skip, size - done);
            for (size_t i = 0; i < n; ++i) data[done + i] ^= stream[skip + i];
            done += n;
            skip = 0;
        }
        return;
    }
    const Aes128 aes(psp_key ? kPspKey : kPs3Key);
    const uint64_t high = be64(info.iv), low = be64(info.iv + 8);
    uint8_t counter[16];
    while (done < size) {
        const uint64_t lo = low + block;
        put_be64(counter, high + (lo < low ? 1 : 0));
        put_be64(counter + 8, lo);
        ++block;
        aes.encrypt(counter, stream);
        const size_t n = std::min<size_t>(16 - skip, size - done);
        for (size_t i = 0; i < n; ++i) data[done + i] ^= stream[skip + i];
        done += n;
        skip = 0;
    }
}

std::string Info::title_folder() const {
    if (!install_dir.empty()) return install_dir;
    return content_id.size() >= 16 ? content_id.substr(7, 9) : std::string();
}

uint64_t Info::file_bytes() const {
    uint64_t total = 0;
    for (const auto& e : entries) if (!e.folder()) total += e.size;
    return total;
}

bool read_info(const std::string& path, Info& info, std::string& problem) {
    info = Info();
    FILE* file = lib::open_file(path, "rb");
    if (!file) {
        problem = "The package could not be opened.";
        return false;
    }
    const bool ok = read_info([file](uint64_t at, size_t size, uint8_t* out) { return read_at(file, at, out, size); },
                              lib::file_size(path), info, problem);
    fclose(file);
    return ok;
}

bool read_info(const Reader& read, uint64_t file_size, Info& info, std::string& problem) {
    info = Info();
    uint8_t h[0x80];
    bool ok = false;
    do {
        if (!read(0, sizeof h, h) || memcmp(h, "\x7FPKG", 4) != 0) {
            problem = "This is not a PS3 package.";
            break;
        }
        info.debug = (h[4] & 0x80) == 0;
        info.platform = (uint16_t)(h[6] << 8 | h[7]);
        const uint32_t meta_offset = be32(h + 0x08), meta_count = be32(h + 0x0C), meta_size = be32(h + 0x10);
        const uint32_t count = be32(h + 0x14);
        info.data_offset = be64(h + 0x20);
        info.data_size = be64(h + 0x28);
        info.content_id = c_string(h + 0x30, 0x30);
        memcpy(info.digest, h + 0x60, 16);
        memcpy(info.iv, h + 0x70, 16);
        if (info.data_offset < sizeof h || info.data_offset + info.data_size > file_size ||
            (uint64_t)count * 32 > info.data_size || count > 1000000) {
            problem = "The package is damaged or incomplete.";
            break;
        }
        // Metadata: (id, size, data) records.
        if (meta_size && meta_size <= 0x10000 && meta_offset + (uint64_t)meta_size <= file_size) {
            std::vector<uint8_t> meta(meta_size);
            if (read(meta_offset, meta_size, meta.data())) {
                size_t at = 0;
                for (uint32_t i = 0; i < meta_count && at + 8 <= meta.size(); ++i) {
                    const uint32_t id = be32(&meta[at]), size = be32(&meta[at + 4]);
                    at += 8;
                    if (size > meta.size() - at) break;
                    if (id == 0x02 && size >= 4) info.content_type = be32(&meta[at]);
                    if (id == 0x0A && size > 8) info.install_dir = c_string(&meta[at + 8], size - 8);
                    at += size;
                }
            }
        }
        std::vector<uint8_t> table((size_t)count * 32);
        if (count && !read(info.data_offset, table.size(), table.data())) {
            problem = "The package is damaged or incomplete.";
            break;
        }
        // PSP-platform packages (PS1 Classics and PSP games and minis, the
        // same packages the PSP and Vita take) encrypt the file table with
        // the PSP key; their entries then use either key (Entry::psp_key).
        // Seen on NoPayStation's NPUI94508 and NPUZ00104 (2026-11-18).
        crypt(info, info.platform == 2, 0, table.data(), table.size());
        info.entries.reserve(count);
        bool bad = false;
        for (uint32_t i = 0; i < count && !bad; ++i) {
            const uint8_t* e = &table[(size_t)i * 32];
            Entry entry;
            const uint32_t name_offset = be32(e), name_size = be32(e + 4);
            entry.offset = be64(e + 8);
            entry.size = be64(e + 16);
            entry.flags = be32(e + 24);
            if (name_size == 0 || name_size > 1024 || (uint64_t)name_offset + name_size > info.data_size ||
                entry.offset > info.data_size || entry.size > info.data_size - entry.offset) {
                bad = true;
                break;
            }
            std::vector<uint8_t> name(name_size);
            if (!read(info.data_offset + name_offset, name_size, name.data())) {
                bad = true;
                break;
            }
            crypt(info, entry.psp_key(), name_offset, name.data(), name_size);
            entry.name = c_string(name.data(), name_size);
            if (!valid_name(entry.name)) bad = true;
            else info.entries.push_back(std::move(entry));
        }
        if (bad) {
            problem = "The package's file list could not be read (damaged, or an unsupported package).";
            break;
        }
        ok = true;
    } while (false);
    return ok;
}

bool read_entry_part(const Reader& read, const Info& info, const Entry& entry, uint64_t offset, uint64_t length,
                     std::string& out) {
    out.clear();
    if (entry.folder() || offset > entry.size) return false;
    length = std::min(length, entry.size - offset);
    out.assign((size_t)length, '\0');
    if (length && !read(info.data_offset + entry.offset + offset, (size_t)length, (uint8_t*)&out[0])) {
        out.clear();
        return false;
    }
    crypt(info, entry.psp_key(), entry.offset + offset, (uint8_t*)&out[0], out.size());
    return true;
}

bool read_entry(const std::string& path, const Info& info, const std::string& name, std::string& out, uint64_t max_bytes) {
    for (const auto& e : info.entries) {
        if (e.folder() || e.name != name) continue;
        if (e.size > max_bytes) return false;
        FILE* file = lib::open_file(path, "rb");
        if (!file) return false;
        out.assign((size_t)e.size, '\0');
        const bool ok = e.size == 0 || read_at(file, info.data_offset + e.offset, &out[0], (size_t)e.size);
        fclose(file);
        if (!ok) return false;
        crypt(info, e.psp_key(), e.offset, (uint8_t*)&out[0], out.size());
        return true;
    }
    return false;
}

bool read_sfo(const std::string& path, std::string& out) {
    Info info;
    std::string problem;
    return read_info(path, info, problem) && read_entry(path, info, "PARAM.SFO", out) && out.size() >= 4 &&
           memcmp(out.data(), "\0PSF", 4) == 0;
}

}  // namespace store::ps3pkg
