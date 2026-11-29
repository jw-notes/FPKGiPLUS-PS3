// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.
//
// The PS3 backend, written against the PSL1GHT API (display: rsxutil.*).
//
// The app draws on the CPU into one canvas (cached main memory); present()
// copies it into the RSX's frame buffer, and a display thread has the RSX copy
// that into a scan-out buffer and flip it every vblank (display_main). The
// display thread also handles the system's events. The PS3 pad is mapped onto
// the DualShock 4 bit values platform.h uses: Start is Options and Select is
// the touch pad.

#include "platform/platform.h"

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <vector>

#include <io/pad.h>
#include <ppu-lv2.h>
#include <sys/process.h>
#include <sys/systime.h>
#include <sys/thread.h>
#include <sysmodule/sysmodule.h>
#include <sysutil/sysutil.h>

#include "core/fs.h"
#include "core/log.h"
#include "core/usb_ext.h"
#include "gfx/canvas.h"
#include "platform/rsxutil.h"

// The app's title ID and install folder; Makefile.ps3 passes the same APPID.
#ifndef PS3_APPID
#define PS3_APPID "FPKP30000"
#endif
#define PS3_GAME_DIR "/dev_hdd0/game/" PS3_APPID

namespace platform {

namespace {

std::atomic<bool> g_redraw{true};
std::atomic<bool> g_exit{false};
std::vector<uint32_t> g_canvas;
void* g_host_memory = nullptr;
bool g_video = false;
bool g_circle_enter = false;  // Japanese-style consoles confirm with Circle
// The pad only reports changes; between reports its last state stands.
Pad g_last_pad;
void poll_pads();  // the display thread reads the pads (see read_pad)
// The main (UI) thread's priority. The lv2 scheduler is strictly by priority
// (a lower number runs first): background threads get the same one, so a busy
// UI cannot starve the catalogue loader or downloads.
s32 g_main_priority = 1000;
uint64_t g_last_present = 0;
// The display thread (see display_main) and the lock it shares with present().
std::mutex g_display_lock;
std::atomic<bool> g_display_running{false};
pthread_t g_display_thread;

// The system's overlay (PS button menu, quit screen) is drawn over the app's
// flips: while it is up the app keeps flipping and ignores the pad.
std::atomic<bool> g_overlay_menu{false}, g_overlay_draw{false};

void on_system_event(u64 status, u64 param, void* user) {
    (void)param;
    (void)user;
    switch (status) {
        case SYSUTIL_EXIT_GAME: g_exit = true; break;
        case SYSUTIL_MENU_OPEN: g_overlay_menu = true; break;
        case SYSUTIL_MENU_CLOSE: g_overlay_menu = false; break;
        case SYSUTIL_DRAW_BEGIN: g_overlay_draw = true; break;
        case SYSUTIL_DRAW_END: g_overlay_draw = false; break;
        default: break;
    }
    LOG("system event 0x%04x", (unsigned)status);
    // Draw again once the overlay has gone.
    request_redraw();
}

// The watchdog: which step the main thread is in, and since when.
std::atomic<const char*> g_stage{"start"};
std::atomic<uint64_t> g_stage_since{0};

void* watchdog(void*) {
    const char* reported = nullptr;
    uint64_t reported_since = 0, next_report = 0;
    for (;;) {
        usleep(250 * 1000);
        const char* stage = g_stage.load();
        const uint64_t since = g_stage_since.load(), now = now_ms();
        if (stage != reported || since != reported_since) {
            reported = stage;
            reported_since = since;
            next_report = 500;  // first report after half a second in one step
        }
        const uint64_t stuck = now - since;
        if (stuck >= next_report) {
            LOG("watchdog: main thread in \"%s\" for %llu ms (overlay %d)", stage, (unsigned long long)stuck,
                (int)(g_overlay_menu || g_overlay_draw));
            next_report = next_report < 4000 ? next_report * 2 : next_report + 10000;
        }
    }
    return nullptr;
}

int system_param(int id, int fallback) {
    s32 value = 0;
    return sysUtilGetSystemParamInt(id, &value) == 0 ? value : fallback;
}

}  // namespace

namespace {
// Memory held back for running out: the PS3 build has no C++ exceptions, so a
// failed `new` would end the app, and a crashed app freezes the whole console.
void* g_memory_reserve = nullptr;

void on_out_of_memory() {
    if (g_memory_reserve) {
        free(g_memory_reserve);
        g_memory_reserve = nullptr;
        LOG("memory: EXHAUSTED, 8 MB emergency reserve released (%s)", memory_report().c_str());
        return;
    }
    LOG("memory: EXHAUSTED again, nothing left to release");
    std::set_new_handler(nullptr);
}
}  // namespace

bool init() {
    g_memory_reserve = malloc(8 * 1024 * 1024);
    std::set_new_handler(on_out_of_memory);
    const s32 registered = sysUtilRegisterCallback(SYSUTIL_EVENT_SLOT0, on_system_event, nullptr);
    lib::make_dirs(data_root());
    lib::log_open(data_root() + "/fpkgi-plus.log");
    LOG("system events: callback registered 0x%08x", (unsigned)registered);
    lib::log_set_debug(true);  // pre-release: detailed from the first line (see catalog.cpp)
    ioPadInit(7);
    g_circle_enter = system_param(SYSUTIL_SYSTEMPARAM_ID_ENTER_BUTTON_ASSIGN, 1) == 0;
    sys_ppu_thread_t self;
    if (sysThreadGetId(&self) == 0) sysThreadGetPriority(self, &g_main_priority);
    LOG("threads: main priority %d", (int)g_main_priority);
    pthread_t thread;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64 * 1024);
    if (pthread_create(&thread, &attr, watchdog, nullptr) == 0) pthread_detach(thread);
    pthread_attr_destroy(&attr);
    return true;
}

