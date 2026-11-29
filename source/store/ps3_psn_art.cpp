// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.
//
// Avatar and theme pictures out of their packages; see ps3_psn_art.h. The
// .p3t and GIM layouts are as psdevwiki.com describes them ("P3T", "GIM").

#include "store/ps3_psn_art.h"

#include <string.h>

#include <algorithm>
#include <vector>

#include "core/text.h"
#include "miniz.h"
#include "store/ps3_license.h"

namespace store::psnart {

namespace {

constexpr uint64_t kMaxAvatar = 4 << 20;   // avatars are about 100 KB
constexpr uint64_t kMaxHeader = 1 << 20;   // a .p3t's tree and strings
constexpr uint64_t kMaxPicture = 8 << 20;  // an inflated preview is about 0.5 MB

uint16_t be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
int32_t sbe32(const uint8_t* p) { return (int32_t)be32(p); }

// A file attribute of the .p3t's info element: where it is in the file
// table, how big it is there, and how big inflated.
struct Picture {
    int64_t offset = -1;
    uint32_t stored = 0, size = 0;
};

}  // namespace

bool avatar_png(const std::string& psna, std::string& png) {
    static const char kSignature[] = "\x89PNG\r\n\x1a\n";
    if (psna.size() < 16 || psna.compare(0, 4, "PSNA") != 0) return false;
    // A short header (its size and a checksum), then the PNG.
    const size_t start = psna.find(std::string(kSignature, 8));
    if (start == std::string::npos || start > 256) return false;
    const size_t end = psna.find("IEND", start);
    png = psna.substr(start, end == std::string::npos ? std::string::npos : end + 8 - start);
    return png.size() > 8;
}

bool decode_gim(const std::string& gim, gfx::Image& image, std::string& problem) {
    const uint8_t* g = (const uint8_t*)gim.data();
    const size_t n = gim.size();
    if (n < 16 || memcmp(g, ".GIM1.00", 8) != 0) {
        problem = "not a PS3 GIM image";
        return false;
    }
    // Blocks: id, size, next (to the following block), data (to its contents
    // or first child). The root (2) and picture (3) hold the image (4).
    size_t at = 16;
    for (int steps = 0; steps < 64 && at + 16 <= n; ++steps) {
        const uint16_t id = be16(g + at);
        const uint32_t next = be32(g + at + 8), data = be32(g + at + 12);
        if (id == 4) {
            const size_t h = at + data;
            if (data < 16 || h + 0x24 > n) break;
            const uint16_t format = be16(g + h + 4), order = be16(g + h + 6);
            const int w = be16(g + h + 8), hgt = be16(g + h + 10), bpp = be16(g + h + 12);
            const uint32_t pitch_align = std::max<uint32_t>(1, be16(g + h + 14));
            const size_t pixels = h + be32(g + h + 0x1C);
            // RGBA8888, rows in order (not the PSP's swizzled tiles).
            if (format != 3 || order != 0 || bpp != 32) {
                problem = "an image format FPKGi+ does not read (" + std::to_string(format) + "/" +
                          std::to_string(order) + ")";
                return false;
            }
            const size_t pitch = ((size_t)w * 4 + pitch_align - 1) / pitch_align * pitch_align;
            if (w <= 0 || hgt <= 0 || w > 4096 || hgt > 4096 || pixels + pitch * (hgt - 1) + (size_t)w * 4 > n) break;
            image = gfx::Image();
            image.w = w;
            image.h = hgt;
            image.px.resize((size_t)w * hgt);
            image.opaque = true;
            for (int y = 0; y < hgt; ++y) {
                const uint8_t* row = g + pixels + pitch * y;
                for (int x = 0; x < w; ++x) {
                    const uint8_t* p = row + x * 4;  // R, G, B, A
                    image.px[(size_t)y * w + x] = (uint32_t)p[3] << 24 | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
                    if (p[3] != 0xFF) image.opaque = false;
                }
            }
            return true;
        }
        const size_t step = (id == 2 || id == 3) ? data : next;
        if (step == 0) break;
        at += step;
    }
    problem = "the image is damaged";
    return false;
}

bool theme_preview(const RangeReader& read_p3t, uint64_t p3t_size, gfx::Image& image, std::string& problem) {
    // A failed read keeps the reader's reason (a licence that does not fit).
    std::string head;
    if (!read_p3t(0, 0x40, head)) {
        if (problem.empty()) problem = "the theme could not be read";
        return false;
    }
    if (head.size() < 0x40 || head.compare(0, 4, "P3TF") != 0) {
        problem = "not a PS3 theme";
        return false;
    }
    const uint8_t* h = (const uint8_t*)head.data();
    // Tables: tree, IDs, strings, ints, floats, files (offset, size each).
    const uint32_t tree_at = be32(h + 0x08), tree_size = be32(h + 0x0C);
    const uint32_t str_at = be32(h + 0x18), str_size = be32(h + 0x1C);
    const uint32_t file_at = be32(h + 0x30);
    const uint64_t needed = std::max<uint64_t>((uint64_t)tree_at + tree_size, (uint64_t)str_at + str_size);
    std::string top;
    if (needed > kMaxHeader || needed > p3t_size) {
        problem = "the theme is damaged";
        return false;
    }
    if (!read_p3t(0, needed, top) || top.size() < needed) {
        if (problem.empty()) problem = "the theme is damaged";
        return false;
    }
    const uint8_t* tree = (const uint8_t*)top.data() + tree_at;
    const auto name_at = [&](int32_t offset) -> std::string {
        if (offset < 0 || (uint32_t)offset >= str_size) return "";
        const char* s = top.data() + str_at + offset;
        return std::string(s, strnlen(s, str_size - offset));
    };
    // The info element (a child of the root "theme"): its preview and icon.
    Picture preview, icon;
    std::vector<int32_t> pending{0};
    for (int visited = 0; !pending.empty() && visited < 4096; ++visited) {
        const int32_t node = pending.back();
        pending.pop_back();
        if (node < 0 || (uint64_t)node + 28 > tree_size) continue;
        const uint8_t* e = tree + node;
        const int32_t attrs = sbe32(e + 4), next = sbe32(e + 16), child = sbe32(e + 20);
        if (attrs < 0 || attrs > 256 || (uint64_t)node + 28 + 16ull * attrs > tree_size) continue;
        if (name_at(sbe32(e)) == "info") {
            for (int a = 0; a < attrs; ++a) {
                const uint8_t* at = e + 28 + 16 * a;
                const std::string attr = name_at(sbe32(at));
                const int32_t type = sbe32(at + 4), v1 = sbe32(at + 8), v2 = sbe32(at + 12);
                if (type == 6 && attr == "preview") { preview.offset = v1; preview.stored = (uint32_t)v2; }
                if (type == 6 && attr == "icon") { icon.offset = v1; icon.stored = (uint32_t)v2; }
                if (type == 1 && attr == "previewsize") preview.size = (uint32_t)v1;
                if (type == 1 && attr == "iconsize") icon.size = (uint32_t)v1;
            }
            break;
        }
        if (next >= 0) pending.push_back(next);
        if (child >= 0) pending.push_back(child);
    }
    for (const Picture& picture : {preview, icon}) {
        if (picture.offset < 0 || picture.stored == 0 || picture.stored > kMaxPicture || picture.size > kMaxPicture)
            continue;
        std::string stored;
        if (!read_p3t((uint64_t)file_at + picture.offset, picture.stored, stored) || stored.size() != picture.stored)
            continue;
        std::string gim;
        if (picture.size && picture.size != picture.stored) {
            // Stored with zlib; the size attribute is the inflated size.
            gim.assign(picture.size, '\0');
            mz_ulong out_size = picture.size;
            if (mz_uncompress((unsigned char*)&gim[0], &out_size, (const unsigned char*)stored.data(),
                              (mz_ulong)stored.size()) != MZ_OK)
                continue;
            gim.resize(out_size);
        } else {
            gim = std::move(stored);
        }
        if (decode_gim(gim, image, problem)) return true;
    }
    if (problem.empty()) problem = "the theme has no preview";
    return false;
}

bool from_package(const ps3pkg::Reader& read, uint64_t package_size, const std::string& rap, std::string& out,
                  std::string& problem) {
    ps3pkg::Info info;
    if (!ps3pkg::read_info(read, package_size, info, problem)) return false;
    // The picture's EDAT: PSNA_<hash>.edat (avatar) or <content ID>.p3t.edat (theme).
    const ps3pkg::Entry* entry = nullptr;
    bool theme = false;
    for (const auto& e : info.entries) {
        const std::string name = lib::lower(e.name);
        if (e.folder() || !lib::ends_with(name, ".edat")) continue;
        if (lib::ends_with(name, ".p3t.edat")) { entry = &e; theme = true; break; }
        if (lib::starts_with(name.substr(name.rfind('/') + 1), "psna_")) { entry = &e; break; }
    }
    if (!entry) {
        problem = "the package holds no avatar or theme";
        return false;
    }
    const std::string base = entry->name.substr(entry->name.rfind('/') + 1);
    ps3edat::Key key{};
    license::Key rap_key;
    const bool have_rap = !license::rap_absent(rap) && license::decode_rap(rap, rap_key);
    if (have_rap) license::rap_to_key(rap_key, key);
    ps3edat::Opened edat;
    const ps3edat::Reader from_entry = [&](uint64_t offset, size_t size, uint8_t* to) {
        std::string part;
        if (!ps3pkg::read_entry_part(read, info, *entry, offset, size, part) || part.size() != size) return false;
        memcpy(to, part.data(), size);
        return true;
    };
    if (!edat.open(from_entry, entry->size, base, have_rap ? &key : nullptr, problem)) return false;
    if (!theme) {
        std::string psna;
        if (edat.header.file_size > kMaxAvatar) {
            problem = "the avatar is larger than expected";
            return false;
        }
        if (!edat.read_range(0, edat.header.file_size, psna, problem)) return false;
        if (!avatar_png(psna, out)) {
            problem = "the avatar's picture could not be found";
            return false;
        }
        return true;
    }
    gfx::Image image;
    const RangeReader from_edat = [&](uint64_t offset, uint64_t length, std::string& part) {
        return edat.read_range(offset, length, part, problem);
    };
    if (!theme_preview(from_edat, edat.header.file_size, image, problem)) return false;
    return gfx::encode_jpeg(image, 90, out);
}

bool background_png(const ps3pkg::Reader& read, uint64_t package_size, std::string* png, std::string& problem) {
    ps3pkg::Info info;
    if (!ps3pkg::read_info(read, package_size, info, problem)) return false;
    const ps3pkg::Entry* entry = nullptr;
    for (const auto& e : info.entries)
        if (!e.folder() && lib::iequals(e.name, "PIC1.PNG")) entry = &e;
    if (!entry || entry->size < 8) {
        problem = "the package has no background picture";
        return false;
    }
    if (entry->size > kMaxPicture) {
        problem = "the background picture is larger than expected";
        return false;
    }
    if (!png) return true;
    if (!ps3pkg::read_entry_part(read, info, *entry, 0, entry->size, *png) || png->size() != entry->size ||
        memcmp(png->data(), "\x89PNG", 4) != 0) {
        problem = "the background picture could not be read";
        png->clear();
        return false;
    }
    return true;
}

}  // namespace store::psnart
