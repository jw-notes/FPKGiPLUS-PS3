// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.
//
// The PS3 display: two X8R8G8B8 scan-out buffers in RSX memory, filled by an
// RSX blit from the app's frame buffer and flipped on vertical sync. Follows
// the set-up of PSL1GHT's rsxtest and blitting samples (MIT) and the PSL1GHT
// gcm/video API.

#pragma once
#include <ppu-types.h>
#include <rsx/rsx.h>

namespace ps3video {

// The RSX command buffer, and the main-memory block it lives in (1 MB aligned,
// mapped for the RSX). 32 MB, as in apps whose PS button menu works: with 4 MB
// the menu never finished opening over FPKGi+ (2026-11-18).
constexpr u32 kCommandBufferSize = 0x100000;
constexpr u32 kHostSize = 32 * 1024 * 1024;

extern u32 display_width, display_height;
extern u32* color_buffer[2];
extern u32 color_pitch;
extern u32 current;  // the buffer to draw into next
// The app's finished picture, in RSX memory (same size and pitch as the
// scan-out buffers). The CPU writes it; the RSX copies it into a scan-out
// buffer before each flip (copy_frame_to).
extern u32* frame_buffer;

// Queues an RSX copy of frame_buffer into scan-out buffer `index`; it runs
// before the next flip queued after it. Costs the CPU nothing.
void copy_frame_to(u32 index);

// Sets up the RSX for the TV's current mode, with two scan-out buffers.
bool init(void* host_memory, u32 size);
// Queues `current` to be shown at the next vertical sync and makes the other
// buffer current.
void flip();
// True once the queued flip has happened (or none is queued); never waits.
// A new flip is queued only after that: flips must not pile up behind one the
// system is holding (its PS button menu is drawn on the app's flips).
bool flip_done();
// Waits (at most 100 ms) for the queued flip; for shutting down.
void wait_flip();
void shutdown();

}  // namespace ps3video