void mark(const char* stage) {
    g_stage = stage;
    g_stage_since = now_ms();
}

void shutdown() {
    // NTFS keeps changes in its cache until it is unmounted: first, so the
    // drives are safe to unplug once FPKGi+ has closed.
    lib::usb_ext::shutdown();
    if (g_display_running) {
        g_display_running = false;
        pthread_join(g_display_thread, nullptr);
    }
    if (g_video) ps3video::shutdown();
    ioPadEnd();
    sysUtilUnregisterCallback(SYSUTIL_EVENT_SLOT0);
}

[[noreturn]] void exit_app() {
    // Returning to the XMB.
    exit(0);
}

bool exit_requested() { return g_exit; }
bool system_overlay() { return g_overlay_menu || g_overlay_draw; }
// A spinner or arriving images redraw the whole frame on the PPU: 4 a second
// is plenty, and leaves the CPU to the work being waited for.
int animation_interval_ms() { return 250; }

// ---- the display thread ----------------------------------------------------------------
//
// The PS button's menu is drawn over the app's frames, and the console hangs
// when the menu opens while the app is not drawing and flipping (seen here
// when one frame took 600-800 ms to draw, and when frames were only flipped
// again, not drawn). So showing does not depend on drawing: this thread has
// the RSX draw every frame afresh from the app's picture (frame_buffer, which
// present() fills under g_display_lock) and flips it, every vblank.

