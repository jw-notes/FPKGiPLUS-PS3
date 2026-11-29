// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.
//
// See rsxutil.h. FPKGi+ draws everything on the CPU into frame_buffer; the RSX
// copies that into the scan-out buffer before every flip, so each frame shown
// is drawn afresh (the system's PS button menu is drawn over the app's
// frames and needs that) without the CPU copying a whole frame each time.

#include "platform/rsxutil.h"

#include <string.h>
#include <unistd.h>

#include <sysutil/sysutil.h>
#include <sysutil/video.h>

#include "core/log.h"

namespace ps3video {

u32 display_width = 0, display_height = 0;
u32* color_buffer[2] = {nullptr, nullptr};
u32 color_pitch = 0;
u32 current = 0;
u32* frame_buffer = nullptr;

namespace {
u32 g_frame_offset = 0;
}  // namespace

namespace {

gcmContextData* g_gcm = nullptr;
bool g_flip_pending = false;

// The RSX writes `value` to a label once it has worked through everything
// queued before; the CPU waits for it.
constexpr u32 kSyncLabel = 255;
u32 g_sync_value = 1;

void sync_rsx() {
    rsxSetWriteBackendLabel(g_gcm, kSyncLabel, g_sync_value);
    rsxFlushBuffer(g_gcm);
    volatile u32* label = (volatile u32*)gcmGetLabelAddress(kSyncLabel);
    // Bounded (about 100 ms): an RSX that has stopped must not keep the app
    // from exiting, which leaves the screen black for good.
    for (int polls = 0; *label != g_sync_value && polls < 3334; ++polls) usleep(30);
    ++g_sync_value;
}

u32 g_color_offset[2] = {0, 0};
u32* g_depth_buffer = nullptr;
u32 g_depth_offset = 0, g_depth_pitch = 0;

// A render target bound to the buffer being drawn, with a depth surface and a
// full-screen viewport, as PSL1GHT's rsxtest sample sets after every flip.
// FPKGi+ draws with the CPU and never renders with the RSX, but the system's
// PS button menu is drawn with the same RSX, and the console froze for good
// when that menu opened over an app that had left the RSX with no surface
// at all (2026-11-17).
void set_render_target(u32 index) {
    gcmSurface sf;
    memset(&sf, 0, sizeof sf);
    sf.colorFormat = GCM_SURFACE_X8R8G8B8;
    sf.colorTarget = GCM_SURFACE_TARGET_0;
    sf.colorLocation[0] = GCM_LOCATION_RSX;
    sf.colorOffset[0] = g_color_offset[index];
    sf.colorPitch[0] = color_pitch;
    for (int i = 1; i < 4; ++i) {
        sf.colorLocation[i] = GCM_LOCATION_RSX;
        sf.colorOffset[i] = 0;
        sf.colorPitch[i] = 64;
    }
    sf.depthFormat = GCM_SURFACE_ZETA_Z16;
    sf.depthLocation = GCM_LOCATION_RSX;
    sf.depthOffset = g_depth_offset;
    sf.depthPitch = g_depth_pitch;
    sf.type = GCM_SURFACE_TYPE_LINEAR;
    sf.antiAlias = GCM_SURFACE_CENTER_1;
    sf.width = display_width;
    sf.height = display_height;
    sf.x = 0;
    sf.y = 0;
    rsxSetSurface(g_gcm, &sf);
    float scale[4] = {display_width * 0.5f, -(float)display_height * 0.5f, 0.5f, 0.0f};
    float offset[4] = {display_width * 0.5f, display_height * 0.5f, 0.5f, 0.0f};
    rsxSetViewport(g_gcm, 0, 0, (u16)display_width, (u16)display_height, 0.0f, 1.0f, scale, offset);
}

}  // namespace

bool init(void* host_memory, u32 size) {
    if (rsxInit(&g_gcm, kCommandBufferSize, size, host_memory) != 0 || !g_gcm) {
        LOG("video: rsxInit failed");
        return false;
    }
    // Keep the mode the console already outputs (720p, 1080p, ...).
    videoState state;
    videoResolution mode;
    if (videoGetState(0, 0, &state) != 0 || videoGetResolution(state.displayMode.resolution, &mode) != 0) {
        LOG("video: the current mode could not be read");
        return false;
    }
    videoConfiguration config;
    memset(&config, 0, sizeof config);
    config.resolution = state.displayMode.resolution;
    config.format = VIDEO_BUFFER_FORMAT_XRGB;
    config.pitch = mode.width * 4;
    sync_rsx();
    if (videoConfigure(0, &config, nullptr, 0) != 0) {
        LOG("video: videoConfigure failed");
        return false;
    }
    gcmSetFlipMode(GCM_FLIP_VSYNC);

    display_width = mode.width;
    display_height = mode.height;
    color_pitch = display_width * 4;
    for (u32 i = 0; i < 2; ++i) {
        color_buffer[i] = (u32*)rsxMemalign(64, color_pitch * display_height);
        u32 offset = 0;
        if (!color_buffer[i] || rsxAddressToOffset(color_buffer[i], &offset) != 0) {
            LOG("video: no RSX memory for a %ux%u buffer", display_width, display_height);
            return false;
        }
        memset(color_buffer[i], 0, color_pitch * display_height);
        g_color_offset[i] = offset;
        gcmSetDisplayBuffer(i, offset, color_pitch, display_width, display_height);
    }
    frame_buffer = (u32*)rsxMemalign(64, color_pitch * display_height);
    if (!frame_buffer || rsxAddressToOffset(frame_buffer, &g_frame_offset) != 0) {
        LOG("video: no RSX memory for the frame buffer");
        return false;
    }
    memset(frame_buffer, 0, color_pitch * display_height);
    // Z16: two bytes a pixel.
    g_depth_pitch = display_width * 2;
    g_depth_buffer = (u32*)rsxMemalign(64, g_depth_pitch * display_height);
    if (!g_depth_buffer || rsxAddressToOffset(g_depth_buffer, &g_depth_offset) != 0) {
        LOG("video: no RSX memory for the depth surface");
        return false;
    }
    current = 0;
    set_render_target(current);
    gcmResetFlipStatus();
    LOG("video: %ux%u (resolution id %u)", display_width, display_height, (unsigned)state.displayMode.resolution);
    return true;
}

// A 2D blit, as PSL1GHT's blitting sample does (it splits the frame into
// 1024-pixel blocks itself). Not rsxSetTransferData: PSL1GHT compares its
// unsigned pitches with -32768, so every call ends up in a
// `while (--rowCount >= 0)` loop on an unsigned count that never ends; the app
// froze on a black screen at its first frame (2026-11-18). Nor the
// memory-to-memory calls it is built on with 4-byte units: the RSX stopped at
// the first copy and never flipped again.
void copy_frame_to(u32 index) {
    rsxSetTransferImage(g_gcm, GCM_TRANSFER_LOCAL_TO_LOCAL, g_color_offset[index], color_pitch, 0, 0, g_frame_offset,
                        color_pitch, 0, 0, display_width, display_height, 4);
}

void flip() {
    gcmSetFlip(g_gcm, current);
    rsxFlushBuffer(g_gcm);
    gcmSetWaitFlip(g_gcm);
    g_flip_pending = true;
    current ^= 1;
    set_render_target(current);
}

bool flip_done() {
    if (!g_flip_pending) return true;
    if (gcmGetFlipStatus() != 0) return false;
    gcmResetFlipStatus();
    g_flip_pending = false;
    return true;
}

void wait_flip() {
    // Bounded, for shutdown only: the display thread polls flip_done instead.
    for (int waited = 0; !flip_done() && waited < 100000; waited += 200) usleep(200);
}

void shutdown() {
    if (!g_gcm) return;
    wait_flip();
    gcmSetWaitFlip(g_gcm);
    sync_rsx();
    rsxFinish(g_gcm, 1);
    g_gcm = nullptr;
}

}  // namespace ps3video
