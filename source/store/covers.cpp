// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.

#include "store/covers.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <stdlib.h>

#include <algorithm>
#include <map>
#include <vector>

#include "core/fs.h"
#include "core/log.h"
#include "core/text.h"
#include "gfx/image.h"
#include "gfx/image_cache.h"
#include "net/http.h"
#include "platform/platform.h"
#include "store/installer.h"
#include "store/metadata.h"
#include "store/open_media.h"
#include "store/ps3_license.h"
#include "store/ps3_psn_art.h"

namespace store {

namespace {

constexpr const char* kPrefix = "art:";
constexpr const char* kAppIcon = "appicon:";
// Covers are drawn at most about 420 logical pixels wide (the details page);
// 512 keeps them sharp there and small on disk (about 40 KB each).
#ifdef LIB_PS3
constexpr int kCachedSize = 420;  // as gfx/image_cache.cpp decodes covers on the PS3
#else
constexpr int kCachedSize = 512;
#endif

std::string covers_dir() { return lib::join_path(platform::data_root(), "Covers"); }

uint64_t fnv1a(const std::string& s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
    return h;
}

// A cover from the web or from a file.
bool fetch(const std::string& url, std::string& bytes) {
    if (lib::starts_with(url, "http://") || lib::starts_with(url, "https://")) {
        lib::HttpRequest request;
        request.url = url;
        request.max_bytes = 16 * 1024 * 1024;
        request.timeout_seconds = 20;
        lib::HttpResponse r = lib::http_request(request);
        if (!r.ok()) return false;
        bytes = std::move(r.body);
        return !bytes.empty();
    }
    return lib::read_file(url, bytes, 16 * 1024 * 1024) && !bytes.empty();
}

// icon0.png out of a package on the web, with range requests.
bool remote_package_icon(const std::string& package_url, std::string& png) {
    std::string url = package_url;  // after the first answer: where the redirects ended
    std::string start;              // the first 64 KB: the header, the entry table and often the icon
    const auto range = [&](uint64_t offset, uint64_t length, std::string& out) {
        lib::HttpRequest request;
        request.url = url;
        request.headers.emplace_back("Range", "bytes=" + std::to_string(offset) + "-" + std::to_string(offset + length - 1));
        request.max_bytes = length;
        request.timeout_seconds = 20;
        lib::HttpResponse r = lib::http_request(request);
        if (r.status != 206) return false;  // the server ignores ranges: not worth the whole package
        if (!r.final_url.empty()) url = r.final_url;
        out = std::move(r.body);
        return true;
    };
    const uint64_t kStart = 64 * 1024;
    return read_package_icon([&](uint64_t offset, uint64_t length, std::string& out) {
        if (length == 0) return false;
        if (start.empty() && offset == 0 && !range(0, kStart, start)) return false;
        if (offset + length <= start.size()) { out = start.substr(offset, length); return true; }
        return range(offset, length, out);
    }, png);
}

// "appicon:<title id>\x01<version>\x01<package url>\x01<cover url>"
bool load_app_icon(const std::string& key, std::string& bytes) {
    std::vector<std::string> parts;
    size_t from = strlen(kAppIcon);
    for (int i = 0; i < 3; ++i) {
        const size_t cut = key.find('\x01', from);
        if (cut == std::string::npos) return false;
        parts.push_back(key.substr(from, cut - from));
        from = cut + 1;
    }
    parts.push_back(key.substr(from));
    // The icon comes from the package itself, never from what is installed
    // on the console (a catalogue's /user/appmeta cover is not used either).
    const std::string& package = parts[2];
    if ((lib::starts_with(package, "http://") || lib::starts_with(package, "https://")) && remote_package_icon(package, bytes))
        return true;
    const std::string& cover = parts[3];
    return (lib::starts_with(cover, "http://") || lib::starts_with(cover, "https://")) && fetch(cover, bytes);
}

// "gametdb:<title id>": the cover from GameTDB (https://www.gametdb.com), the
// free community database PS3 homebrew such as webMAN uses. Plain HTTP (the
// PS3's TLS is too old for most sites); the title ID's region first, then the
// others. Disc IDs (BLUS, BLES...) nearly always have one; PSN IDs sometimes.
constexpr const char* kGameTdb = "gametdb:";
bool load_gametdb_cover(const std::string& key, std::string& bytes) {
    const std::string id = key.substr(strlen(kGameTdb), key.find('\x01') == std::string::npos ? std::string::npos
                                                                                               : key.find('\x01') - strlen(kGameTdb));
    if (id.size() != 9) return false;
    const char region = id[2];  // BLUS / NPEB / BLJM: U, E, J ...
    std::vector<const char*> order = region == 'E' ? std::vector<const char*>{"EN", "US"}
                                   : region == 'J' ? std::vector<const char*>{"JA", "US", "EN"}
                                   : region == 'K' ? std::vector<const char*>{"KO", "US", "EN"}
                                                   : std::vector<const char*>{"US", "EN"};
    for (const char* lang : order)
        if (fetch(std::string("http://art.gametdb.com/ps3/cover/") + lang + "/" + id + ".jpg", bytes)) return true;
    return false;
}

// A package on the web read in pieces with range requests: with 128 KB
// pieces an avatar is one request and a theme's preview a few, never the
// whole package. Smaller pieces suit a package that may stop at its header
// (no RAP: only a free theme gets further).
class RemotePackage {
public:
    RemotePackage(std::string url, uint64_t piece_size) : url_(std::move(url)), piece_size_(piece_size) {}

