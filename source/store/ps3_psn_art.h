// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.
//
// What a PSN avatar or theme looks like, read out of its own package: no
// online database has them any more (Sony's store dropped most PS3 avatars).
// The picture is in the package's EDAT (store/ps3_edat.*), opened with the
// list's RAP:
//  - an avatar: "PSNA" header, then a PNG (240x240);
//  - a theme: a .p3t, a tree of elements (P3TF) whose info element points at
//    the preview (480x270) and the icon, zlib-compressed GIM images.
// Only the parts needed are read, so a large theme is not downloaded whole.
#pragma once
#include <stdint.h>

#include <functional>
#include <string>

#include "gfx/image.h"
#include "store/ps3_edat.h"
#include "store/ps3_pkg.h"

namespace store::psnart {

// The picture in an avatar's or theme's package, read through `read` (a file
// or range requests); `package_size` is the package's size. `rap` is the
// list's RAP text (empty or a marker when there is none). On success `out`
// holds encoded image bytes (PNG for avatars, JPEG for themes).
bool from_package(const ps3pkg::Reader& read, uint64_t package_size, const std::string& rap, std::string& out,
                  std::string& problem);

// A game's XMB background (PIC1.PNG at the top of its package: not
// NPDRM-protected, so no licence is needed), read through `read`. With `png`
// null only whether the package has one is found (its file table: a few
// small reads). Larger than 8 MB: refused.
bool background_png(const ps3pkg::Reader& read, uint64_t package_size, std::string* png, std::string& problem);

// The steps, exposed for the regression tests.
// An avatar's decrypted EDAT ("PSNA") -> its PNG.
bool avatar_png(const std::string& psna, std::string& png);
// A theme's decrypted .p3t, read through `read_p3t` (offset, length) -> its
// preview (else its icon).
using RangeReader = std::function<bool(uint64_t offset, uint64_t length, std::string& out)>;
bool theme_preview(const RangeReader& read_p3t, uint64_t p3t_size, gfx::Image& image, std::string& problem);
// A GIM image (big-endian, as the PS3 writes them; RGBA8888) -> pixels.
bool decode_gim(const std::string& gim, gfx::Image& image, std::string& problem);

}  // namespace store::psnart