namespace {


// ---- screenshots for testing ------------------------------------------------
// Write "name" (one shot) or "name count interval_ms" (a series) to
// data/shot_req.txt over FTP; the screen as shown (the scan-out buffer, so
// whatever the TV shows, the system's menu included) is saved at half size to
// data/shots/name.bmp or name-01.bmp, ... The request is read once a second.

struct ShotPlan {
    std::string name;
    int count = 0, taken = 0, interval_ms = 0;
    uint64_t next = 0;
};
ShotPlan g_shots;

void read_shot_request(uint64_t now) {
    const std::string request = data_root() + "/shot_req.txt";
    if (!lib::file_exists(request)) return;
    std::string text;
    lib::read_file(request, text, 4096);
    lib::remove_file(request);
    char name[64] = {0};
    int count = 1, interval = 1000;
    if (sscanf(text.c_str(), "%63s %d %d", name, &count, &interval) < 1) return;
    g_shots.name = lib::safe_file_name(name);
    g_shots.count = count < 1 ? 1 : (count > 99 ? 99 : count);
    g_shots.interval_ms = interval < 100 ? 100 : interval;
    g_shots.taken = 0;
    g_shots.next = now;
    LOG("screenshot: %d of \"%s\" asked for", g_shots.count, g_shots.name.c_str());
}

// Half size, 24-bit bottom-up BMP, from an X8R8G8B8 buffer. Runs with the
// display lock held and no flip queued: `pixels` is the buffer on screen.
std::string capture_half(const u32* pixels) {
    const u32 w = ps3video::display_width / 2, h = ps3video::display_height / 2;
    const u32 row = (w * 3 + 3) & ~3u;
    std::string bmp(54 + (size_t)row * h, '\0');
    auto put16 = [&](size_t at, u32 v) { bmp[at] = (char)(v & 0xFF); bmp[at + 1] = (char)(v >> 8); };
    auto put32 = [&](size_t at, u32 v) { put16(at, v & 0xFFFF); put16(at + 2, v >> 16); };
    bmp[0] = 'B';
    bmp[1] = 'M';
    put32(2, (u32)bmp.size());
    put32(10, 54);
    put32(14, 40);
    put32(18, w);
    put32(22, h);
    put16(26, 1);
    put16(28, 24);
    put32(34, (u32)(row * h));
    const u32 stride = ps3video::color_pitch / 4;
    for (u32 y = 0; y < h; ++y) {
        const u32* src = pixels + (size_t)(y * 2) * stride;
        char* dst = &bmp[54 + (size_t)(h - 1 - y) * row];
        for (u32 x = 0; x < w; ++x) {
            const u32 p = src[x * 2];  // 0x00RRGGBB
            dst[x * 3] = (char)(p & 0xFF);
            dst[x * 3 + 1] = (char)((p >> 8) & 0xFF);
            dst[x * 3 + 2] = (char)((p >> 16) & 0xFF);
        }
    }
    return bmp;
}

void* display_main(void*) {
    // Above the main thread and every worker (downloads, installs, covers),
    // which all run at the main thread's priority: the system's events must
    // not wait for a CPU (lower numbers run first).
    sys_ppu_thread_t self;
    if (sysThreadGetId(&self) == 0) {
        const s32 priority = g_main_priority > 1 ? g_main_priority - 1 : g_main_priority;
        const s32 set = sysThreadSetPriority(self, priority);
        LOG("threads: display priority %d (0x%08x)", (int)priority, (unsigned)set);
    }
    uint64_t flips = 0, waiting_since = 0, longest_wait = 0, next_report = now_ms() + 10000;
    uint64_t next_shot_check = 0, total_flips = 0;
    bool stall_reported = false;
    while (g_display_running) {
        // The system's events are handled here, every millisecond or so, and
        // nowhere else: the PS button's menu waits on them, and the main
        // thread can be inside one long draw for most of a second.
        sysUtilCheckCallback();
        poll_pads();  // so no press is missed while the main thread draws a long frame
        const uint64_t now = now_ms();
        if (now >= next_shot_check) {
            next_shot_check = now + 1000;
            read_shot_request(now);
        }
        std::string shot, shot_path;
        {
            std::lock_guard<std::mutex> l(g_display_lock);
            // A new flip only once the last one has happened, however long
            // the system holds it; meanwhile the events keep being handled.
            if (ps3video::flip_done()) {
                // The buffer on screen is the one flipped last (`current` is
                // the other one), and nothing writes to it until the next copy.
                if (g_shots.taken < g_shots.count && now >= g_shots.next && total_flips > 0) {
                    shot = capture_half(ps3video::color_buffer[ps3video::current ^ 1]);
                    ++g_shots.taken;
                    char suffix[8] = "";
                    if (g_shots.count > 1) snprintf(suffix, sizeof suffix, "-%02d", g_shots.taken);
                    shot_path = data_root() + "/shots/" + g_shots.name + suffix + ".bmp";
                    g_shots.next = now + (uint64_t)g_shots.interval_ms;
                }
                ++total_flips;
                // `current` is off screen now. Every frame shown is drawn
                // afresh, by the RSX from the app's picture: the system draws
                // its PS button menu over the app's frames, and a buffer that
                // is only flipped again stays black.
                ps3video::copy_frame_to(ps3video::current);
                if (waiting_since) {
                    const uint64_t waited = now - waiting_since;
                    if (waited > longest_wait) longest_wait = waited;
                    if (stall_reported) LOG("display: flip completed after %llu ms", (unsigned long long)waited);
                }
                stall_reported = false;
                ps3video::flip();
                waiting_since = now;
                ++flips;
            } else if (!stall_reported && now - waiting_since > 250) {
                stall_reported = true;
                LOG("display: a flip has been held for %llu ms (overlay %d/%d)",
                    (unsigned long long)(now - waiting_since), (int)g_overlay_menu.load(), (int)g_overlay_draw.load());
            }
        }
        if (!shot.empty()) {
            lib::make_dirs(data_root() + "/shots");
            const bool saved = lib::write_file_atomic(shot_path, shot);
            LOG("screenshot: %s %s", shot_path.c_str(), saved ? "saved" : "could not be written");
        }
        if (now >= next_report) {
            LOG("display: %llu flips in 10 s, longest %llu ms%s; %s", (unsigned long long)flips,
                (unsigned long long)longest_wait, system_overlay() ? " (system menu up)" : "",
                memory_report().c_str());
            flips = 0;
            longest_wait = 0;
            next_report = now + 10000;
        }
        usleep(1000);  // let present() take the lock between vblanks
    }
    return nullptr;
}

}  // namespace

