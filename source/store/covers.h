// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.

#pragma once
// Cover art. A title's cover_url is drawn through the image cache as
// "art:<url>": the first time it is downloaded, shrunk and kept as a JPEG in
// <data>/Covers, so scrolling back through the store never downloads it again.
#include <string>

#include "store/catalog.h"

namespace store {

void covers_init();
// The image-cache source for a cover URL ("" when there is none).
std::string cover_source(const std::string& cover_url);
// The same for a title. Homebrew is drawn with the app's own icon: icon0.png
// read out of the package at the title's URL (never from what is installed),
// else its cover_url when that is on the web.
std::string cover_source(const Item& item);
// The cached file for a cover URL (for tests).
std::string cover_cache_path(const std::string& cover_url);

// A details-page picture (Item::screenshots, Item::artwork): a picture's URL,
// or "pkg:<package url>" for the package's own XMB background. Downloaded
// once and kept in <data>/Screenshots already at the size it is drawn, so
// the PS3 never scales it while drawing:
// - full screen: at most kShotWidth x kShotHeight (drawn at its own size);
// - a thumbnail: exactly w x h, cropped to fill.
constexpr int kShotWidth = 1600, kShotHeight = 900;
// The details page's thumbnails (three across under the facts).
constexpr int kThumbWidth = 395, kThumbHeight = 222;
std::string screenshot_source(const std::string& picture);
std::string thumbnail_source(const std::string& picture, int w, int h);
// Whether the package at `url` has an XMB background (PIC1.PNG): reads its
// file table with range requests.
bool package_has_background(const std::string& url);
// Fetches a cover (cover_source) or a thumbnail (thumbnail_source) into its
// cache file now, on the calling thread (not the UI's); true when it is
// cached. A file already there is not read.
bool cache_picture(const std::string& source);

}  // namespace store