    // Reads the first piece; false when the server does not take ranges.
    bool open() { return piece(0) != nullptr && size_ > 0; }
    uint64_t size() const { return size_; }

    bool read(uint64_t offset, size_t length, uint8_t* out) {
        if (offset > size_ || length > size_ - offset) return false;
        // A whole picture (a game's PIC1, about 1-2 MB): one request rather
        // than many pieces, and not kept.
        if (length > 2 * piece_size_) return read_direct(offset, length, out);
        while (length) {
            const std::string* p = piece(offset / piece_size_);
            const size_t skip = (size_t)(offset % piece_size_);
            if (!p || skip >= p->size()) return false;
            const size_t n = std::min(length, p->size() - skip);
            memcpy(out, p->data() + skip, n);
            out += n;
            offset += n;
            length -= n;
        }
        return true;
    }

private:
    static constexpr uint64_t kMaxBytes = 12 << 20;  // more is not a picture worth fetching

    bool read_direct(uint64_t offset, size_t length, uint8_t* out) {
        if (length > kMaxBytes) return false;
        lib::HttpRequest request;
        request.url = url_;
        request.headers.emplace_back("Range", "bytes=" + std::to_string(offset) + "-" + std::to_string(offset + length - 1));
        request.max_bytes = length;
        request.timeout_seconds = 30;
        lib::HttpResponse r = lib::http_request(request);
        if (r.status != 206 || r.body.size() != length) return false;
        memcpy(out, r.body.data(), length);
        return true;
    }

    const std::string* piece(uint64_t index) {
        auto found = pieces_.find(index);
        if (found != pieces_.end()) return &found->second;
        if ((pieces_.size() + 1) * piece_size_ > kMaxBytes) return nullptr;
        const uint64_t from = index * piece_size_;
        if (size_ && from >= size_) return nullptr;
        const uint64_t to = (size_ ? std::min(size_, from + piece_size_) : from + piece_size_) - 1;
        lib::HttpRequest request;
        request.url = url_;
        request.headers.emplace_back("Range", "bytes=" + std::to_string(from) + "-" + std::to_string(to));
        request.max_bytes = piece_size_;
        request.timeout_seconds = 20;
        lib::HttpResponse r = lib::http_request(request);
        if (r.status != 206) return nullptr;  // the server ignores ranges: not worth the whole package
        if (!r.final_url.empty()) url_ = r.final_url;
        if (!size_) {
            // "bytes 0-131071/345360"
            const size_t slash = r.content_range.rfind('/');
            if (slash != std::string::npos) size_ = strtoull(r.content_range.c_str() + slash + 1, nullptr, 10);
            if (!size_) return nullptr;
        }
        return &pieces_.emplace(index, std::move(r.body)).first->second;
    }