// The display thread flips on its own; nothing to do between frames but let
// the system's callbacks run.
void idle_frame() {
    // The display thread flips and handles the system's events on its own.
    mark("idle");
}

namespace {
void start_display_thread() {
    g_display_running = true;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 128 * 1024);
    if (pthread_create(&g_display_thread, &attr, display_main, nullptr) != 0) {
        g_display_running = false;
        LOG("video: the display thread could not start");
    }
    pthread_attr_destroy(&attr);
}
}  // namespace

bool video_start(int preferred) {
    (void)preferred;  // the PS3 draws at the TV's own mode
    if (!g_video) {
        g_host_memory = memalign(1024 * 1024, ps3video::kHostSize);
        if (!g_host_memory || !ps3video::init(g_host_memory, ps3video::kHostSize)) return false;
        g_video = true;
        start_display_thread();
    }
    g_canvas.assign((size_t)ps3video::display_width * ps3video::display_height, 0xFF000000);
    gfx::set_render_scale((float)ps3video::display_height / kHeight);
    return true;
}

int frame_width() { return (int)ps3video::display_width; }
int frame_height() { return (int)ps3video::display_height; }
int output_height() { return (int)ps3video::display_height; }
uint32_t* canvas() { return g_canvas.data(); }

void present() {
    if (!g_video) return;
    mark("present:pace");
    // At most ~30 frames a second, and always a short sleep: drawing the whole
    // frame on the PPU is costly, and while something animates (a spinner) the
    // UI would otherwise keep the CPU from the loader, downloads and the
    // system's own threads (webMAN's FTP server stalls).
    const uint64_t now = now_ms();
    const uint64_t since = now - g_last_present;
    usleep(since < 33 ? (useconds_t)(33 - since) * 1000 : 2000);
    g_last_present = now_ms();
    // Into the RSX's copy of the picture (0xAARRGGBB words are X8R8G8B8 in the
    // PS3's byte order), from which the RSX draws every frame (display_main).
    // The main thread never waits on, or queues, a flip.
    mark("present:lock");
    std::lock_guard<std::mutex> l(g_display_lock);
    mark("present:copy");
    u32* dst = ps3video::frame_buffer;
    const size_t row = (size_t)ps3video::display_width * 4;
    if (ps3video::color_pitch == row) {
        memcpy(dst, g_canvas.data(), row * ps3video::display_height);
    } else {
        for (u32 y = 0; y < ps3video::display_height; ++y)
            memcpy((char*)dst + (size_t)y * ps3video::color_pitch, g_canvas.data() + (size_t)y * ps3video::display_width, row);
    }
    mark("present:done");
}

// The pads' state, kept by the display thread (poll_pads) for read_pad. Each
// port keeps its last report (a pad only reports changes); len 0: no pad.
// g_pad_down: digital buttons (button[2], button[3]) that were down in any
// report since read_pad last took them.
namespace {
constexpr int kPadPorts = 7;
std::mutex g_pad_lock;
padData g_pad_last[kPadPorts];
u16 g_pad_down[kPadPorts][2];
}  // namespace

