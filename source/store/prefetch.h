// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.
//
// Settings > Cache images & info: looks up every title of the chosen tabs in
// the background, kParallel at a time, and keeps what the store pages need:
// details (store/metadata.h, compressed), covers and the details page's
// thumbnails (store/covers.h). Full-screen pictures are not fetched (about
// 200 KB each); the gallery fetches them when opened. What is already cached
// is skipped, so a stopped run resumes where it was. It stops by itself when
// the hard disk runs low, and waits while the PlayStation Store refuses
// requests.
#pragma once
#include <stdint.h>

#include <string>
#include <vector>

#include "store/catalog.h"

namespace store::prefetch {

struct Progress {
    bool running = false;
    size_t done = 0, total = 0;  // titles
    uint64_t elapsed_ms = 0;     // since it started
    std::string note;            // why it stopped, or what it waits for
};

// Titles looked up at once: nearly all the time is spent waiting on servers
// (about 0.7 s a store request, 1 s a package's file table), not the PPU.
// They run at the UI's priority but wait while the pad is in use. (Not
// lower: they share locks with the UI, the allocator's among them, and a
// preempted low-priority holder stalled the screen for seconds, 2026-11-29.)
// Measured with 3: drawing stayed at 45 ms a frame, free memory flat, the UI
// thread 20% busy, 1.5 s a title; 5 for more of the waiting to overlap.
constexpr int kParallel = 5;

struct Options {
    // Thumbnails of the packages' XMB backgrounds too: each means downloading
    // the 1-2 MB PIC1 and decoding a 1920 x 1080 PNG (about 25 GB for 17,500
    // titles). Off: they are made when a page is opened.
    bool backgrounds = false;
};

// Starts on the titles of `categories` (false: already running).
bool start(const std::vector<Category>& categories, Options options = {});
void stop();
Progress progress();
// The pad was used: the job holds back for a moment so the screen stays smooth.
void note_input();

// One title: what is missing is fetched (a quick store lookup); looked-up
// details are added to `pending` (metadata_key, fields) for one write later.
// False when the store refused requests (try again after a pause).
bool cache_title(Item item, std::vector<std::pair<std::string, lib::Json>>& pending, const Options& options = {});

// Disk space kept free: the run stops below it.
constexpr uint64_t kMinFreeBytes = 1024ull * 1024 * 1024;

}  // namespace store::prefetch