    std::string url_;
    uint64_t piece_size_;
    uint64_t size_ = 0;
    std::map<uint64_t, std::string> pieces_;
};

// "psnart:<package url>\x01<rap>\x01<title id>": an avatar's or theme's own
// picture out of its package (store/ps3_psn_art.*), else its game's cover.
constexpr const char* kPsnArt = "psnart:";
bool load_psn_art(const std::string& key, std::string& bytes) {
    std::vector<std::string> parts = lib::split(key.substr(strlen(kPsnArt)), '\x01');
    if (parts.size() != 3) return false;
    RemotePackage package(parts[0], license::rap_absent(parts[1]) ? 16 * 1024 : 128 * 1024);
    std::string problem;
    if (package.open() &&
        psnart::from_package([&package](uint64_t offset, size_t size, uint8_t* out) { return package.read(offset, size, out); },
                             package.size(), parts[1], bytes, problem))
        return true;
    LOG("covers: no picture from the package of %s: %s", parts[2].c_str(),
        problem.empty() ? "the server did not answer a range request" : problem.c_str());
    return load_gametdb_cover(kGameTdb + parts[2], bytes);
}

// "gametdb:<title id>\x01<category>\x01<region>\x01<name>\x01<content id>":
// GameTDB, then libretro-thumbnails' box art (PS1, PS2, PSP), then the
// PlayStation Store's square cover. The cached file is named after
// "gametdb:<title id>" alone, as before the fallbacks existed.
bool load_cover_with_fallbacks(const std::string& key, std::string& bytes) {
    if (load_gametdb_cover(key, bytes)) return true;
    const auto parts = lib::split(key, '\x01');
    if (parts.size() != 5) return false;
    Item item;
    item.title_id = parts[0].substr(strlen(kGameTdb));
    item.category = (Category)atoi(parts[1].c_str());
    item.region = parts[2];
    item.name = parts[3];
    item.content_id = parts[4];
    const std::string boxart = libretro_boxart(item);
    if (!boxart.empty() && fetch(boxart, bytes)) return true;
    const std::string square = store_cover_url(item);
    return !square.empty() && fetch(square, bytes);
}

std::string cache_key(const std::string& url) {
    return lib::starts_with(url, kGameTdb) ? url.substr(0, url.find('\x01')) : url;
}

bool load(const std::string& source, std::string& bytes) {
    const std::string url = source.substr(4);
    const std::string cached = cover_cache_path(cache_key(url));
    if (lib::read_file(cached, bytes, 8 * 1024 * 1024) && !bytes.empty()) return true;
    const bool got = lib::starts_with(url, kAppIcon)   ? load_app_icon(url, bytes)
                     : lib::starts_with(url, kGameTdb) ? load_cover_with_fallbacks(url, bytes)
                     : lib::starts_with(url, kPsnArt)  ? load_psn_art(url, bytes)
                                                       : fetch(url, bytes);
    if (!got) return false;
    // Keep a small JPEG copy; the original bytes are decoded this time.
    gfx::Image image;
    if (gfx::decode_image(bytes, image, kCachedSize, kCachedSize)) {
        std::string jpeg;
        if (gfx::encode_jpeg(image, 88, jpeg)) {
            lib::make_dirs(covers_dir());
            lib::write_file_atomic(cached, jpeg);
            bytes = std::move(jpeg);
        }
    }
    return true;
}

// ---- details-page pictures: screenshots and the package's background ----------

constexpr const char* kShotPrefix = "shot:";
constexpr const char* kThumbPrefix = "thumb:";
constexpr const char* kPackagePicture = "pkg:";
std::string shots_dir() { return lib::join_path(platform::data_root(), "Screenshots"); }

// The package's PIC1.PNG, read with range requests (the file table, then the
// picture in one request).
bool load_package_background(const std::string& url, std::string& png) {
    RemotePackage package(url, 64 * 1024);
    std::string problem;
    if (package.open() &&
        psnart::background_png([&package](uint64_t offset, size_t size, uint8_t* out) { return package.read(offset, size, out); },
                               package.size(), &png, problem))
        return true;
    LOG("covers: no background from %s: %s", url.c_str(),
        problem.empty() ? "the server did not answer a range request" : problem.c_str());
    return false;
}

// The picture at full-screen size (at most kShotWidth x kShotHeight), as a
// JPEG kept in <data>/Screenshots.
std::string full_path(const std::string& picture) {
    char name[32];
    snprintf(name, sizeof name, "%016llx.jpg", (unsigned long long)fnv1a(picture));
    return lib::join_path(shots_dir(), name);
}
std::string thumb_path(const std::string& picture, int w, int h) {
    char name[48];
    snprintf(name, sizeof name, "%016llx-%dx%d.jpg", (unsigned long long)fnv1a(picture), w, h);
    return lib::join_path(shots_dir(), name);
}

// The picture's own bytes, from where it lives.
bool fetch_picture(const std::string& picture, std::string& bytes) {
    if (lib::starts_with(picture, kPackagePicture)) return load_package_background(picture.substr(strlen(kPackagePicture)), bytes);
    return (lib::starts_with(picture, "http://") || lib::starts_with(picture, "https://")) && fetch(picture, bytes);
}

bool full_picture(const std::string& picture, std::string& bytes) {
    const std::string cached = full_path(picture);
    if (lib::read_file(cached, bytes, 16 * 1024 * 1024) && !bytes.empty()) return true;
    // A full-size decode needs about 10 MB at once: not when memory is short
    // (shown as "could not be loaded" rather than the app running out).
    if (platform::memory_low()) {
        LOG("covers: not loading a full-size picture now: %s", platform::memory_report().c_str());
        return false;
    }
    if (!fetch_picture(picture, bytes)) return false;
    gfx::Image image;
    if (!gfx::decode_image(bytes, image, kShotWidth, kShotHeight)) return false;
    // Small pictures (libretro's 640 x 480 snaps) are enlarged here, on a
    // worker, rather than while drawing.
    if (image.w < kShotWidth && image.h < kShotHeight) image = gfx::fit_image(image, kShotWidth, kShotHeight);
    std::string jpeg;
    if (!gfx::encode_jpeg(image, 85, jpeg)) return false;
    lib::make_dirs(shots_dir());
    lib::write_file_atomic(cached, jpeg);
    bytes = std::move(jpeg);
    return true;
}

bool load_shot(const std::string& source, std::string& bytes) { return full_picture(source.substr(strlen(kShotPrefix)), bytes); }

// "thumb:<w>x<h>:<picture>" -> w, h and the picture.
bool parse_thumb(const std::string& source, int& w, int& h, std::string& picture) {
    if (!lib::starts_with(source, kThumbPrefix)) return false;
    const size_t at = strlen(kThumbPrefix), x = source.find('x', at), colon = source.find(':', at);
    if (x == std::string::npos || colon == std::string::npos || x > colon) return false;
    w = atoi(source.c_str() + at);
    h = atoi(source.c_str() + x + 1);
    picture = source.substr(colon + 1);
    return w > 0 && h > 0 && w <= kShotWidth && h <= kShotHeight;
}

// Cropped to fill exactly w x h. Made from the full-screen copy when there
// is one; otherwise from the picture itself, keeping no full-size copy (the
// gallery makes that when it is opened).
bool load_thumb(const std::string& source, std::string& bytes) {
    int w = 0, h = 0;
    std::string picture;
    if (!parse_thumb(source, w, h, picture)) return false;
    const std::string cached = thumb_path(picture, w, h);
    if (lib::read_file(cached, bytes, 4 * 1024 * 1024) && !bytes.empty()) return true;
    // An XMB background is a 1920 x 1080 PNG, decoded whole (8 MB): not when
    // memory is short.
    if (lib::starts_with(picture, kPackagePicture) && platform::memory_low()) {
        LOG("covers: not making a background thumbnail now: %s", platform::memory_report().c_str());
        return false;
    }
    std::string original;
    if (!lib::read_file(full_path(picture), original, 16 * 1024 * 1024) && !fetch_picture(picture, original)) return false;
    gfx::Image image;
    // Decoded no larger than needed: about twice the thumbnail keeps it sharp.
    if (!gfx::decode_image(original, image, w * 2, h * 2)) return false;
    std::string jpeg;
    if (!gfx::encode_jpeg(gfx::cover_image(image, w, h), 80, jpeg)) return false;
    lib::make_dirs(shots_dir());
    lib::write_file_atomic(cached, jpeg);
    bytes = std::move(jpeg);
    return true;
}

}  // namespace

std::string screenshot_source(const std::string& picture) { return picture.empty() ? "" : kShotPrefix + picture; }

std::string thumbnail_source(const std::string& picture, int w, int h) {
    if (picture.empty()) return "";
    return kThumbPrefix + std::to_string(w) + "x" + std::to_string(h) + ":" + picture;
}

bool cache_picture(const std::string& source) {
    std::string bytes;
    if (lib::starts_with(source, kPrefix)) {
        if (lib::file_exists(cover_cache_path(cache_key(source.substr(strlen(kPrefix)))))) return true;
        return load(source, bytes);
    }
    int w = 0, h = 0;
    std::string picture;
    if (parse_thumb(source, w, h, picture)) {
        if (lib::file_exists(thumb_path(picture, w, h))) return true;
        return load_thumb(source, bytes);
    }
    return false;
}

bool package_has_background(const std::string& url) {
    if (!lib::starts_with(url, "http://") && !lib::starts_with(url, "https://")) return false;
    RemotePackage package(url, 64 * 1024);
    std::string problem;
    const bool found = package.open() &&
        psnart::background_png([&package](uint64_t offset, size_t size, uint8_t* out) { return package.read(offset, size, out); },
                               package.size(), nullptr, problem);
    if (!found) LOG("covers: %s: %s", url.c_str(), problem.empty() ? "the server did not answer a range request" : problem.c_str());
    return found;
}

std::string cover_cache_path(const std::string& cover_url) {
    char name[32];
    snprintf(name, sizeof name, "%016llx.jpg", (unsigned long long)fnv1a(cover_url));
    return lib::join_path(covers_dir(), name);
}

void covers_init() {
    lib::make_dirs(covers_dir());
    gfx::image_register_prefix_loader(kPrefix, load);
    gfx::image_register_prefix_loader(kShotPrefix, load_shot);
    gfx::image_register_prefix_loader(kThumbPrefix, load_thumb);
}

std::string cover_source(const std::string& cover_url) { return cover_url.empty() ? "" : kPrefix + cover_url; }

std::string cover_source(const Item& item) {
#ifdef LIB_PS3
    // Avatars and themes: their own picture, out of the package with the
    // list's RAP (a free theme needs none).
    if (item.cover_url.empty() && (item.category == Category::Avatars || item.category == Category::Themes) &&
        (lib::starts_with(item.url, "http://") || lib::starts_with(item.url, "https://")))
        return std::string(kPrefix) + kPsnArt + item.url + '\x01' + item.rap + '\x01' + item.title_id;
    // PKGi lists carry no artwork: GameTDB's cover for the title ID, else
    // libretro-thumbnails' box art, else the store's square cover.
    if (item.cover_url.empty() && item.title_id.size() == 9 && item.category != Category::Homebrew)
        return std::string(kPrefix) + kGameTdb + item.title_id + '\x01' + std::to_string((int)item.category) + '\x01' +
               item.region + '\x01' + item.name + '\x01' + item.content_id;
#endif
    if (item.category != Category::Homebrew || item.title_id.empty()) return cover_source(item.cover_url);
    return std::string(kPrefix) + kAppIcon + item.title_id + '\x01' + item.version + '\x01' + item.url + '\x01' + item.cover_url;
}

}  // namespace store