namespace {
void poll_pads() {
    padInfo info;
    const bool info_ok = ioPadGetInfo(&info) == 0;
    for (int port = 0; port < kPadPorts; ++port) {
        if (!info_ok || !info.status[port]) {
            std::lock_guard<std::mutex> lock(g_pad_lock);
            g_pad_last[port].len = 0;
            continue;
        }
        padData data;
        if (ioPadGetData(port, &data) != 0 || data.len <= 0) continue;
        std::lock_guard<std::mutex> lock(g_pad_lock);
        g_pad_last[port] = data;
        g_pad_down[port][0] |= data.button[2];
        g_pad_down[port][1] |= data.button[3];
    }
}
}  // namespace

Pad read_pad() {
    mark("pad:read");
    Pad pad;
    // The pad is read every time, also while the system's menu is up (as apps
    // whose PS button menu works do); only what it says is thrown away then.
    // Every connected controller counts, whichever port it is on (a pad can
    // come up as player 2, and a remote or virtual pad is another port). Each
    // port keeps its last report: a pad only reports changes.
    // The display thread reads the pads every millisecond or so (poll_pads);
    // here is its last report, with every button that went down since the
    // last frame still held: a quick tap during one long frame (the first
    // frames after starting take about 600 ms) is not lost.
    padData last[kPadPorts];
    bool connected = false;
    {
        std::lock_guard<std::mutex> lock(g_pad_lock);
        for (int port = 0; port < kPadPorts; ++port) {
            last[port] = g_pad_last[port];
            if (last[port].len <= 0) continue;
            connected = true;
            last[port].button[2] |= g_pad_down[port][0];
            last[port].button[3] |= g_pad_down[port][1];
            g_pad_down[port][0] = g_pad_down[port][1] = 0;
        }
    }
    constexpr int kPorts = kPadPorts;
    if (system_overlay()) {
        // The system's menu has the pad; nothing reaches the app (or is held after).
        g_last_pad = Pad();
        return pad;
    }
    pad.connected = connected;
    if (!pad.connected) return pad;
    // Sticks: 0..255, 128 at rest. All four at 0 means the pad sent no analog
    // data (it would read as the sticks pushed fully up-left: a redraw every
    // frame and Left/Up held). A DualShock 3 also drifts well off 128 at rest,
    // more than the shared dead zone allows, so small values count as centred.
    // 64: where the left stick starts acting as the D-pad. A DualShock 3 has
    // been seen resting at 43 off centre (log: "L 121,85"), and with a smaller
    // dead zone that counted as input every frame: the app redrew without end
    // and starved the system's own menu (the PS button "hang") and webMAN.
    auto axis = [](bool analog, unsigned raw) {
        const int v = (int)raw - 128;
        return !analog || std::abs(v) < 64 ? 0 : v;
    };
    // The stick pushed furthest on any pad wins.
    auto further = [](int a, int b) { return std::abs(b) > std::abs(a) ? b : a; };
    uint32_t b = 0;
    for (int port = 0; port < kPorts; ++port) {
        const padData& data = last[port];
        if (data.len <= 0) continue;
        if (data.BTN_UP) b |= kUp;
        if (data.BTN_DOWN) b |= kDown;
        if (data.BTN_LEFT) b |= kLeft;
        if (data.BTN_RIGHT) b |= kRight;
        if (data.BTN_L1) b |= kL1;
        if (data.BTN_R1) b |= kR1;
        if (data.BTN_L2) b |= kL2;
        if (data.BTN_R2) b |= kR2;
        if (data.BTN_L3) b |= kL3;
        if (data.BTN_R3) b |= kR3;
        if (data.BTN_START) b |= kOptions;
        if (data.BTN_SELECT) b |= kTouchPad;
        if (data.BTN_TRIANGLE) b |= kTriangle;
        if (data.BTN_SQUARE) b |= kSquare;
        // The console's own setting decides which of Cross and Circle confirms;
        // the app always means "confirm" by kCross.
        if (data.BTN_CROSS) b |= g_circle_enter ? kCircle : kCross;
        if (data.BTN_CIRCLE) b |= g_circle_enter ? kCross : kCircle;
        static bool logged[kPorts] = {};
        if (!logged[port]) {
            logged[port] = true;
            LOG("pad: port %d, sticks at first read L %u,%u R %u,%u", port, (unsigned)data.ANA_L_H,
                (unsigned)data.ANA_L_V, (unsigned)data.ANA_R_H, (unsigned)data.ANA_R_V);
        }
        const bool analog = data.ANA_L_H || data.ANA_L_V || data.ANA_R_H || data.ANA_R_V;
        pad.lx = further(pad.lx, axis(analog, data.ANA_L_H));
        pad.ly = further(pad.ly, axis(analog, data.ANA_L_V));
        pad.rx = further(pad.rx, axis(analog, data.ANA_R_H));
        pad.ry = further(pad.ry, axis(analog, data.ANA_R_V));
    }
    pad.buttons = b;
    g_last_pad = pad;
    return pad;
}

void set_light_bar(uint32_t) {}

int utc_offset_seconds() {
    // Minutes from UTC, plus an hour while summer time is on.
    const int minutes = system_param(SYSUTIL_SYSTEMPARAM_ID_TIMEZONE, 0);
    const int summer = system_param(SYSUTIL_SYSTEMPARAM_ID_SUMMERTIME, 0);
    return minutes * 60 + (summer ? 3600 : 0);
}

// SYSUTIL_SYSTEMPARAM_ID_TIME_FORMAT: 0 is 12-hour, 1 is 24-hour.
bool clock_24h() { return system_param(SYSUTIL_SYSTEMPARAM_ID_TIME_FORMAT, 1) != 0; }

uint64_t now_ms() {
    static const s64 start = sysGetSystemTime();
    return (uint64_t)((sysGetSystemTime() - start) / 1000);
}

void sleep_ms(int ms) {
    if (ms > 0) usleep((useconds_t)ms * 1000);
}

void request_redraw() { g_redraw = true; }
bool take_redraw() { return g_redraw.exchange(false); }

std::string data_root() { return PS3_GAME_DIR "/USRDIR/data"; }
std::string assets_root() { return PS3_GAME_DIR "/USRDIR/assets"; }
std::string device_secret() { return ""; }

std::string system_language() {
    switch (system_param(SYSUTIL_SYSTEMPARAM_ID_LANG, SYSUTIL_LANG_ENGLISH_US)) {
        case SYSUTIL_LANG_JAPANESE: return "ja";
        case SYSUTIL_LANG_FRENCH: return "fr";
        case SYSUTIL_LANG_SPANISH: return "es";
        case SYSUTIL_LANG_GERMAN: return "de";
        case SYSUTIL_LANG_PORTUGUESE_BR: return "pt-BR";
        default: return "en";
    }
}

// The PS3 reaches its USB ports directly; there is no sandbox to leave.
// NTFS and exFAT drives, which the console cannot read, are mounted by
// FPKGi+ itself (core/usb_ext.h): before the download queue is restored.
bool enable_usb_access() {
    lib::usb_ext::start();
    return true;
}
void install_crash_handler() {}

std::vector<std::string> usb_mount_points() {
    std::vector<std::string> slots;
    for (int i = 0; i < 8; ++i) {
        char path[16];
        snprintf(path, sizeof path, "/dev_usb%03d", i);
        slots.push_back(path);
    }
    // NTFS and exFAT drives FPKGi+ mounted itself, where downloads can go.
    for (const auto& volume : lib::usb_ext::volumes())
        if (volume.writable) slots.push_back(volume.root);
    return slots;
}

std::vector<std::string> internal_document_dirs() { return {}; }

// FPKGi+ plays no sound.
bool audio_open() { return false; }
bool audio_output(const int16_t*) { return false; }
void audio_close() {}

void background_thread_priority() {
    sys_ppu_thread_t self;
    if (sysThreadGetId(&self) == 0) sysThreadSetPriority(self, g_main_priority);
}


// sys_memory_get_user_memory_size (lv2 syscall 352), which PSL1GHT's headers
// do not declare: { u32 total; u32 available; } in bytes.
namespace {
struct Lv2MemoryInfo {
    u32 total, available;
};
LV2_SYSCALL user_memory_size(Lv2MemoryInfo* info) {
    lv2syscall1(352, (u64)(uintptr_t)info);
    return_to_user_prog(s32);
}
}  // namespace

uint64_t free_memory_bytes() {
    Lv2MemoryInfo info{0, 0};
    return user_memory_size(&info) == 0 ? info.available : UINT64_MAX;
}

std::string memory_report() {
    Lv2MemoryInfo info{0, 0};
    if (user_memory_size(&info) != 0) return "free memory unknown";
    return "free memory " + std::to_string(info.available / (1024 * 1024)) + " MB of " +
           std::to_string(info.total / (1024 * 1024)) + " MB";
}

}  // namespace platform
