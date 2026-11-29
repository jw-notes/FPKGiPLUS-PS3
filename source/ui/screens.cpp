// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.

// The store: one tab per category, a grid of game boxes with the focused
// title's details beside it, the details page, and the Downloads tab.
#include "ui/screens.h"

#include <math.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <thread>

#include "core/fs.h"
#include "core/log.h"
#include "core/usb_ext.h"
#include "core/text.h"
#include "core/worker.h"
#include "gfx/image_cache.h"
#include "net/archive.h"
#include "platform/platform.h"
#include "store/covers.h"
#include "store/downloads.h"
#include "store/installer.h"
#include "store/ps3_install_task.h"
#include "store/ps3_license.h"
#include "store/metadata.h"
#include "store/homebrew_updates.h"
#include "store/updater.h"
#include "store/prefetch.h"
#include "ui/app.h"
#include "ui/overlays.h"
#include "ui/widgets.h"

#ifdef LIB_VERSION
#define LIB_VERSION_STR LIB_VERSION
#else
#define LIB_VERSION_STR "dev"
#endif

namespace ui {
void choose_usb_drive(std::function<void()> selected);

std::string download_location_name(const std::string& path);  // "Console", "USB drive 0"

using gfx::Canvas;
using gfx::Color;
using gfx::Face;
using gfx::Rect;
using store::Category;
using store::Item;
using namespace platform;

namespace {

// The order of the tabs; empty categories get no tab. PS5 is never shown:
// a PS4 cannot install PS5 packages.
#ifdef LIB_PS3
// PS3 titles ("Games"), then the classics by generation, then the add-ons.
const Category kTabOrder[] = {Category::Games,  Category::PS2,     Category::PS1,      Category::PSP,
                              Category::DLC,    Category::Themes,  Category::Avatars,  Category::Demos,
                              Category::Updates, Category::Apps,   Category::Homebrew, Category::Emulators};
#else
const Category kTabOrder[] = {Category::Games,   Category::Updates,  Category::DLC,    Category::Apps,
                              Category::Homebrew, Category::Emulators, Category::Themes, Category::Avatars,
                              Category::Demos,   Category::PS1,      Category::PS2,    Category::PSP};
#endif

// What the case's band adds after the platform for content that is not a
// whole game: "PS3 · DEMO", "PS3 · DLC".
const char* box_tag(const Item& item) {
    switch (item.category) {
        case Category::DLC: return "DLC";
        case Category::Demos: return "DEMO";
        case Category::Themes: return "THEME";
        case Category::Avatars: return "AVATAR";
        case Category::Updates: return "UPDATE";
        default: return nullptr;
    }
}

// The case a title is drawn in: its list's platform, or PS5 for a PS5
// package found in another list, otherwise PS4.
BoxStyle box_style(const Item& item) {
    switch (item.category) {
    case Category::PS1: return BoxStyle::PS1;
    case Category::PS2: return BoxStyle::PS2;
    case Category::PSP: return BoxStyle::PSP;
#ifdef LIB_PS3
    default:
        // PKGi lists mark PSN classics in the name: "Crash Bandicoot (PSX)",
        // "Okage (PS2 Classic)".
        if (lib::icontains(item.name, "(PSX)") || lib::icontains(item.name, "(PS1")) return BoxStyle::PS1;
        if (lib::icontains(item.name, "(PS2")) return BoxStyle::PS2;
        if (lib::icontains(item.name, "(PSP)")) return BoxStyle::PSP;
        return BoxStyle::PS3;  // the PS3 build's own games, apps and add-ons
#else
    default: return item.ps5 ? BoxStyle::PS5 : BoxStyle::PS4;
#endif
    }
}

bool g_loading = false;
std::string g_search;  // shared by every tab

void forget_file_states();

// Queues a download (the primary "Download" action), with a toast.
void get_item_direct(const Item& item) {
    const auto queue = [item] {
        if (!store::downloads().add(item)) {
            app().toast("Could not queue " + item.name + ". Check its download destination.");
            return;
        }
        // A game whose list row gives no licence: its unlock key from the DLC
        // list comes too (one already downloaded or queued is left alone).
        int keys = 0;
        for (const Item& key : store::unlock_keys_for(item)) {
            if (store::downloads().contains(key.url) ||
                store::Downloads::file_state(key) == store::Downloads::FileState::Complete)
                continue;
            if (store::downloads().add(key)) ++keys;
        }
        app().toast(keys ? "Downloading " + item.name + " and its unlock key" : "Downloading " + item.name);
    };
    for (const auto& job : store::downloads().snapshot()) {
        if (job.item.url == item.url && (job.state == store::JobState::Paused ||
            job.state == store::JobState::Queued || job.state == store::JobState::Downloading)) {
            queue();
            return;
        }
    }
    auto cat = store::catalog();
    if (cat->config().download_to_usb &&
        !store::resolve_download_destination(cat->config(), store::connected_usb_drives())) {
        choose_usb_drive(queue);
        return;
    }
    queue();
}

std::vector<Category> visible_categories() {
    std::vector<Category> out;
    const auto cat = store::catalog();
    if (!cat->loaded()) return out;
    for (Category c : kTabOrder)
        if (!cat->items(c).empty()) out.push_back(c);
    return out;
}

std::string size_text(uint64_t bytes) { return lib::format_bytes(bytes); }

std::string version_text(const Item& item) {
    std::string v = item.version;
    if (v.empty() || v == "?.??") return "";
    // "01.04" -> "1.04"
    if (v.size() > 1 && v[0] == '0' && v[1] != '.') v = v.substr(1);
    return "v" + v;
}

std::string duration_text(double seconds) {
    if (seconds <= 0 || seconds > 360000) return "";
    const int s = (int)seconds;
    char buf[32];
    if (s >= 3600) snprintf(buf, sizeof buf, "%d h %02d min left", s / 3600, (s % 3600) / 60);
    else if (s >= 60) snprintf(buf, sizeof buf, "%d min left", s / 60);
    else snprintf(buf, sizeof buf, "%d s left", s);
    return buf;
}

// What the console and the download folder say about a title. InstallIssue:
// an install that stalled or failed and still holds its PKG (installer.h).
// InXmb (PS3): the PKG was handed to the console's installer and waits in the
// XMB to be installed from there.
// InXmbDownload (PS3): the XMB's Download Manager is downloading it in the
// background.
enum class Status { None, Installed, Installing, InstallIssue, Removing, Downloaded, InXmb, InXmbDownload, Partial, Queued, Downloading, Paused };

struct StatusInfo {
    Status status = Status::None;
    float progress = 0;  // for Downloading / Paused
};

std::string item_install_path(const Item& item, const std::vector<store::Job>& jobs);

StatusInfo status_of(const Item& item, const std::vector<store::Job>& jobs) {
    StatusInfo s;
    if (store::app_removal_pending(item)) { s.status = Status::Removing; return s; }
    const std::string install_path = item_install_path(item, jobs);
    if (store::installation_uses_file(install_path)) {
        const auto attention = store::installation_progress(install_path).attention;
        // Verified but its task is not released: the title is installed, and
        // is shown so; only the PKG waits (see the Downloads row).
        if (attention != store::InstallAttention::ReleaseStalled) {
            s.status = attention == store::InstallAttention::None ? Status::Installing : Status::InstallIssue;
            return s;
        }
    }
    for (const auto& j : jobs) {
        if (j.item.url != item.url) continue;
        if (j.state == store::JobState::Downloading) {
            s.status = Status::Downloading;
            s.progress = j.total ? (float)((double)j.done / (double)j.total) : 0.f;
            return s;
        }
        if (j.state == store::JobState::Paused) {
            s.status = Status::Paused;
            s.progress = j.total ? (float)((double)j.done / (double)j.total) : 0.f;
            return s;
        }
        if (j.state == store::JobState::Queued) {
            s.status = Status::Queued;
            return s;
        }
    }
    if (store::is_installed(item)) s.status = Status::Installed;
    return s;
}

// The download folder's state is a file check: cached per title, refreshed
// when screens are resumed and downloads finish.
std::map<std::string, store::Downloads::FileState> g_file_states;
store::Downloads::FileState file_state(const Item& item) {
    static uint64_t revision = 0;
    const uint64_t current = store::downloads().revision();
    if (revision != current) { g_file_states.clear(); revision = current; }
    auto found = g_file_states.find(item.url);
    if (found != g_file_states.end()) return found->second;
    const auto s = store::Downloads::file_state(item);
    g_file_states[item.url] = s;
    return s;
}
void forget_file_states() { g_file_states.clear(); }

// The X button's label for a downloaded package. On the PS3 the XMB does the
// installing: X hands the PKG over and explains where to install it from.
std::string install_label(bool installed = false, bool update = false) {
#ifdef LIB_PS3
    (void)installed;
    (void)update;
    return "Send to XMB";
#else
    if (!store::installer_ready()) return "How to install";
    return update ? "Install update" : installed ? "Reinstall" : "Install";
#endif
}

#ifdef LIB_PS3
void show_xmb_install_help(const Item& item, const std::string& detail = "") {
    const std::string after = item.category == Category::Themes
        ? "After installing, select the theme in Settings > Theme Settings."
        : "Finish installing it there before trying to use it.";
    open_menu("How to install " + item.name, {{"OK", nullptr, [] {}, nullptr}},
              "On the XMB go to " + std::string(store::kXmbInstallPlace) +
              ", select the package and press X. " + after +
              (detail.empty() ? "" : "\n\n" + detail));
}
#endif

void run_install(const std::string& path, const Item& item);

#ifdef LIB_PS3
// A PKG on an NTFS or exFAT drive: the XMB cannot read those, so it is
// copied to the console's packages folder first (on its own thread: a large
// PKG takes minutes), then handed over as usual. The PKG on the drive stays.
std::set<std::string> g_copying;  // UI thread only

void copy_then_install(const std::string& path, const Item& item) {
    if (g_copying.count(path)) {
        app().toast(item.name + " is already being copied to the console.");
        return;
    }
    const std::string dest = lib::join_path(store::console_download_path(), lib::file_name(path));
    const uint64_t size = lib::file_size(path);
    if (size == 0) { app().toast("Could not read " + lib::file_name(path) + "."); return; }
    // The same PKG already on the console: nothing to copy.
    if (lib::file_exists(dest) && lib::file_size(dest) == size) { run_install(dest, item); return; }
    uint64_t free_bytes = 0;
    if (lib::free_space(store::console_download_path(), free_bytes) && free_bytes < size + store::kStorageReserve) {
        app().toast("Not enough free space on the console to copy " + item.name + ": it needs " + lib::format_bytes(size) +
                    ", " + lib::format_bytes(free_bytes) + " is free.");
        return;
    }
    g_copying.insert(path);
    app().toast("Copying " + item.name + " (" + lib::format_bytes(size) + ") to the console for the XMB...");
    std::thread([path, dest, size, item] {
        std::string problem;
        const std::string temp = dest + ".copy";  // not a name the Downloads tab lists
        lib::make_dirs(store::console_download_path());
        lib::remove_file(temp);
        FILE* in = lib::open_file(path, "rb");
        FILE* out = in ? fopen(temp.c_str(), "wb") : nullptr;
        if (!in) problem = "the PKG on the USB drive could not be opened";
        else if (!out) problem = "the console's packages folder could not be written";
        uint64_t done = 0, told_at = platform::now_ms();
        if (in && out) {
            constexpr size_t kChunk = 1 << 20;
            std::unique_ptr<char[]> buffer(new char[kChunk]);
            size_t n;
            while ((n = fread(buffer.get(), 1, kChunk, in)) > 0) {
                if (fwrite(buffer.get(), 1, n, out) != n) { problem = "writing to the console failed"; break; }
                done += n;
                if (platform::now_ms() - told_at >= 15000) {
                    told_at = platform::now_ms();
                    const int percent = (int)(done * 100 / size);
                    const std::string name = item.name;
                    lib::post([name, percent] { app().toast("Copying " + name + " to the console: " + std::to_string(percent) + "%"); });
                }
            }
            if (problem.empty() && (ferror(in) || done != size)) problem = "reading the USB drive failed";
        }
        if (in) fclose(in);
        if (out && fclose(out) != 0 && problem.empty()) problem = "writing to the console failed";
        if (problem.empty() && !lib::rename_file(temp, dest)) problem = "the copy could not be renamed";
        if (!problem.empty()) lib::remove_file(temp);
        LOG("usb: copy %s -> %s: %s", path.c_str(), dest.c_str(), problem.empty() ? "done" : problem.c_str());
        lib::post([path, dest, item, problem] {
            g_copying.erase(path);
            forget_file_states();
            if (!problem.empty()) { app().toast("Could not copy " + item.name + " to the console: " + problem + "."); return; }
            run_install(dest, item);
        });
    }).detach();
}
#endif

// Installs a downloaded package (PS4) or hands it to the XMB (PS3) and says
// what happens next: on the PS3 in a box with the steps, as it needs doing
// on the XMB.
void run_install(const std::string& path, const Item& item) {
#ifdef LIB_PS3
    if (lib::usb_ext::handles(path)) {
        if (const std::string self = store::self_install_problem(path, item); !self.empty()) {
            app().toast(self);
            return;
        }
        copy_then_install(path, item);
        return;
    }
#endif
    const auto result = store::install_local(path, item);
    // The PKG may have moved (PS3: into the XMB's install list).
    forget_file_states();
#ifdef LIB_PS3
    if (result.ok) {
        // The steps already name the XMB's place; add only what else happened.
        show_xmb_install_help(item, result.note);
        return;
    }
#endif
    app().toast(result.message);
}

StatusInfo full_status(const Item& item, const std::vector<store::Job>& jobs) {
    StatusInfo s = status_of(item, jobs);
    if (s.status != Status::None) return s;
#ifdef LIB_PS3
    if (store::waiting_for_xmb(item)) {
        s.status = Status::InXmb;
        return s;
    }
    if (store::in_xmb_downloads(item)) {
        s.status = Status::InXmbDownload;
        return s;
    }
#endif
    const auto f = file_state(item);
    if (f == store::Downloads::FileState::Complete) s.status = Status::Downloaded;
    else if (f == store::Downloads::FileState::Partial) s.status = Status::Partial;
    return s;
}

const char* status_label(Status s) {
    switch (s) {
        case Status::Installed: return "Installed";
        case Status::Installing: return "Installing";
        case Status::InstallIssue: return "Install needs attention";
        case Status::Removing: return "Removing...";
        case Status::Downloaded: return "Downloaded";
        case Status::InXmb: return "Install from the XMB";
        case Status::InXmbDownload: return "Downloading in the XMB";
        case Status::Partial: return "Partly downloaded";
        case Status::Queued: return "Queued";
        case Status::Downloading: return "Downloading";
        case Status::Paused: return "Paused";
        default: return "";
    }
}

// One line for a row. Installing and its progress while it runs; Installed
// only once verified; the stalled states say what is kept.
std::string install_progress_text(const store::InstallTaskProgress& progress) {
    switch (progress.attention) {
        case store::InstallAttention::VerificationStalled: return "Downloaded - installation not verified; PKG kept";
        case store::InstallAttention::ReleaseStalled: return "Installed - install task not released; PKG kept";
        case store::InstallAttention::FailedTaskHeld: return "Downloaded - installation failed; task not released; PKG kept";
        default: break;
    }
    if (progress.state == store::InstallTaskState::Complete) return "Installed";
    if (progress.message == "Finalizing installation...") return progress.message;
    if (progress.percent < 0) return progress.state == store::InstallTaskState::Unknown ? "Checking installation..." : "Preparing installation...";
    std::string text = "Installing " + std::to_string(progress.percent) + "%";
    if (progress.total) text += " - " + lib::format_bytes(std::min(progress.done, progress.total)) + " of " + lib::format_bytes(progress.total);
    return text;
}

std::string item_install_path(const Item& item, const std::vector<store::Job>& jobs) {
    const std::string path = store::package_path(item);
    if (store::installation_uses_file(path)) return path;
    for (const auto& job : jobs)
        if (job.item.title_id == item.title_id && store::installation_uses_file(job.path)) return job.path;
    return path;
}

Color status_color(Status s) {
    const Theme& t = theme();
    switch (s) {
        case Status::Installed: return t.success;
        case Status::InstallIssue:
        case Status::Downloaded: return t.warning;
        case Status::Partial: return gfx::rgb(0xE59A5C);
        case Status::Paused: return t.muted;
        default: return t.accent;
    }
}

// A small round badge on a box's corner: a tick (installed), an arrow
// (downloaded), dots (partly downloaded or queued), pause bars (paused).
void draw_badge(Canvas& c, int cx, int cy, int r, Status s) {
    if (s == Status::None || s == Status::Downloading) return;
    const Color col = status_color(s);
    c.fill_circle(cx, cy, r + 3, gfx::rgb(0x0A0F1C));
    c.fill_circle(cx, cy, r, col);
    const Color ink = gfx::rgb(0x0A0F1C);
    const float th = std::max(2.f, r / 4.f);
    if (s == Status::Installed) {
        c.line(cx - r * 0.45f, cy + r * 0.02f, cx - r * 0.1f, cy + r * 0.38f, th, ink);
        c.line(cx - r * 0.1f, cy + r * 0.38f, cx + r * 0.5f, cy - r * 0.35f, th, ink);
    } else if (s == Status::Downloaded) {
        c.line(cx, cy - r * 0.5f, cx, cy + r * 0.3f, th, ink);
        c.line(cx - r * 0.35f, cy, cx, cy + r * 0.35f, th, ink);
        c.line(cx + r * 0.35f, cy, cx, cy + r * 0.35f, th, ink);
    } else if (s == Status::Paused) {
        c.fill({cx - (int)(r * 0.32f), cy - (int)(r * 0.4f), std::max(2, (int)(r * 0.22f)), (int)(r * 0.8f)}, ink);
        c.fill({cx + (int)(r * 0.1f), cy - (int)(r * 0.4f), std::max(2, (int)(r * 0.22f)), (int)(r * 0.8f)}, ink);
    } else {
        for (int i = -1; i <= 1; ++i) c.fill_circle(cx + (int)(i * r * 0.42f), cy, std::max(2, r / 6), ink);
    }
}

// What can be done about an install that stalled or failed while the console
// still holds its task (store/installer.h). Nothing here deletes the PKG.
void open_install_recovery(const std::string& path, const std::string& name) {
    const auto progress = store::installation_progress(path);
    if (!store::installation_uses_file(path) || progress.attention == store::InstallAttention::None) return;
    const auto report = [](const std::string& message) {
        forget_file_states();
        app().toast(message);
    };
    std::vector<MenuItem> items;
    items.push_back({progress.attention == store::InstallAttention::FailedTaskHeld ? "Try releasing the task again" : "Check again",
                     nullptr, [path, report] {
                         std::string message;
                         store::recheck_installation(path, message);
                         report(message);
                     }, nullptr});
    if (progress.attention == store::InstallAttention::VerificationStalled)
        items.push_back({"Stop waiting", nullptr, [path, name, report] {
            confirm("Stop waiting for " + name + "?",
                    "FPKGi+ asks the console to release this install task. The title is not marked as installed and the "
                    "PKG is kept, so Install can be tried again.",
                    "Stop waiting", [path, report] {
                        std::string message;
                        store::abandon_installation(path, false, message);
                        report(message);
                    });
        }, nullptr});
    MenuItem forget{"Forget install task", nullptr, [path, name, report] {
        confirm("Forget the install task for " + name + "?",
                "Only after its entry is gone from Notifications > Downloads on the console (removed, or finished there). "
                "FPKGi+ stops tracking the task and protecting the PKG. The PKG itself is kept.",
                "Forget task", [path, report] {
                    std::string message;
                    store::abandon_installation(path, true, message);
                    report(message);
                });
    }, nullptr};
    forget.destructive = true;
    items.push_back(forget);
    open_menu("Resolve installation", std::move(items), progress.message);
}

// The focused title's cover, enlarged until it is a blur, behind the page.
class Backdrop {
public:
    // The blurred cover under two gradients used to be blended every frame
    // (millions of pixels): it is composed once per cover and theme, then
    // each frame is one plain copy.
    void draw(Canvas& c, const std::string& art) {
        const bool plain = arcade() || art.empty();
        const std::string want = plain ? std::string(arcade() ? "arcade" : "plain") : art;
        if (want != source_ || c.pixel_width() != frame_.w) {
            const gfx::Image* small = plain ? nullptr : gfx::image_get(art, 32, 18, gfx::Fit::Cover);
            if (plain || small || frame_.empty()) {
                frame_.w = c.pixel_width();
                frame_.h = c.pixel_height();
                frame_.px.assign((size_t)frame_.w * frame_.h, 0xFF000000u);
                frame_.opaque = true;
                frame_.density = c.scale();
                Canvas on(frame_.px.data(), frame_.w, frame_.h, c.width(), c.height());
                draw_background(on);
                if (small) {
                    // Bilinear enlargement of a tiny copy: a soft blur for free.
                    gfx::Image blur = gfx::scale_image(*small, frame_.w, frame_.h);
                    blur.density = c.scale();
                    on.draw_image(blur, 0, 0, 80);
                    const Theme& t = theme();
                    // Darker towards the bottom, where text sits.
                    on.fill_vgradient({0, 0, c.width(), c.height()}, gfx::with_alpha(t.bg, 120), gfx::with_alpha(t.bg, 225));
                }
                if (plain || small) source_ = want;  // else: the cover is still loading, asked again next frame
            }
        }
        c.draw_image(frame_, 0, 0);
    }

private:
    std::string source_;
    gfx::Image frame_;
};

// ---- the store tab -----------------------------------------------------------------

constexpr int kBoxW = 150;
constexpr int kColPitch = 190;
constexpr int kRowPitch = 262;
constexpr int kCols = 6;
constexpr int kRows = 3;
constexpr int kGridX = kMarginX;
constexpr int kGridY = 222;
constexpr int kPanelX = kMarginX + kCols * kColPitch + 24;  // 1260

class StoreScreen : public Screen {
public:
    StoreScreen(int tab, Category category) : tab_(tab), category_(category) { rebuild(); }

    int tab() const override { return tab_; }
    bool own_background() const override { return true; }
    bool animating() const override { return g_loading; }

    std::vector<Hint> hints() const override {
        return {{kCircle, "Quit"}, {kTriangle, "Sort & filter"}, {kSquare, "Search"}, {kOptions, "Queue"},
                {kCross, "Open"}};
    }

    void resumed() override {
        forget_file_states();
        store::refresh_installed();
        // A tab is "resumed" right after it is made, which ordered the whole
        // list a second time (114 ms for the DLC on the PS3): not again so soon.
        if (platform::now_ms() - built_at_ >= 500) rebuild();
    }

    void update(const Input& in) override {
        if (in.press(kCircle)) {
            const int running = store::downloads().active();
            confirm("Quit FPKGi+?",
                    running ? "Downloads stop now and continue the next time FPKGi+ is opened. Installs the console "
                              "has started carry on."
                            : "",
                    "Quit", [] { app().quit(); });
            return;
        }
        if (in.press(kTriangle)) {
            open_options_menu(category_);
            return;
        }
        if (in.press(kSquare) || in.press(kTouchPad)) {
            open_keyboard("Search by name or title ID", g_search, KeyboardKind::Text, [](const std::string& text) {
                g_search = lib::trim(text);
            });
            return;
        }
        if (order_.empty()) return;
        nav_.update(in, (int)order_.size(), cols(), rows());
        if (arcade()) {  // a list: left and right jump a page
            if (in.repeat(kLeft)) nav_.index = std::max(0, nav_.index - rows());
            if (in.repeat(kRight)) nav_.index = std::min((int)order_.size() - 1, nav_.index + rows());
            nav_.clamp((int)order_.size(), cols(), rows());
        }
        // X opens the title's page, where Download / Install / Pause live.
        if (in.press(kCross)) app().push(make_details_screen(current()));
        // OPTIONS queues a download straight away, so a pile of titles can be
        // sent to the background queue without opening each one.
        else if (in.press(kOptions)) {
            const Item& it = current();
            if (store::is_installed(it)) app().toast(it.name + " is already installed.");
            else if (store::Downloads::file_state(it) == store::Downloads::FileState::Complete)
                run_install(store::package_path(it), it);
            else get_item_direct(it);
        }
    }

    void draw(Canvas& c) override {
        const Theme& t = theme();
        const auto cat = store::catalog();
        backdrop_.draw(c, order_.empty() ? "" : store::cover_source(current()));
        if (!cat->loaded()) {
            draw_loading(c, {0, kContentTop, c.width(), kFooterTop - kContentTop}, "Reading your content lists\xE2\x80\xA6");
            return;
        }
        if (cat->total() == 0) {
            std::string body =
                "Add content list URLs in Settings > Content sources, or place GAMES.json and other category files in " +
                lib::join_path(platform::data_root(), "ContentJSONs") + ".";
            for (const auto& p : cat->problems()) body += "  " + p + ".";
            draw_message(c, {0, kContentTop, c.width(), kFooterTop - kContentTop}, "No content yet", body);
            return;
        }

        // Title row: category, count, search, sort.
        const int y0 = 150;
        int x = kGridX;
        std::string heading = store::category_name(category_);
        if (category_ == Category::Homebrew && cat->config().homebrew_category != "All")
            heading += " / " + cat->config().homebrew_category;
        x += gfx::draw_text(c, Face::SansBold, 40, x, y0, heading, t.text) + 20;
        const std::string count = lib::format_count(order_.size()) + (order_.size() == 1 ? " title" : " titles");
        gfx::draw_text(c, Face::Sans, kSmallPx, x, y0 + 14, count, t.muted);
        x += gfx::text_width(Face::Sans, kSmallPx, count) + 20;
        if (!g_search.empty())
            draw_chip(c, x, y0 + 8, "Search: " + gfx::ellipsize(Face::SansSemiBold, 22, g_search, 300), t.accent_text,
                      t.accent);
        const std::string sort = sort_label();
        gfx::draw_text(c, Face::Sans, kSmallPx, kPanelX - 40 - gfx::text_width(Face::Sans, kSmallPx, sort), y0 + 14, sort,
                       t.faint);

        if (order_.empty()) {
            draw_message(c, {kGridX, kGridY, kCols * kColPitch, kRows * kRowPitch}, "Nothing matches",
                         g_search.empty() ? "No titles here in the regions chosen in Options."
                                          : "No title's name or title ID starts with \"" + g_search + "\".");
            return;
        }

        const auto jobs = store::downloads().snapshot();
        const auto& items = cat->items(category_);
        if (arcade()) {
            draw_arcade_list(c, items, jobs);
            draw_panel_for(c, current(), full_status(current(), jobs));
            return;
        }
        const int first = nav_.top_row * kCols;
        const int last = std::min((int)order_.size(), first + kCols * kRows);
        const int box_h = box_height(kBoxW);
        // Covers of the next rows start loading before they are reached.
        for (int i = last; i < std::min((int)order_.size(), last + kCols * 2); ++i) {
            const Item& it = items[order_[i]];
            const int bw = kBoxW - 2 * (kBoxW * 3 / 100);
            if (!it.cover_url.empty())
                gfx::image_get(store::cover_source(it), bw, box_h - bw * 135 / 1000, gfx::Fit::Cover);
        }
        Rect focus_rect;
        for (int i = first; i < last; ++i) {
            const Item& it = items[order_[i]];
            const int col = (i - first) % kCols, row = (i - first) / kCols;
            const Rect r{kGridX + col * kColPitch, kGridY + row * kRowPitch, kBoxW, box_h};
            const bool focused = i == nav_.index;
            if (focused) {
                focus_rect = r;
                continue;  // drawn last, larger, over its neighbours
            }
            draw_tile(c, r, it, full_status(it, jobs), false);
        }
        if (!focus_rect.empty()) {
            const Item& it = current();
            const int grow = 10;
            const Rect r{focus_rect.x - grow, focus_rect.y - grow * 5 / 4, focus_rect.w + 2 * grow,
                         box_height(focus_rect.w + 2 * grow)};
            draw_tile(c, r, it, full_status(it, jobs), true);
        }
        draw_scrollbar(c, {kPanelX - 22, kGridY, 6, kRows * kRowPitch - 40}, nav_.top_row,
                       kRows, ((int)order_.size() + kCols - 1) / kCols);
        draw_panel_for(c, current(), full_status(current(), jobs));
    }

private:
    const Item& current() const { return store::catalog()->items(category_)[order_[nav_.index]]; }

    std::string sort_label() const {
        const auto& cfg = store::catalog()->config();
        const char* by = cfg.sort == "size" ? "size" : cfg.sort == "region" ? "region" : cfg.sort == "titleid" ? "title ID" : "name";
        return std::string("Sorted by ") + by + (cfg.ascending ? "" : ", reversed");
    }

    void rebuild() {
        const uint64_t started = platform::now_ms();
        rebuild_order();
        const uint64_t took = platform::now_ms() - started;
        if (took > 50) LOG("grid: %s ordered in %llu ms", store::category_name(category_), (unsigned long long)took);
    }

    void rebuild_order() {
        const auto cat = store::catalog();
        std::string keep = order_.empty() || nav_.index >= (int)order_.size() ? "" : current().url;
        order_.clear();
        if (!cat->loaded()) return;
        const auto& items = cat->items(category_);
        const auto& cfg = cat->config();
        const std::string q = lib::lower(g_search);
        for (int i = 0; i < (int)items.size(); ++i) {
            const Item& it = items[i];
            if (category_ == Category::Homebrew && cfg.homebrew_category != "All" &&
                it.homebrew_category != cfg.homebrew_category) continue;
            if (!store::region_shown(cfg, it.region)) continue;
            if (!q.empty() && !lib::icontains(it.name, q) && !lib::starts_with(lib::lower(it.title_id), q)) continue;
            order_.push_back(i);
        }
        // The sort setting is read once, and names compare by the lower-case
        // keys made when the list was read: no allocation per comparison.
        enum class By { Name, Size, Region, TitleId };
        const By by = cfg.sort == "size" ? By::Size : cfg.sort == "region" ? By::Region
                    : cfg.sort == "titleid" ? By::TitleId : By::Name;
        auto key_less = [&](int a, int b) {
            const Item& x = items[a];
            const Item& y = items[b];
            if (by == By::Size && x.size != y.size) return x.size < y.size;
            if (by == By::Region && x.region != y.region) return x.region < y.region;
            if (by == By::TitleId && x.title_id != y.title_id) return x.title_id < y.title_id;
            if (x.name_key != y.name_key) return lib::natural_less(x.name_key, y.name_key);
            return a < b;
        };
        std::stable_sort(order_.begin(), order_.end(), [&](int a, int b) {
            return cfg.ascending ? key_less(a, b) : key_less(b, a);
        });
        nav_.index = 0;
        for (int i = 0; i < (int)order_.size(); ++i)
            if (items[order_[i]].url == keep) nav_.index = i;
        nav_.top_row = std::max(0, nav_.index / cols() - 1);
        nav_.clamp((int)order_.size(), cols(), rows());
        built_search_ = g_search;
        built_at_ = platform::now_ms();
    }

    static constexpr int kListRows = 12;
    static constexpr int kListPitch = 58;
    int cols() const { return arcade() ? 1 : kCols; }
    int rows() const { return arcade() ? kListRows : kRows; }

    // The arcade theme's picker: a double-framed black box of numbered names in
    // the pixel font; the cursor is a solid bar with a blinking arrow.
    void draw_arcade_list(Canvas& c, const std::vector<Item>& items, const std::vector<store::Job>& jobs) {
        const Theme& t = theme();
        const int x = kGridX, w = kPanelX - 40 - kGridX, y0 = kGridY - 12, h = kListRows * kListPitch + 28;
        c.fill({x, y0, w, h}, gfx::rgb(0x000000));
        c.stroke_rounded({x, y0, w, h}, 0, 4, t.divider);
        c.stroke_rounded({x + 8, y0 + 8, w - 16, h - 16}, 0, 2, t.accent);
        const int first = nav_.top_row, last = std::min((int)order_.size(), first + kListRows);
        const int line = gfx::font_metrics(Face::Pixel, 24).line_height;
        const int small = gfx::font_metrics(Face::Pixel, 16).line_height;
        for (int i = first; i < last; ++i) {
            const Item& it = items[order_[i]];
            const bool on = i == nav_.index;
            const Rect row{x + 14, y0 + 14 + (i - first) * kListPitch, w - 28, kListPitch - 4};
            if (on) c.fill(row, t.accent);
            const int ty = row.y + (row.h - line) / 2;
            if (on && blink_on()) gfx::draw_text(c, Face::Pixel, 24, row.x + 12, ty, ">", t.focus);
            char number[16];
            snprintf(number, sizeof number, "%03d", i + 1);
            gfx::draw_text(c, Face::Pixel, 24, row.x + 48, ty, number, on ? t.focus : t.faint);
            const StatusInfo s = full_status(it, jobs);
            std::string right = size_text(it.size);
            if (s.status == Status::Downloading) right = std::to_string((int)lround(s.progress * 100)) + "%";
            else if (s.status != Status::None) right = status_label(s.status);
            for (char& ch : right) ch = ch >= 'a' && ch <= 'z' ? (char)(ch - 32) : ch;
            const int rw = gfx::text_width(Face::Pixel, 16, right);
            gfx::draw_text(c, Face::Pixel, 16, row.right() - 16 - rw, row.y + (row.h - small) / 2, right,
                           on ? t.accent_text : s.status != Status::None ? status_color(s.status) : t.muted);
            std::string name = it.name;
            for (char& ch : name) ch = ch >= 'a' && ch <= 'z' ? (char)(ch - 32) : ch;
            draw_ticker(c, Face::Pixel, 24, row.x + 144, ty, row.w - 144 - rw - 40, name, on ? t.accent_text : t.text, on);
        }
        draw_scrollbar(c, {kPanelX - 22, y0, 6, h}, nav_.top_row, kListRows, (int)order_.size());
    }

    void draw_tile(Canvas& c, const Rect& r, const Item& it, const StatusInfo& s, bool focused) {
        const Theme& t = theme();
        if (focused) {
            // A glow, then the ring, around the case.
            c.fill_rounded({r.x - 14, r.y - 14, r.w + 28, r.h + 28}, 20, gfx::with_alpha(t.accent, 50));
            c.stroke_rounded({r.x - 7, r.y - 7, r.w + 14, r.h + 14}, 12, 4, t.focus);
        }
        draw_game_box(c, r, store::cover_source(it), it.name, box_style(it), !focused, box_tag(it));
        draw_badge(c, r.right() - 14, r.y + 14 + r.w * 135 / 1000, 14, s.status);
        if (s.status == Status::Downloading || s.status == Status::Queued)
            draw_progress(c, {r.x + 10, r.bottom() - 18, r.w - 20, 8}, s.progress);
        const int px = focused ? 24 : 22;
        const Face face = focused ? Face::SansBold : Face::SansSemiBold;
        const int ty = r.bottom() + (focused ? 14 : 12);
        draw_ticker(c, face, px, r.x, ty, kColPitch - 14, it.name, focused ? t.text : t.muted, focused);
    }

    void draw_panel_for(Canvas& c, const Item& it, const StatusInfo& s) {
        const Theme& t = theme();
        const Rect panel{kPanelX, kGridY - 30, 1920 - kMarginX - kPanelX, kRows * kRowPitch + 10};
        c.fill_rounded(panel, 22, gfx::with_alpha(t.surface, 205));
        const int bw = 230, bh = box_height(bw);
        const Rect box{panel.x + (panel.w - bw) / 2, panel.y + 34, bw, bh};
        draw_game_box(c, box, store::cover_source(it), it.name, box_style(it), true, box_tag(it));
        draw_badge(c, box.right() - 18, box.y + 18 + bw * 135 / 1000, 18, s.status);
        int y = box.bottom() + 26;
        const int tx = panel.x + 34, tw = panel.w - 68;
        y += gfx::draw_wrapped(c, Face::SansBold, 32, tx, y, tw, it.name, t.text, 2) + 12;
        int cx = tx;
        const Color chip_bg = gfx::with_alpha(t.text, 30);
        cx += draw_chip(c, cx, y, it.region, t.text, chip_bg) + 10;
        const std::string v = version_text(it);
        if (!v.empty()) cx += draw_chip(c, cx, y, v, t.text, chip_bg) + 10;
        cx += draw_chip(c, cx, y, size_text(it.size), t.text, chip_bg) + 10;
        y += 50;
        std::string line = it.title_id;
        if (!it.min_fw.empty() && it.min_fw != "?.??") line += "  \xC2\xB7  FW " + it.min_fw + "+";
        gfx::draw_text(c, Face::Sans, kSmallPx, tx, y, line, t.muted);
        y += 36;
        std::string date = it.category == Category::Homebrew ? it.latest_release_date : it.release_date;
        // Looked-up details are read when shown (store/metadata.h).
        if (date.empty() && it.category != Category::Homebrew) {
            // Never waits: when the title's info file is not in memory yet it
            // is read on a worker and the panel is drawn again.
            lib::Json info;
            if (store::peek_game_metadata(it, info)) date = store::game_date(info["release_date"].str());
        }
        if (!date.empty()) {
            gfx::draw_text(c, Face::Sans, kSmallPx, tx, y,
                (it.category == Category::Homebrew ? "Latest release " : "Released ") + date, t.faint);
            y += 36;
        }
        y += 8;
        if (s.status != Status::None) {
            std::string label = status_label(s.status);
            if (s.status == Status::Downloading) label += " " + std::to_string((int)lround(s.progress * 100)) + "%";
            c.fill_circle(tx + 8, y + 15, 7, status_color(s.status));
            gfx::draw_text(c, Face::SansSemiBold, kSmallPx, tx + 26, y, label, status_color(s.status));
            y += 40;
        }
        if (it.category == Category::Homebrew) {
            const int lines = std::min(4, std::max(0, (panel.bottom() - 110 - y) / 30));
            if (lines > 0 && !it.description.empty())
                y += gfx::draw_wrapped(c, Face::Sans, 24, tx, y, tw, it.description, t.muted, lines) + 12;
            if (!it.developer.empty() && y + 30 < panel.bottom() - 70)
                gfx::draw_text(c, Face::Sans, 22, tx, y,
                    gfx::ellipsize(Face::Sans, 22, it.developer, tw), t.faint);
        }
        // Press X to open the title's page (download / install / pause live there).
        std::string action;
        switch (s.status) {
            case Status::Installed: action = "Open \xC2\xB7 installed, launch it"; break;
            case Status::Installing: action = "Open \xC2\xB7 installation in progress"; break;
            case Status::InstallIssue: action = "Open \xC2\xB7 resolve installation"; break;
            case Status::Downloaded: action = "Open \xC2\xB7 ready to install"; break;
            case Status::InXmb: action = "Open \xC2\xB7 install it from the XMB"; break;
            case Status::InXmbDownload: action = "Open \xC2\xB7 downloading in the XMB"; break;
            case Status::Partial: action = "Open \xC2\xB7 continue download"; break;
            case Status::Removing: action = "Open \xC2\xB7 removal in progress"; break;
            case Status::Queued:
            case Status::Downloading: action = "Open \xC2\xB7 downloading"; break;
            case Status::Paused: action = "Open \xC2\xB7 paused"; break;
            default: action = "Open \xC2\xB7 download (" + size_text(it.size) + ")";
        }
        const int ay = panel.bottom() - 62;
        const int gw = draw_button_glyph(c, kCross, tx, ay + 18, 34);
        gfx::draw_text(c, Face::Sans, kSmallPx, tx + gw + 14, ay + 18 - gfx::font_metrics(Face::Sans, kSmallPx).line_height / 2,
                       gfx::ellipsize(Face::Sans, kSmallPx, action, tw - gw - 14), t.muted);
    }

    int tab_;
    Category category_;
    std::vector<int> order_;
    GridNav nav_;
    Backdrop backdrop_;
    std::string built_search_;
    uint64_t built_at_ = 0;

public:
    // A search typed in another tab, or options changed: rebuild on the next frame.
    void check_stale() {
        if (built_search_ != g_search) rebuild();
    }
};

// ---- screenshots and artwork --------------------------------------------------------

// A title's pictures in the order shown: in-game screenshots, then artwork
// (the package's XMB background).
struct Picture { std::string ref, label; };
std::vector<Picture> pictures_of(const Item& item) {
    std::vector<Picture> out;
    const int shots = (int)item.screenshots.size();
    for (int i = 0; i < shots; ++i)
        out.push_back({item.screenshots[i], "Screenshot " + std::to_string(i + 1) + " of " + std::to_string(shots)});
    for (const auto& art : item.artwork)
        out.push_back({art, lib::starts_with(art, "pkg:") ? "XMB background, from the package" : "Artwork"});
    return out;
}

// A title's pictures, one at a time, full screen. Each is kept at the size it
// is drawn (store/covers.h), so nothing is scaled while drawing.
class GalleryScreen : public Screen {
public:
    GalleryScreen(const Item& item, int index) : name_(item.name), pictures_(pictures_of(item)), index_(index) {}
    bool fullscreen() const override { return true; }
    bool own_background() const override { return true; }
    bool animating() const override { return loading_; }
    std::vector<Hint> hints() const override {
        std::vector<Hint> out{{kCircle, "Back"}};
        if (pictures_.size() > 1) out.push_back({kLeft | kRight, "Browse"});
        return out;
    }

    void update(const Input& in) override {
        if (in.press(kCircle)) { app().pop(); return; }
        const int n = (int)pictures_.size();
        if (n == 0) return;
        if (in.repeat(kLeft) || in.repeat(kL1)) index_ = (index_ + n - 1) % n;
        if (in.repeat(kRight) || in.repeat(kR1)) index_ = (index_ + 1) % n;
    }

    void draw(Canvas& c) override {
        const Theme& t = theme();
        c.fill({0, 0, c.width(), c.height()}, gfx::rgb(0x000000));
        const int n = (int)pictures_.size();
        const std::string source = n == 0 ? "" : store::screenshot_source(pictures_[index_].ref);
        int nw = 0, nh = 0;
        gfx::image_natural_size(source, nw, nh);
        const gfx::Image* image = source.empty() ? nullptr :
            gfx::image_get(source, nw > 0 ? nw : store::kShotWidth, nh > 0 ? nh : store::kShotHeight);
        loading_ = !source.empty() && !image && gfx::image_state(source) == gfx::ImageState::Loading;
        if (image) c.draw_image(*image, (c.width() - image->lw()) / 2, (c.height() - image->lh()) / 2);
        else if (loading_) draw_spinner(c, c.width() / 2, c.height() / 2, 40);
        else {
            const std::string text = n == 0 ? "No pictures for this title." : "This picture could not be loaded.";
            gfx::draw_text(c, Face::Sans, kBodyPx, (c.width() - gfx::text_width(Face::Sans, kBodyPx, text)) / 2, c.height() / 2, text, t.muted);
        }
        c.fill_vgradient({0, 0, c.width(), 170}, gfx::with_alpha(gfx::rgb(0x000000), 190), gfx::with_alpha(gfx::rgb(0x000000), 0));
        draw_ticker(c, Face::SansBold, 36, kMarginX, 56, c.width() - 2 * kMarginX - 560, name_, gfx::rgb(0xFFFFFF), true);
        if (n > 0) {
            const std::string& where = pictures_[index_].label;
            gfx::draw_text(c, Face::Sans, kBodyPx, c.width() - kMarginX - gfx::text_width(Face::Sans, kBodyPx, where), 60, where,
                           gfx::rgb(0xFFFFFF));
        }
        draw_footer(c, hints());
    }

private:
    std::string name_;
    std::vector<Picture> pictures_;
    int index_ = 0;
    bool loading_ = false;
};

// ---- the details page --------------------------------------------------------------

class DetailsScreen : public Screen {
public:
    explicit DetailsScreen(Item item) : item_(std::move(item)) {
        // What was looked up before (kept on disk, not in the catalogue): read
        // on a worker, so opening a page never waits behind Cache images & info.
        const Item shown = item_;
        lib::async<lib::Json>(metadata_token_, [shown] { return store::load_game_metadata(shown); },
            [this](lib::Json& info) {
                store::apply_game_metadata(item_, info);
                info_loaded_ = true;
            });
        for (const Item& key : store::unlock_keys_for(item_)) unlock_keys_ += (unlock_keys_.empty() ? "" : ", ") + key.name;
    }
    ~DetailsScreen() override {
        *metadata_token_ = true;
        if (!automatic_key_.empty()) metadata_attempts().erase(automatic_key_);
    }
    bool animating() const override { return metadata_busy_ || update_busy_; }

    bool own_background() const override { return true; }
    std::vector<Hint> hints() const override { return {{kCircle, "Back"}, {kUp | kDown, "Scroll"}, {kOptions, "Options"}, {kCross, "Select"}}; }

    void update(const Input& in) override {
        if (in.press(kCircle)) {
            app().pop();
            return;
        }
        // The automatic lookup once what was saved is known.
        if (!metadata_started_ && info_loaded_) { metadata_started_ = true; auto_metadata(); }
        if (in.press(kOptions)) { open_title_options(); return; }
        const auto actions = this->actions();
        if (in.repeat(kUp)) scroll_ = std::max(0, scroll_ - 64);
        if (in.repeat(kDown)) scroll_ = std::min(max_scroll_, scroll_ + 64);
        if (in.repeat(kLeft)) focus_ = std::max(0, focus_ - 1);
        if (in.repeat(kRight)) focus_ = std::min((int)actions.size() - 1, focus_ + 1);
        focus_ = std::min(focus_, (int)actions.size() - 1);
        if (in.press(kCross) && focus_ >= 0) actions[focus_].run();
    }

    void draw(Canvas& c) override {
        const Theme& t = theme();
        const std::string art = store::cover_source(item_);
        backdrop_.draw(c, art);
        const auto jobs = store::downloads().snapshot();
        const StatusInfo s = full_status(item_, jobs);

        const int bw = 400, bh = box_height(bw);
        const Rect box{kMarginX + 30, 190, bw, bh};
        draw_game_box(c, box, art, item_.name, box_style(item_), true, box_tag(item_));
        draw_badge(c, box.right() - 26, box.y + 26 + bw * 135 / 1000, 24, s.status);

        const int x = box.right() + 80, w = 1920 - kMarginX - x;
        int y = 190;
        y += gfx::draw_wrapped(c, Face::SansBold, 54, x, y, w, item_.name, t.text, 2) + 18;
        int cx = x;
        const Color chip_bg = gfx::with_alpha(t.text, 30);
        cx += draw_chip(c, cx, y, store::category_name(item_.category), t.accent_text, t.accent, 24) + 12;
        cx += draw_chip(c, cx, y, item_.region, t.text, chip_bg, 24) + 12;
        const std::string v = version_text(item_);
        if (!v.empty()) cx += draw_chip(c, cx, y, v, t.text, chip_bg, 24) + 12;
        cx += draw_chip(c, cx, y, box_label(box_style(item_)), t.text, chip_bg, 24) + 12;
        if (s.status != Status::None)
            draw_chip(c, cx, y, status_label(s.status), gfx::rgb(0x0A0F1C), status_color(s.status), 24);
        y += 76;

        // Actions.
        const auto actions = this->actions();
        int bx = x;
        for (int i = 0; i < (int)actions.size(); ++i) {
            const bool on = i == focus_;
            const bool gear = actions[i].label == "Options";
            const int px = 27, bwid = gfx::text_width(Face::SansSemiBold, px, actions[i].label) + 64 + (gear ? 36 : 0);
            // A button that would pass the right edge starts the next row.
            if (bx > x && bx + bwid > x + w) {
                bx = x;
                y += 84;
            }
            const Rect r{bx, y, bwid, 68};
            if (on) {
                c.fill_rounded(r, 14, t.accent);
                c.stroke_rounded({r.x - 4, r.y - 4, r.w + 8, r.h + 8}, 17, 3, t.focus);
            } else {
                c.fill_rounded(r, 14, gfx::with_alpha(t.surface_hi, 230));
            }
            if (gear) {
                const Color color = on ? t.accent_text : t.text;
                const int gx = r.x + 36, gy = r.y + r.h / 2;
                c.stroke_circle(gx, gy, 10, 4, color);
                for (int tooth = 0; tooth < 8; ++tooth) {
                    const double angle = tooth * 3.141592653589793 / 4;
                    c.line(gx + cos(angle) * 10, gy + sin(angle) * 10, gx + cos(angle) * 15, gy + sin(angle) * 15, 4, color);
                }
            }
            gfx::draw_text(c, Face::SansSemiBold, px, r.x + 32 + (gear ? 36 : 0), r.y + (r.h - gfx::font_metrics(Face::SansSemiBold, px).line_height) / 2,
                           actions[i].label, on ? t.accent_text : t.text);
            bx += bwid + 16;
        }
        y += 100;
        if (metadata_busy_) {
            gfx::draw_text(c, Face::Sans, kSmallPx, x, y, "Looking up game information...", t.muted);
            y += 42;
        }
        const std::string install_path = item_install_path(item_, jobs);
        const auto install = store::installation_progress(install_path);
        const bool install_held = store::installation_uses_file(install_path);
        if (install_held && install.attention != store::InstallAttention::None) {
            // Stalled or failed with the task still held: why, and where to go.
            y += gfx::draw_wrapped(c, Face::Sans, kSmallPx, x, y, w, install.message + " Select Resolve installation.",
                                   t.warning, 5) + 14;
        } else if (s.status != Status::Installed) for (const auto& job : jobs) {
            if (job.item.url != item_.url) continue;
            std::string note;
            Color color = t.warning;
            if (job.state == store::JobState::Done && job.install_state == store::DownloadInstallState::Failed)
                note = "Downloaded successfully. Installation failed. The PKG is kept; select Install to retry.";
            else if (job.state == store::JobState::Done && job.install_state == store::DownloadInstallState::Unverified)
                note = "Downloaded successfully. The installation could not be verified, so it is not marked as installed. "
                       "The PKG is kept; select Install to retry.";
            else if (job.state == store::JobState::Failed) {
                note = "Download failed: " + job.message;
                color = t.error;
            } else if (job.state == store::JobState::Paused && !job.message.empty() && job.message != "Paused.")
                note = job.message;
            if (note.empty()) continue;
            y += gfx::draw_wrapped(c, Face::Sans, kSmallPx, x, y, w, note, color, 3) + 14;
            break;
        }

        if (install_held && install.attention != store::InstallAttention::None) {
            // No bar: nothing is progressing.
        } else if (install_held && install.state != store::InstallTaskState::Failed) {
            // Only while the install runs: once it is done the bar goes, and
            // the Installed badge and Launch say the rest.
            draw_progress(c, {x, y, std::min(w, 900), 14}, std::max(0, install.percent) / 100.f);
            gfx::draw_text(c, Face::Sans, kSmallPx, x, y + 26, install_progress_text(install), t.muted);
            y += 80;
        }

        // A running download's progress.
        for (const auto& j : jobs) {
            if (j.item.url != item_.url || j.state != store::JobState::Downloading) continue;
            draw_progress(c, {x, y, std::min(w, 900), 14}, j.total ? (float)((double)j.done / j.total) : 0.f);
            std::string line = lib::format_bytes(j.done) + " of " + lib::format_bytes(j.total);
            if (j.speed > 0) line += "  \xC2\xB7  " + lib::format_bytes((uint64_t)j.speed) + "/s  \xC2\xB7  " +
                                     duration_text((double)(j.total - j.done) / j.speed);
            gfx::draw_text(c, Face::Sans, kSmallPx, x, y + 26, line, t.muted);
            y += 80;
        }

        // Keep actions visible while the overview and facts scroll below them.
        const int facts_top = y;
        c.push_clip({x, facts_top, w, kFooterTop - facts_top - 16});
        y -= scroll_;
        // The overview, paragraph by paragraph (the store's has several).
        if (item_.description.empty()) {
            y += gfx::draw_wrapped(c, Face::Sans, kBodyPx, x, y, w, "No overview supplied for this title.", t.muted, 2) + 24;
        } else {
            int lines_left = 5;
            // (0 only without fonts; never divided by.)
            const int line_h = std::max(1, gfx::font_metrics(Face::Sans, kBodyPx).line_height);
            for (const std::string& paragraph : lib::split(item_.description, '\n')) {
                if (lines_left <= 0) break;
                if (lib::trim(paragraph).empty()) { y += line_h / 2; continue; }
                const int used = gfx::draw_wrapped(c, Face::Sans, kBodyPx, x, y, w, paragraph, t.muted, lines_left);
                lines_left -= used / line_h;
                y += used;
            }
            y += 24;
        }
        // Facts: only what is known.
        struct Row {
            const char* label;
            std::string value;
        };
        const std::string& src = item_.metadata_source;
        const std::string information = lib::starts_with(src, "https://store.playstation.com/") ? "PlayStation Store" :
            lib::starts_with(src, "https://github.com/libretro-thumbnails/") ? "Screenshots: libretro-thumbnails" : "";
        const std::string firmware = item_.min_fw.empty() || item_.min_fw == "?.??" ? "" : item_.min_fw;
        std::vector<Row> rows = {{"Title ID", item_.title_id},
                                 {"Size", item_.size ? size_text(item_.size) : ""},
                                 {"Version", item_.version},
                                 {"Required firmware", firmware},
                                 {"Release date", item_.release_date},
                                 {"Publisher", item_.publisher},
                                 {"Developer", item_.developer},
                                 {"Genre", item_.genres},
                                 {"Players", item_.players},
                                 {"Languages", item_.languages},
                                 {"Age rating", item_.rating},
                                 {"Information", information},
                                 {"Package", store::package_path(item_)},
                                 {"Source", host_of(item_.url)}};
        if (item_.category == Category::Homebrew) {
            rows = {{"Category", item_.homebrew_category},
                    {"Credits", item_.developer.empty() ? "Not supplied" : item_.developer},
                    {"Version", item_.version.empty() ? "Unknown" : item_.version},
                    {"Latest release", item_.latest_release_date.empty() ? "Unknown" : item_.latest_release_date},
                    {"Required firmware", item_.min_fw.empty() || item_.min_fw == "?.??" ? "Unknown" : item_.min_fw},
                    {"Title ID", item_.title_id},
                    {"Size", size_text(item_.size)},
                    {"Project", item_.metadata_source.empty() ? host_of(item_.url) : item_.metadata_source},
                    {"Package", store::package_path(item_)}};
        }
#ifdef LIB_PS3
        if (item_.category != Category::Homebrew && item_.category != Category::Emulators) {
            store::license::Key key{};
            const std::string value = lib::trim(item_.rap);
            std::string licence = store::license::rap_missing(value) ? "Missing from list - package only" :
                lib::iequals(value, "NOT REQUIRED") ? "Not required by list" :
                value.empty() ? "Not supplied by list" :
                store::license::decode_rap(value, key) ? "RAP supplied by list" : "Invalid RAP in list";
            // A trial whose unlock key is in the DLC list: the key (with its own
            // RAP) is what makes it the full game. Shown right under the licence.
            if (!unlock_keys_.empty()) {
                licence = (store::license::rap_missing(value) ? "Missing from list" : licence) + " - unlocked by its unlock key";
                rows.insert(rows.begin() + 1, {"Unlock key", unlock_keys_ + " (downloaded with the game)"});
            }
            rows.insert(rows.begin() + 1, {"License", licence});
        }
#endif
        for (const Row& r : rows) {
            if (r.value.empty()) continue;
            gfx::draw_text(c, Face::Sans, kBodyPx, x, y, r.label, t.faint);
            draw_ticker(c, Face::Sans, kBodyPx, x + 290, y, w - 290, r.value, t.text, true);
            y += 46;
        }
        // Screenshots and artwork, under the facts (up to six; the Pictures
        // button shows them all). Thumbnails are made at this size.
        const auto pictures = pictures_of(item_);
        if (!pictures.empty()) {
            y += 20;
            // The size the cache-everything job makes them (store/covers.h); fits
            // three across the details page's column ((1218 - 32) / 3).
            const int gap = 16, tw = store::kThumbWidth, th = store::kThumbHeight;
            for (size_t i = 0; i < pictures.size() && i < 6; ++i) {
                const Rect r{x + (int)(i % 3) * (tw + gap), y + (int)(i / 3) * (th + gap), tw, th};
                c.fill_rounded(r, 12, gfx::with_alpha(t.surface_hi, 200));
                // Only those on screen are loaded.
                if (r.bottom() < facts_top || r.y > kFooterTop) continue;
                const gfx::Image* image = gfx::image_get(store::thumbnail_source(pictures[i].ref, tw, th), tw, th, gfx::Fit::Cover);
                if (image) c.draw_image_rounded(*image, r.x, r.y, 12);
            }
            y += (int)((std::min<size_t>(pictures.size(), 6) + 2) / 3) * (th + gap) + 20;
        }
        c.pop_clip();
        max_scroll_ = std::max(0, y + scroll_ - kFooterTop + 32);
        scroll_ = std::min(scroll_, max_scroll_);
    }

private:
    int scroll_ = 0, max_scroll_ = 0;
    lib::CancelToken metadata_token_ = lib::make_token();
    bool metadata_busy_ = false;
    bool metadata_started_ = false;
    bool info_loaded_ = false;  // the saved details were read (or there were none)
    std::string automatic_key_;
    bool update_busy_ = false;
    bool background_busy_ = false;  // PS3: a background download being added

    static std::set<std::string>& metadata_attempts() {
        static std::set<std::string> attempted;
        return attempted;
    }

    static void message(const std::string& title, const std::string& text) {
        open_menu(title, {{"OK", nullptr, [] {}, nullptr}}, text);
    }

    void open_title_options() {
        const Item item = item_;
        std::vector<MenuItem> options;
        if (item.category != Category::Homebrew)
            options.push_back({"Find game info", nullptr, [this] { find_metadata(); }, nullptr});
#ifdef LIB_PS3
        // The XMB keeps its own record of every title it installs: deleting the
        // folder from here left the title listed under Game with a blank icon
        // (2026-11-18). Only the XMB's own Delete removes both, so this says how.
        if (store::app_delete_problem(item).empty()) {
            options.push_back({"Delete installed game", nullptr, [item] {
                message("Delete " + item.name,
                        "Delete it from the XMB: under Game, select " + item.name +
                        ", press Triangle and choose Delete. That removes the game, its updates and add-ons, "
                        "and its entry on the XMB. (Deleting only its files from FPKGi+ would leave the XMB "
                        "entry behind.)");
            }, nullptr});
        }
        if (false) {
#else
        if (store::app_delete_problem(item).empty()) {
#endif
            MenuItem remove{item.category == Category::Games ? "Delete installed game" : "Delete installed app", nullptr, [item] {
                confirm("Delete " + item.name + "?", "Remove installed title " + item.title_id +
                    ". Downloaded PKG files are kept.", "Delete app", [item] {
                        const auto result = store::delete_app(item);
                        forget_file_states(); app().toast(result.message);
                    });
            }, nullptr};
            remove.destructive = true; options.push_back(remove);
        }
#ifdef LIB_PS3
        // A PKG handed to the XMB with Install, not installed from there yet.
        if (store::waiting_for_xmb(item)) {
            MenuItem waiting{"Delete PKG waiting in the XMB", nullptr, [item] {
                confirm("Delete the waiting PKG?", item.name + "\nThe PKG waiting in the XMB (" + store::kXmbInstallPlace +
                    ") is deleted. Anything already installed is kept.", "Delete PKG", [item] {
                        std::string message;
                        store::remove_waiting_for_xmb(item, message);
                        forget_file_states(); app().toast(message);
                    });
            }, nullptr};
            waiting.destructive = true; options.push_back(waiting);
        }
        if (store::in_xmb_downloads(item)) {
            MenuItem queued{"Remove from the XMB's downloads", nullptr, [item] {
                confirm("Stop the background download?", item.name + "\nThe XMB stops downloading it and its partial "
                    "package is deleted.", "Remove", [item] {
                        std::string message;
                        store::remove_from_xmb_downloads(item, message);
                        forget_file_states(); app().toast(message);
                    });
            }, nullptr};
            queued.destructive = true; options.push_back(queued);
        }
#endif
        std::set<std::string> paths;
        const auto has_download = [](const std::string& path) {
            return lib::file_exists(path) || lib::file_exists(path + ".part") || lib::file_exists(path + ".resume");
        };
        std::vector<std::string> roots{store::console_download_path()};
        for (const auto& drive : store::connected_usb_drives()) roots.push_back(drive);
        for (const auto& root : roots) {
            const std::string path = lib::join_path(root, store::package_file_name(item));
            if (has_download(path)) paths.insert(path);
        }
        for (const auto& job : store::downloads().snapshot())
            if (job.item.title_id == item.title_id && has_download(job.path)) paths.insert(job.path);
        for (const auto& path : paths) {
            const std::string label = std::string(lib::file_exists(path) ? "Delete downloaded PKG" : "Delete partial download") +
                (paths.size() > 1 ? " (" + download_location_name(path) + ")" : "");
            MenuItem remove{label, [path] { return lib::format_bytes(lib::file_size(path)); }, [item, path] {
                confirm("Delete download files?", item.name + "\n" + path +
                    "\nPartial files and resume data are also deleted. The installed game or app is kept.", "Delete download", [path] {
                        std::string problem;
                        const bool deleted = store::delete_downloaded_package(path, problem);
                        forget_file_states(); app().toast(deleted ? "Download files deleted." : problem);
                    });
            }, nullptr};
            remove.destructive = true; options.push_back(remove);
        }
        if (options.empty()) options.push_back({"Close", nullptr, [] {}, nullptr});
        open_menu("Options", std::move(options), item.name);
    }

    void check_updates() {
        if (update_busy_) return;
        update_busy_ = true;
        const Item item = item_;
        const std::string downloaded_path = store::package_path(item);
        app().toast("Checking for updates to " + item.name + "...");
        lib::async<store::HomebrewUpdate>(metadata_token_, [item, downloaded_path] { return store::check_homebrew_update(item, downloaded_path); },
            [this](store::HomebrewUpdate& result) {
                update_busy_ = false;
                if (!store::is_installed(item_)) { message("Update check", "This app is no longer installed."); return; }
                if (!result.problem.empty()) { message("Could not check for updates", result.problem); return; }
                if (!result.available) {
                    const int comparison = store::compare_app_versions(result.installed_version, result.latest_version);
                    message(comparison == 1 ? "No newer release available" : "Already on the latest version",
                        item_.name + "\nInstalled: " + result.installed_version + ". Latest published: " + result.latest_version + ".");
                    return;
                }
                const Item update = result.item;
                if (result.downloaded) {
                    const std::string path = result.downloaded_path;
                    confirm("Update already downloaded",
                        "Version " + result.latest_version + " is already saved at " + path + ".",
                        install_label(false, true), [update, path] { run_install(path, update); });
                    return;
                }
                confirm("Update " + update.name + "?",
                    "Installed: " + result.installed_version + ". Latest: " + result.latest_version +
                    ". Download the newer package to your selected destination?",
                    "Download update", [update] { get_item_direct(update); });
            });
    }

    void accept_metadata(store::MetadataResult& found, bool automatic) {
        metadata_busy_ = false;
        if (!found.problem.empty()) {
            if (!automatic) app().toast(found.problem);
            return;
        }
        // A lookup that found nothing still saves that the store was asked.
        if (found.fields.size() == 0) return;
        if (!store::save_game_metadata(item_, found.fields)) {
            if (!automatic) app().toast("Could not save game information.");
            return;
        }
        store::apply_game_metadata(item_, found.fields);
        scroll_ = 0;
        store::catalog()->update_game_metadata(store::metadata_key(item_), found.fields);
        if (!automatic) app().toast("Game information saved from the PlayStation Store.");
    }

    void auto_metadata() {
        if (!store::needs_game_metadata(item_)) return;
        // Once per title/name per run, including misses. Reopening a details
        // page should not repeatedly call the service or show selection menus.
        const std::string key = store::metadata_key(item_) + ":" + item_.name;
        if (!metadata_attempts().insert(key).second) return;
        automatic_key_ = key;
        metadata_busy_ = true;
        const Item item = item_;
        lib::async<store::MetadataResult>(metadata_token_, [item] { return store::auto_game_metadata(item); },
            [this, key](store::MetadataResult& found) {
                automatic_key_.clear();
                // A miss for now (offline, the store busy): asked again next visit.
                if (found.retry_later) metadata_attempts().erase(key);
                accept_metadata(found, true);
            });
    }

    void find_metadata() {
        if (metadata_busy_) return;
        open_keyboard("Find this game on the PlayStation Store", store::game_metadata_query(item_.name), KeyboardKind::Text,
            [this](const std::string& query) {
                if (lib::trim(query).empty()) return;
                metadata_busy_ = true;
                const Item item = item_;
                lib::async<store::MetadataSearch>(metadata_token_, [item, query] { return store::search_game_metadata(item, query); },
                    [this](store::MetadataSearch& result) {
                        metadata_busy_ = false;
                        if (!result.problem.empty()) { app().toast(result.problem); return; }
                        std::vector<MenuItem> matches;
                        for (const auto& match : result.matches) {
                            matches.push_back({match.name + " - " + match.description, nullptr, [this, match] {
                                metadata_busy_ = true;
                                const auto item = item_;
                                lib::async<store::MetadataResult>(metadata_token_, [item, match] {
                                    return store::fetch_game_metadata(item, match.id);
                                }, [this](store::MetadataResult& found) {
                                    accept_metadata(found, false);
                                });
                            }, nullptr});
                        }
                        open_menu("Choose the matching game", std::move(matches), "Check the name, console and title ID before selecting.");
                    });
            });
    }
    struct Action {
        std::string label;
        std::function<void()> run;
    };

    static std::string host_of(const std::string& url) {
        const size_t start = url.find("://");
        if (start == std::string::npos) return url;
        const size_t end = url.find('/', start + 3);
        return url.substr(start + 3, end == std::string::npos ? std::string::npos : end - start - 3);
    }

    std::vector<Action> actions() {
        std::vector<Action> out;
        const Item item = item_;
        const auto jobs = store::downloads().snapshot();
        const StatusInfo s = full_status(item, jobs);
        if (s.status == Status::Removing) {
            out.push_back({"Removing...", [] {}});
            out.push_back({"Options", [this] { open_title_options(); }});
            return out;
        }
        const std::string install_path = item_install_path(item, jobs);
        if (store::installation_uses_file(install_path)) {
            const auto attention = store::installation_progress(install_path).attention;
            if (attention == store::InstallAttention::None) {
                out.push_back({"Installing...", [] {}});
                out.push_back({"Options", [this] { open_title_options(); }});
                return out;
            }
            out.push_back({"Resolve installation", [install_path, item] { open_install_recovery(install_path, item.name); }});
            // Installed and verified, only its task is held: the title's
            // usual actions follow. Otherwise nothing else applies yet.
            if (attention != store::InstallAttention::ReleaseStalled) {
                out.push_back({"Options", [this] { open_title_options(); }});
                return out;
            }
        }
        if (s.status == Status::Downloading || s.status == Status::Queued) {
            out.push_back({"Pause", [item] {
                               store::downloads().pause(item.url);
                               app().toast("Paused " + item.name);
                           }});
            out.push_back({"Stop", [item] {
                               store::downloads().cancel(item.url);
                               app().toast("Stopped. The file is kept to continue later.");
                           }});
        } else if (s.status == Status::Paused) {
            out.push_back({"Resume", [item] {
                               std::string problem;
                               app().toast(store::downloads().resume(item.url, &problem) ? "Resuming " + item.name : problem);
                           }});
            out.push_back({"Stop", [item] {
                               store::downloads().cancel(item.url);
                               app().toast("Stopped. The file is kept to continue later.");
                           }});
        } else if (s.status == Status::Downloaded) {
            out.push_back({install_label(), [item] { run_install(store::package_path(item), item); }});
#ifdef LIB_PS3
        } else if (s.status == Status::InXmb) {
            out.push_back({"How to install", [item] {
                               show_xmb_install_help(item);
                           }});
        } else if (s.status == Status::InXmbDownload) {
            out.push_back({"Where is it?", [item] {
                               app().toast(item.name + " is in the XMB's downloads. Restart the PS3 to start it; "
                                           "once downloaded it is listed to install in " + store::kXmbInstallPlace + ".");
                           }});
#endif

        } else {
            const bool partial = s.status == Status::Partial;
            // An installed game or app: the button that was Download starts it.
            // (Updates, add-ons and themes are not things to start.)
#ifdef LIB_PS3
            // Installed PSN titles start from here (CFW); disc games from the XMB.
            const bool startable = s.status == Status::Installed && !store::launch_path(item).empty() &&
                                   item.category != Category::DLC && item.category != Category::Themes &&
                                   item.category != Category::Avatars && item.category != Category::Updates;
#else
            const bool startable = s.status == Status::Installed && item.category != Category::Updates &&
                                   item.category != Category::DLC && item.category != Category::Themes;
#endif
            if (startable)
                out.push_back({"Launch", [item] {
                                   const auto start = [item] { app().toast(store::launch_title(item).message); };
                                   if (store::downloads().active() > 0)
                                       confirm("Launch " + item.name + "?",
                                               "The console closes FPKGi+ to run it. The queue is saved: the running "
                                               "download comes back paused, ready to resume, the next time FPKGi+ is opened.",
                                               "Launch", start);
                                   else start();
                               }});
            if (s.status == Status::Installed) {
                if (item.category == Category::Homebrew)
                    out.push_back({update_busy_ ? "Checking..." : "Check for updates", [this] { check_updates(); }});
            } else {
                out.push_back({partial ? "Continue download" : "Download", [item] { get_item_direct(item); }});
#ifdef LIB_PS3
                // The XMB's Download Manager: it starts the task when the PS3 restarts.
                if (!partial && store::background_download_problem(item).empty())
                    out.push_back({background_busy_ ? "Adding..." : "Download in background", [this, item] {
                                       if (background_busy_) return;
                                       // The console only starts background downloads when it
                                       // boots: say so first. FPKGi+ never restarts the PS3.
                                       confirm("Download in background?",
                                           "The PS3's own Download Manager downloads " + item.name + ". It only "
                                           "starts after you restart the console: add it now, then restart the "
                                           "PS3 when it suits you.",
                                           "Add to downloads", [this, item] {
                                               if (background_busy_) return;
                                               background_busy_ = true;
                                               app().toast("Adding " + item.name + " to the XMB's downloads...");
                                               // Its unlock key too, when its row gives no licence.
                                               const std::vector<Item> keys = store::unlock_keys_for(item);
                                               lib::async<store::InstallResult>(metadata_token_,
                                                   [item, keys] {
                                                       store::InstallResult r = store::download_in_background(item);
                                                       if (!r.ok) return r;
                                                       for (const Item& key : keys) {
                                                           const store::InstallResult k = store::download_in_background(key);
                                                           r.message += "\n\n" + (k.ok ? "Its unlock key (" + key.name +
                                                                                         ") was added too." : k.message);
                                                       }
                                                       return r;
                                                   },
                                                   [this](store::InstallResult& result) {
                                                       background_busy_ = false;
                                                       forget_file_states();
                                                       if (result.ok) message("Restart the PS3 to start the download", result.message);
                                                       else app().toast(result.message);
                                                   });
                                           });
                                   }});
#endif
            }

        }
        const size_t pictures = item.screenshots.size() + item.artwork.size();
        if (pictures)
            out.push_back({"Pictures (" + std::to_string(pictures) + ")", [item] {
                               app().push(std::make_unique<GalleryScreen>(item, 0));
                           }});
        out.push_back({"Options", [this] { open_title_options(); }});
        // The game's own updates and add-ons, from the Updates and DLC lists
        // (packages made for this title: Sony's official updates do not install
        // over a package like these, so the console's own update offer fails).
        if (item.category != Category::Updates && item.category != Category::DLC) {
            const std::vector<Item> extras = related(item);
            if (!extras.empty())
                out.push_back({"Updates & add-ons (" + std::to_string(extras.size()) + ")", [item, extras] {
                                   std::vector<MenuItem> rows;
                                   for (const Item& extra : extras) {
                                       const bool update = extra.category == Category::Updates;
                                       std::string label = update ? "Update " + version_text(extra) : extra.name;
                                       if (update && version_text(extra).empty()) label = extra.name;
                                       rows.push_back({label,
                                                       [extra] {
                                                           const StatusInfo st = full_status(extra, store::downloads().snapshot());
                                                           return st.status == Status::None ? size_text(extra.size)
                                                                                           : std::string(status_label(st.status));
                                                       },
                                                       [extra] {
                                                           if (store::Downloads::file_state(extra) == store::Downloads::FileState::Complete)
                                                               run_install(store::package_path(extra), extra);
                                                           else get_item_direct(extra);
                                                       },
                                                       nullptr, true});
                                   }
                                   open_menu("Updates & add-ons", std::move(rows),
                                             "For " + item.name + ". Install the game first, then its update, then add-ons. "
                                             "Official updates from Sony cannot be installed over this kind of package.");
                               }});
        }
        return out;
    }

    // Updates (newest first) and add-ons in the content lists made for this title.
    static std::vector<Item> related(const Item& item) {
        std::vector<Item> out;
        const auto cat = store::catalog();
        if (!cat->loaded() || item.title_id.empty()) return out;
        for (Category c : {Category::Updates, Category::DLC})
            for (const Item& it : cat->items(c))
                if (it.title_id == item.title_id && it.url != item.url) out.push_back(it);
        std::stable_sort(out.begin(), out.end(), [](const Item& a, const Item& b) {
            if (a.category != b.category) return a.category == Category::Updates;
            if (a.category == Category::Updates) return lib::natural_less(b.version, a.version);
            return lib::natural_less(lib::lower(a.name), lib::lower(b.name));
        });
        return out;
    }

    Item item_;
    std::string unlock_keys_;  // names of the unlock keys fetched with this game
    int focus_ = 0;
    Backdrop backdrop_;
};

// ---- the Downloads tab ----------------------------------------------------------------

struct Row {
    Item item;
    bool from_job = false;
    bool waiting_xmb = false;
    store::Job job;
    store::Downloads::FileState file = store::Downloads::FileState::None;
    std::string path;  // a file in the download folder
    uint64_t size = 0;  // that file's size, read when the folder is scanned
};

class DownloadsScreen : public Screen {
public:
    explicit DownloadsScreen(int tab) : tab_(tab) { scan(); }

    int tab() const override { return tab_; }
    bool animating() const override { return store::downloads().active() > 0; }
    void resumed() override { sizes_.clear(); scan(); }

    std::vector<Hint> hints() const override {
        std::vector<Hint> h = {{kCircle, "Back"}, {kTouchPad, "Top"}, {kTriangle, "Clear finished"}};
        if (rows_.empty()) return h;
        const Row r = rows_[nav_.index];
        if (r.waiting_xmb) {
            h.push_back({kCross, "How to install"});
            return h;
        }
        const bool running = r.from_job &&
                             (r.job.state == store::JobState::Queued || r.job.state == store::JobState::Downloading);
        const bool paused = r.from_job && r.job.state == store::JobState::Paused;
        if (running || paused) h.push_back({kCross, paused ? "Resume" : "Pause"});
        const std::string package = r.from_job ? r.job.path : r.path;
        const bool installing = store::installation_uses_file(package);
        const auto install = store::installation_progress(package);
        if (running || paused) h.push_back({kSquare, "Stop"});
        else if (!r.path.empty() && !installing) h.push_back({kSquare, "Delete file"});
        // Waiting (queued or paused, not the one downloading): its place in the queue.
        if (r.from_job && (r.job.state == store::JobState::Queued || paused)) {
            h.push_back({kR2, "Move down"});
            h.push_back({kL2, "Move up"});
        }
        if (installing && install.attention != store::InstallAttention::None) h.push_back({kCross, "Resolve"});
        if (running || paused || installing) return h;
        const bool installed = install.state == store::InstallTaskState::Complete ||
                               (r.from_job && r.job.install_state == store::DownloadInstallState::Installed);
        if (r.file == store::Downloads::FileState::Complete)
            h.push_back({kCross, install_label(installed)});
        else if (r.file == store::Downloads::FileState::Partial && !r.item.url.empty()) h.push_back({kCross, "Continue"});
        else if (r.from_job && (r.job.state == store::JobState::Failed || r.job.state == store::JobState::Cancelled) &&
                 !r.item.url.empty()) h.push_back({kCross, "Retry"});
        return h;
    }

    void update(const Input& in) override {
        if (in.press(kCircle)) {
            app().switch_tab(0);
            return;
        }
        if (in.press(kTriangle)) {
            std::vector<std::string> files;
            for (const auto& row : rows_)
                if (!row.from_job && !row.waiting_xmb && !row.path.empty()) files.push_back(row.path);
            store::downloads().clear_finished(files);
            scan();
            return;
        }
        // The list changes as downloads finish.
        if (platform::now_ms() - scanned_at_ > 1500 || scanned_revision_ != store::downloads().revision()) scan();
        if (in.press(kTouchPad)) { nav_.index = nav_.top = 0; return; }
        if (rows_.empty()) return;
        nav_.update(in, (int)rows_.size(), kVisible, false);
        const Row r = rows_[nav_.index];
#ifdef LIB_PS3
        if (r.waiting_xmb) {
            if (in.press(kCross)) show_xmb_install_help(r.item);
            return;
        }
#endif
        const bool running = r.from_job &&
                             (r.job.state == store::JobState::Queued || r.job.state == store::JobState::Downloading);
        const bool paused = r.from_job && r.job.state == store::JobState::Paused;
        // L2 / R2: earlier or later in the queue (the selection follows it).
        if (r.from_job && (r.job.state == store::JobState::Queued || paused) && (in.repeat(kL2) || in.repeat(kR2))) {
            if (store::downloads().move(r.item.url, in.repeat(kL2) ? -1 : 1)) scan();
            return;
        }
        if (in.press(kSquare)) {
            if (running || paused) {
                store::downloads().cancel(r.item.url);
            } else if (!r.path.empty()) {
                const std::string path = r.path;
                confirm("Delete this file?", path, "Delete", [this, path] {
                    std::string problem;
                    if (!store::delete_downloaded_package(path, problem)) { app().toast(problem); return; }
                    sizes_.clear();
                    forget_file_states();
                    app().toast("Download files deleted.");
                    scan();
                });
            }
        }
        if (in.press(kCross)) {
            const std::string package = r.from_job ? r.job.path : r.path;
            std::string problem;
            if (paused || running) {
                if (!paused) store::downloads().pause(r.item.url);
                else if (!store::downloads().resume(r.item.url, &problem)) app().toast(problem);
                scan();
            } else if (store::installation_uses_file(package)) {
                // Nothing to press while it installs; a stalled one has its ways out.
                open_install_recovery(package, r.item.name);
            } else if (r.file == store::Downloads::FileState::Complete) {
                run_install(r.path, r.item);
            } else if (!r.item.url.empty() && (r.file == store::Downloads::FileState::Partial ||
                       (r.from_job && (r.job.state == store::JobState::Failed || r.job.state == store::JobState::Cancelled)))) {
                if (r.from_job && r.job.state != store::JobState::Done) {
                    if (!store::downloads().resume(r.item.url, &problem)) app().toast(problem);
                } else if (!store::downloads().add(r.item)) {
                    app().toast("Could not queue " + r.item.name + ". Check its download destination.");
                }
                scan();
            }
        }
    }

    void draw(Canvas& c) override {
        const Theme& t = theme();
        const int tw = gfx::draw_text(c, Face::SansBold, 40, kMarginX, 150, "Downloads", t.text);
        const std::string where = std::string("Saving to: ") + (store::catalog()->config().download_to_usb ? "USB drive" : "Console") +
                                  (space_text_.empty() ? "" : "  \xC2\xB7  " + space_text_);
        gfx::draw_text(c, Face::Sans, kSmallPx, kMarginX + tw + 24, 164,
                       gfx::ellipsize(Face::Sans, kSmallPx, where, kContentW - tw - 40), t.faint);
        if (rows_.empty()) {
            draw_message(c, {0, 240, c.width(), 700}, "Nothing downloaded yet",
                         "Open a title and choose Download. Downloads can be paused, resumed and stopped, and they "
                         "continue where they stopped. FPKGi's own downloads in this folder appear here too.");
            return;
        }
        const auto jobs = store::downloads().snapshot();
        // Queue positions: how many are waiting ahead of each queued download.
        std::map<uint64_t, int> queue_pos;
        int waiting = 0;
        for (const auto& j : jobs)
            if (j.state == store::JobState::Queued) queue_pos[j.id] = ++waiting;
        int y = 230;
        for (int i = nav_.top; i < std::min((int)rows_.size(), nav_.top + kVisible); ++i) {
            Row r = rows_[i];
            if (r.from_job)
                for (const auto& j : jobs)
                    if (j.id == r.job.id) r.job = j;
            const bool on = i == nav_.index;
            const Rect row{kMarginX, y, kContentW - 30, kRowH - 16};
            c.fill_rounded(row, 16, on ? t.surface_hi : gfx::with_alpha(t.surface, 200));
            if (on) c.stroke_rounded({row.x - 4, row.y - 4, row.w + 8, row.h + 8}, 19, 3, t.focus);
            const int bh = row.h - 20, bw = bh * 1000 / 1255;
            draw_game_box(c, {row.x + 24, row.y + 10, bw, bh}, store::cover_source(r.item), r.item.name,
                          box_style(r.item), false, box_tag(r.item));
            const int tx = row.x + 24 + bw + 32, tw = row.w - (tx - row.x) - 40;
            // Title and its ID on one line; the status under them; the bar on its own at the bottom.
            const int idw = gfx::text_width(Face::Sans, kSmallPx, r.item.title_id);
            draw_ticker(c, Face::SansBold, 30, tx, row.y + 20, tw - idw - 30, r.item.name, t.text, on);
            gfx::draw_text(c, Face::Sans, kSmallPx, tx + tw - idw, row.y + 28, r.item.title_id, t.faint);
            std::string state;
            Color state_color = t.muted;
            float progress = -1;
            if (r.waiting_xmb) {
                state = "Waiting in XMB - Package Manager > PlayStation Network Content";
                state_color = t.warning;
            } else if (r.from_job) {
                const auto& j = r.job;
                switch (j.state) {
                    case store::JobState::Queued: {
                        auto p = queue_pos.find(j.id);
                        state = p != queue_pos.end() && p->second > 1 ? "Waiting \xC2\xB7 #" + std::to_string(p->second)
                                                                      : "Waiting \xC2\xB7 next";
                        break;
                    }
                    case store::JobState::Downloading:
                        progress = j.total ? (float)((double)j.done / j.total) : 0.f;
                        state = (j.total ? std::to_string((int)(progress * 100)) + "%  \xC2\xB7  " : std::string()) +
                                lib::format_bytes(j.done) + " of " + lib::format_bytes(j.total);
                        if (j.speed > 0)
                            state += "  \xC2\xB7  " + lib::format_bytes((uint64_t)j.speed) + "/s  \xC2\xB7  " +
                                     duration_text((double)(j.total - j.done) / j.speed);
                        state_color = t.accent;
                        break;
                    case store::JobState::Paused:
                        progress = j.total ? (float)((double)j.done / j.total) : 0.f;
                        state = "Paused  \xC2\xB7  " + lib::format_bytes(j.done) +
                                (j.total ? " of " + lib::format_bytes(j.total) : "");
                        state_color = t.muted;
                        // Paused for a reason (its drive is missing, the app closed mid-download).
                        if (!j.message.empty() && j.message != "Paused.") {
                            state += "  \xC2\xB7  " + j.message;
                            state_color = t.warning;
                        }
                        break;
                    case store::JobState::Done: {
                        // The download is done either way; this is about the install.
                        const auto install = store::installation_progress(j.path);
                        const bool held = store::installation_uses_file(j.path);
                        state_color = t.success;
                        if (held && install.attention != store::InstallAttention::None) {
                            state = install_progress_text(install);
                            state_color = t.warning;
                        } else if (held && install.state != store::InstallTaskState::Failed) {
                            state = install_progress_text(install);  // "Installing 42% ..."
                            state_color = t.accent;
                            progress = std::max(0, install.percent) / 100.f;
                        } else if (j.install_state == store::DownloadInstallState::Failed || held) {
                            state = "Downloaded - installation failed; PKG kept";
                            state_color = t.warning;
                        } else if (j.install_state == store::DownloadInstallState::Unverified) {
                            state = "Downloaded - installation not verified; PKG kept";
                            state_color = t.warning;
                        } else if (j.install_state == store::DownloadInstallState::Installed) {
                            state = "Installed";  // finished: no bar
                        } else if (j.install_state == store::DownloadInstallState::Installing) {
                            state = "Installing";
                            state_color = t.accent;
                        } else {
                            state = store::installer_ready() ? "Downloaded" : "Downloaded - install from Debug settings > Package installer";
                        }
                        break;
                    }
                    case store::JobState::Failed: state = "Download failed: " + j.message; state_color = t.error; break;
                    case store::JobState::Cancelled: state = j.message; break;
                }
            } else if (r.file == store::Downloads::FileState::Complete) {
                state = (store::installer_ready() ? "Ready to install  \xC2\xB7  " : "Downloaded  \xC2\xB7  ") + lib::format_bytes(r.size);
                state_color = t.warning;
                const auto install = store::installation_progress(r.path);
                const bool held = store::installation_uses_file(r.path);
                if (held && install.attention != store::InstallAttention::None) state = install_progress_text(install);
                else if (install.state == store::InstallTaskState::Failed) state = "Downloaded - installation failed; PKG kept";
                else if (install.state == store::InstallTaskState::Complete || held) {
                    state = install_progress_text(install);
                    // A bar only while the install runs, not once it is done.
                    if (held) progress = std::max(0, install.percent) / 100.f;
                    state_color = held ? t.accent : t.success;
                } else if (!install.message.empty()) {
                    // An install that ended without being confirmed (this session).
                    state = "Downloaded - installation not verified; PKG kept";
                }
            } else {
                state = "Partly downloaded  \xC2\xB7  " + lib::format_bytes(r.size);
                if (r.item.url.empty()) state += " (not in your content lists, cannot continue)";
                state_color = gfx::rgb(0xE59A5C);
            }
#ifdef LIB_PS3
            if (store::license::rap_missing(r.item.rap)) {
                state += " - license missing from list";
                state_color = t.warning;
            }
#endif
            state = download_location_name(r.from_job ? r.job.path : r.path) + "  \xC2\xB7  " + state;
            gfx::draw_text(c, Face::SansSemiBold, kSmallPx, tx, row.y + 68, gfx::ellipsize(Face::SansSemiBold, kSmallPx, state, tw),
                           state_color);
            if (progress >= 0) draw_progress(c, {tx, row.bottom() - 24, tw, 10}, progress);
            y += kRowH;
        }
        draw_scrollbar(c, {1920 - kMarginX + 6, 230, 6, kVisible * kRowH - 16}, nav_.top, kVisible, (int)rows_.size());
    }

private:
    static constexpr int kVisible = 5;
    static constexpr int kRowH = 150;

    static std::string row_key(const Row& row) {
        std::string path = row.from_job ? row.job.path : row.path;
        for (const char* suffix : {".part", ".resume"})
            if (lib::ends_with(path, suffix)) { path.resize(path.size() - strlen(suffix)); break; }
        return path;
    }

    void scan() {
        scanned_at_ = platform::now_ms();
        const uint64_t revision = store::downloads().revision();
        forget_file_states();
        const int old_index = nav_.index, old_top = nav_.top;
        const std::string keep = rows_.empty() ? "" : row_key(rows_[std::clamp(nav_.index, 0, (int)rows_.size() - 1)]);
        rows_.clear();
        std::set<std::string> paths;
        for (const auto& j : store::downloads().snapshot()) {
            Row r;
            r.item = j.item;
            r.from_job = true;
            r.job = j;
            if (j.state == store::JobState::Done) {
                if (!lib::file_exists(j.path)) continue;
                r.file = store::Downloads::file_state(j.item, j.path);
                r.path = j.path;
            } else if (j.state == store::JobState::Cancelled || j.state == store::JobState::Failed || j.state == store::JobState::Paused) {
                if (lib::file_exists(j.path)) {
                    r.file = store::Downloads::file_state(j.item, j.path); r.path = j.path;
                } else if (lib::file_exists(j.path + ".part")) {
                    r.file = store::Downloads::FileState::Partial; r.path = j.path + ".part";
                } else if (lib::file_exists(j.path + ".resume")) {
                    r.file = store::Downloads::FileState::Partial; r.path = j.path + ".resume";
                }
            }
            paths.insert(j.path);
            rows_.push_back(std::move(r));
        }
        // Files in the download folder (FPKGi's too), matched to the catalogue by name.
        const std::string dir = store::catalog()->config().download_path;
        // "Not reported" is not "full": a drive reached through FTP cannot be asked.
        uint64_t free_bytes = 0;
        space_text_ = dir.empty() ? "" : lib::free_space(dir, free_bytes) ? lib::format_bytes(free_bytes) + " free"
                                                                           : "free space not reported";
        // Saving to a USB drive: the console's own space too (Send to XMB
        // copies there).
        const std::string console = store::console_download_path();
        if (!dir.empty() && dir != console && lib::free_space(console, free_bytes))
            space_text_ += "  \xC2\xB7  console " + lib::format_bytes(free_bytes) + " free";
        std::vector<lib::DirEntry> entries;
        lib::list_dir(dir, entries, false);
        std::map<std::string, const Item*> by_path;
        const auto cat = store::catalog();
        for (int c = 0; c < (int)Category::Count; ++c)
            for (const auto& it : cat->items((Category)c)) by_path[store::package_path(it)] = &it;
        std::sort(entries.begin(), entries.end(), [](const lib::DirEntry& a, const lib::DirEntry& b) {
            return lib::natural_less(lib::lower(a.name), lib::lower(b.name));
        });
        for (const auto& e : entries) {
            if (e.is_dir) continue;
            std::string pkg = lib::join_path(dir, e.name);
            store::Downloads::FileState state;
            if (lib::ends_with(e.name, ".pkg")) state = store::Downloads::FileState::Complete;
            else if (lib::ends_with(e.name, ".pkg.part") || lib::ends_with(e.name, ".pkg.resume")) {
                state = store::Downloads::FileState::Partial;
                pkg = pkg.substr(0, pkg.rfind(".pkg") + 4);
            } else {
                continue;
            }
            if (paths.count(pkg)) continue;
            // A partial file and its finished one: show the finished one only.
            if (state == store::Downloads::FileState::Partial && lib::file_exists(pkg)) continue;
            paths.insert(pkg);
            Row r;
            r.file = state;
            r.path = lib::join_path(dir, e.name);
            // Read once: on the console every size costs opening the file.
            auto known = sizes_.find(r.path);
            if (known == sizes_.end()) known = sizes_.emplace(r.path, lib::file_size(r.path)).first;
            r.size = known->second;
            if (store::downloads().file_cleared(r.path, r.size)) continue;
            auto found = by_path.find(pkg);
            if (found != by_path.end()) {
                r.item = *found->second;
                if (state == store::Downloads::FileState::Complete) r.file = store::Downloads::file_state(r.item, pkg);
            } else {
                // "[CUSA00001] Name.pkg" with no entry in the content lists.
                std::string name = e.name.substr(0, e.name.find(".pkg"));
                if (name.size() > 12 && name[0] == '[' && name.find(']') != std::string::npos) {
                    r.item.title_id = name.substr(1, name.find(']') - 1);
                    name = lib::trim(name.substr(name.find(']') + 1));
                }
                r.item.name = name;
            }
            rows_.push_back(std::move(r));
        }
#ifdef LIB_PS3
        std::map<std::string, const Item*> by_content;
        for (int c = 0; c < (int)Category::Count; ++c)
            for (const auto& it : cat->items((Category)c))
                if (!it.content_id.empty()) by_content[it.content_id] = &it;
        for (const auto& pending : store::ps3task::pending_installs()) {
            if (!paths.insert(pending.path).second) continue;
            Row r;
            r.waiting_xmb = true;
            r.path = pending.path;
            auto found = by_content.find(pending.content_id);
            if (found != by_content.end()) r.item = *found->second;
            else {
                r.item.content_id = pending.content_id;
                r.item.title_id = pending.content_id.substr(7, 9);
                r.item.name = pending.content_id;
            }
            rows_.push_back(std::move(r));
        }
#endif
        nav_.index = old_index;
        for (int i = 0; i < (int)rows_.size(); ++i)
            if (!keep.empty() && row_key(rows_[i]) == keep) { nav_.index = i; break; }
        nav_.top = std::max(0, old_top + nav_.index - old_index);
        nav_.clamp((int)rows_.size(), kVisible);
        scanned_revision_ = revision;
    }

    int tab_;
    std::vector<Row> rows_;
    ListNav nav_;
    uint64_t scanned_at_ = 0;
    uint64_t scanned_revision_ = 0;
    std::map<std::string, uint64_t> sizes_;  // file sizes already read
    std::string space_text_;  // "12.3 GB free", for the heading
};

}  // namespace

// ---- loading, options ---------------------------------------------------------------

std::unique_ptr<Screen> make_details_screen(const Item& item) { return std::make_unique<DetailsScreen>(item); }

void reload_catalog() {
    if (g_loading) return;
    g_loading = true;
    auto next = std::make_shared<store::Catalog>();
    lib::async<bool>(
        nullptr, [next]() { next->load(); return true; },
        [next](bool&) {
            g_loading = false;
            store::set_catalog(next);
            lib::log_set_debug(next->config().debug_log);
            set_theme(next->config().theme == "arcade" ? ThemeId::Arcade : ThemeId::Modern);
            store::refresh_installed();
            forget_file_states();
            // The queue (restored in main) runs once the settings it uses
            // are loaded; start() does nothing after the first time.
            store::downloads().start();
            LOG("catalog: %zu titles", next->total());
            for (const auto& p : next->problems()) LOG("catalog: %s", p.c_str());
            app().switch_tab(0);
        },
        2);
}

void get_item(const Item& item) {
    // Already in hand: install it. Already downloading: open its page. Else the
    // chosen "get" method (download first, or let the console download).
    if (store::downloads().contains(item.url)) {
        app().push(make_details_screen(item));
        return;
    }
    if (store::Downloads::file_state(item) == store::Downloads::FileState::Complete) {
        run_install(store::package_path(item), item);
        return;
    }
    get_item_direct(item);
}

void open_options_menu(store::Category category) {
    auto cat = store::catalog();
    std::vector<MenuItem> items;
    if (category == Category::Homebrew) {
        items.push_back({"Homebrew category", [cat] { return cat->config().homebrew_category; }, [cat] {
            std::vector<MenuItem> groups;
            for (const auto& group : store::homebrew_categories()) {
                int count = 0;
                for (const auto& item : cat->items(Category::Homebrew))
                    if (group == "All" || item.homebrew_category == group) ++count;
                if (group == "Other" && count == 0) continue;
                groups.push_back({group, [cat, group, count] {
                    return std::to_string(count) + (cat->config().homebrew_category == group ? " / Selected" : "");
                }, [cat, group] {
                    cat->config().homebrew_category = group;
                    cat->save_config();
                }, nullptr});
            }
            open_menu("Homebrew categories", std::move(groups), "Choose the type of homebrew to browse.");
        }, nullptr});
    }
    auto changed = [cat] {
        cat->save_config();
        // The tab rebuilds its list with the new order and regions.
    };
    items.push_back({"Search", [] { return g_search.empty() ? std::string("Off") : g_search; },
                     [] {
                         open_keyboard("Search by name or title ID", g_search, KeyboardKind::Text,
                                       [](const std::string& text) { g_search = lib::trim(text); });
                     },
                     nullptr});
    if (!g_search.empty())
        items.push_back({"Clear search", nullptr, [] { g_search.clear(); }, nullptr});
    static const char* sorts[] = {"name", "size", "region", "titleid"};
    static const char* sort_names[] = {"Name", "Size", "Region", "Title ID"};
    MenuItem sort{"Sort by",
                  [cat] {
                      for (int i = 0; i < 4; ++i)
                          if (cat->config().sort == sorts[i]) return std::string(sort_names[i]);
                      return std::string("Name");
                  },
                  nullptr,
                  [cat, changed](int dir) {
                      int i = 0;
                      for (int k = 0; k < 4; ++k)
                          if (cat->config().sort == sorts[k]) i = k;
                      cat->config().sort = sorts[(i + dir + 4) % 4];
                      changed();
                  }};
    sort.stay_open = true;
    items.push_back(sort);
    MenuItem order{"Order", [cat] { return std::string(cat->config().ascending ? "Ascending" : "Descending"); }, nullptr,
                   [cat, changed](int) {
                       cat->config().ascending = !cat->config().ascending;
                       changed();
                   }};
    order.stay_open = true;
    items.push_back(order);
    for (const char* region : {"USA", "Europe", "Japan", "Asia"}) {
        const std::string name = region;
        MenuItem r{"Show " + name,
                   [cat, name] {
                       const auto& rs = cat->config().regions;
                       return std::string(std::find(rs.begin(), rs.end(), name) != rs.end() ? "On" : "Off");
                   },
                   nullptr,
                   [cat, name, changed](int) {
                       auto& rs = cat->config().regions;
                       auto found = std::find(rs.begin(), rs.end(), name);
                       if (found != rs.end()) rs.erase(found);
                       else rs.push_back(name);
                       changed();
                   }};
        r.stay_open = true;
        items.push_back(r);
    }
    open_menu("Sort & filter", std::move(items), "Download, install and system options are in the Settings tab.");
}

// Where downloads are saved: the console or a USB drive.
std::string download_location_name(const std::string& path) { return store::destination_name(path); }
void choose_usb_drive(std::function<void()> selected) {
    auto cat = store::catalog();
    auto& cfg = cat->config();
    cfg.download_to_usb = true;
    const auto drives = store::connected_usb_drives();
    const auto use = [cat, selected](const std::string& path) {
        cat->config().download_path = path;
        cat->save_config();
        app().toast("Downloads will be saved to: " + download_location_name(path));
        if (selected) selected();
    };
    if (drives.size() == 1) { use(drives.front()); return; }
    cfg.download_path.clear();
    cat->save_config();
    if (drives.empty()) {
        app().toast("USB selected. Connect a USB drive before downloading.");
        return;
    }
    std::vector<MenuItem> items;
    for (const auto& drive : drives)
        items.push_back({download_location_name(drive), nullptr, [use, drive] { use(drive); }, nullptr});
    open_menu("Choose a USB drive", std::move(items), "More than one USB drive is connected.");
}

void open_download_location_menu() {
    auto cat = store::catalog();
    std::vector<MenuItem> items;
    items.push_back({"Console", [cat] { return cat->config().download_to_usb ? "" : "In use"; }, [cat] {
        cat->config().download_to_usb = false;
        cat->config().download_path = store::console_download_path();
        cat->save_config();
        app().toast("Downloads will be saved to: Console");
    }, nullptr});
    items.push_back({"USB drive", [cat] { return cat->config().download_to_usb ? "In use" : ""; },
        [] { choose_usb_drive(nullptr); }, nullptr});
    open_menu("Download destination", std::move(items),
        "One USB drive is selected automatically; choose a drive when several are connected.");
}

// ---- the Settings tab -----------------------------------------------------------------------

bool g_archive_signing_in = false;
void open_archive_account() {
    std::vector<MenuItem> items;
    if (g_archive_signing_in) { app().toast("Archive.org sign-in is still running."); return; }
    items.push_back({"Sign in", nullptr, [] {
        LOG("archive sign-in: opening email input");
        open_keyboard("Archive.org email", "", KeyboardKind::Text, [](const std::string& email) {
            if (lib::trim(email).empty()) return;
            LOG("archive sign-in: opening password input");
            open_keyboard("Archive.org password", "", KeyboardKind::Password, [email](const std::string& password) {
                if (password.empty() || g_archive_signing_in) return;
                g_archive_signing_in = true;
                LOG("archive sign-in: request queued");
                app().toast("Signing in to Archive.org...");
                lib::async<std::string>(nullptr, [email, password] { return lib::archive_sign_in(email, password); },
                    [](std::string& problem) {
                        g_archive_signing_in = false;
                        const std::string message = problem.empty() ? "Signed in to Archive.org. Retry your download from the Downloads tab." : problem;
                        open_menu(problem.empty() ? "Archive.org signed in" : "Archive.org sign-in failed",
                                  {{"Close", nullptr, [] {}, nullptr}}, message);
                    }, 4);
            });
        });
    }, nullptr});
    if (lib::archive_signed_in()) items.push_back({"Sign out", nullptr, [] {
        lib::archive_sign_out(); app().toast("Signed out of Archive.org.");
    }, nullptr});
    open_menu("Archive.org account", std::move(items),
        std::string(lib::archive_signed_in() ? "Signed in. " : "Signed out. ") +
        "Your password is not saved. You stay signed in on this console until you sign out. Sign-in only grants the access your account has.");
}

void open_content_sources() {
    auto cat = store::catalog();
    std::vector<MenuItem> items;
    for (int i = 0; i < (int)Category::Count; ++i) {
        const auto category = (Category)i;
        if (category == Category::PS5) continue;
        items.push_back({store::category_name(category),
            [cat, i] { return cat->config().content_urls[i].empty() ? "Local files" : "Web source"; },
            [cat, i, category] {
                open_keyboard(std::string(store::category_name(category)) + " content list URL (empty: local files)",
                    cat->config().content_urls[i], KeyboardKind::Url, [cat, i](const std::string& value) {
                        const std::string url = lib::trim(value);
                        if (!url.empty() && !lib::starts_with(url, "https://") && !lib::starts_with(url, "http://")) {
                            app().toast("Enter an http:// or https:// URL."); return;
                        }
                        cat->config().content_urls[i] = url;
                        if (!url.empty()) cat->config().populate_via_web = true;
                        cat->save_config();
                        reload_catalog();
                    });
            }, nullptr});
    }
    open_menu("Content sources", std::move(items), "Use your own content lists.");
}

// ---- Cache images & info (store/prefetch.h) ---------------------------------------------

// Measured on the console (2026-11-29): covers average 14 KB, thumbnails
// about 17 KB, compressed details under 1 KB. Without the XMB backgrounds
// most titles have a cover only (about 15 KB); with them, one thumbnail more.
// From the log: about 3 s a title one at a time (0.7 s a store request, 1 s
// a package's file table), kParallel at once; a background adds a 1-2 MB
// download and a 1920 x 1080 PNG decode.
constexpr uint64_t kCacheBytesPerTitle = 15 * 1024, kCacheBackgroundBytes = 17 * 1024;
// Measured on the console (PSP tab, 3 threads): 1.5 s a title, so about 4.5 s
// of a thread's time each.
constexpr double kCacheSecondsPerTitle = 4.5 / store::prefetch::kParallel, kCacheBackgroundSeconds = 1.5;
bool g_cache_backgrounds = false;  // the menu's choice

std::string cache_value() {
    const auto p = store::prefetch::progress();
    if (!p.running) return p.note.empty() ? "Not run yet" : p.note;
    std::string v = lib::format_count(p.done) + " of " + lib::format_count(p.total);
    if (!p.note.empty()) return v + " \xC2\xB7 " + p.note;
    if (p.done >= 20 && p.elapsed_ms > 0) {
        const double left = (double)p.elapsed_ms / 1000 / p.done * (double)(p.total - p.done);
        const std::string eta = duration_text(left);
        if (!eta.empty()) v += " \xC2\xB7 about " + eta;
    }
    return v;
}

void confirm_cache(const std::vector<Category>& categories, const std::string& what) {
    const auto cat = store::catalog();
    size_t titles = 0;
    for (Category c : categories) titles += cat->items(c).size();
    uint64_t free_bytes = 0;
    lib::free_space(platform::data_root(), free_bytes);
    const bool backgrounds = g_cache_backgrounds;
    const std::string hours = duration_text(titles * (kCacheSecondsPerTitle + (backgrounds ? kCacheBackgroundSeconds : 0)));
    confirm("Cache images & info?",
        what + ": " + lib::format_count(titles) + " titles. Their details, covers and screenshot thumbnails" +
        (backgrounds ? std::string(", and thumbnails of their XMB backgrounds,") : std::string("")) +
        " are downloaded and kept, compressed: about " +
        lib::format_bytes(titles * (kCacheBytesPerTitle + (backgrounds ? kCacheBackgroundBytes : 0))) + " (" +
        lib::format_bytes(free_bytes) + " free). It takes " + (hours.empty() ? "a while" : "about " + hours.substr(0, hours.size() - 5)) +
        " and runs while FPKGi+ is open; titles already cached are skipped, so it can be stopped and started again. "
        "Full-screen pictures are fetched when you open them. It stops if less than 1 GB is left.",
        "Start", [categories, backgrounds] {
            store::prefetch::Options options;
            options.backgrounds = backgrounds;
            if (store::prefetch::start(categories, options)) app().toast("Caching images & info in the background.");
            else app().toast("Caching is already running.");
        });
}

void open_cache_menu() {
    if (store::prefetch::progress().running) {
        confirm("Stop caching?", "What is cached so far is kept; starting again continues from there.", "Stop",
                [] { store::prefetch::stop(); });
        return;
    }
    const auto cat = store::catalog();
    const auto tabs = visible_categories();
    size_t all = 0;
    for (Category c : tabs) all += cat->items(c).size();
    std::vector<MenuItem> choices;
    MenuItem backgrounds{"XMB background thumbnails", [] { return std::string(g_cache_backgrounds ? "On" : "Off"); },
                         [] { g_cache_backgrounds = !g_cache_backgrounds; }, [](int) { g_cache_backgrounds = !g_cache_backgrounds; }};
    backgrounds.stay_open = true;
    choices.push_back(backgrounds);
    choices.push_back({"Every tab", [all] { return lib::format_count(all); }, [tabs] { confirm_cache(tabs, "Every tab"); }, nullptr});
    for (Category c : tabs) {
        const size_t n = cat->items(c).size();
        choices.push_back({store::category_name(c), [n] { return lib::format_count(n); },
                           [c] { confirm_cache({c}, store::category_name(c)); }, nullptr});
    }
    open_menu("Cache images & info", std::move(choices), "Which titles to cache? Covers, details and screenshot thumbnails "
              "are kept on the hard disk so the store's pages show them without waiting. XMB background thumbnails are "
              "slow (a 1-2 MB download each); when off, a page makes its own when opened.");
}

class SettingsScreen : public Screen {
public:
    explicit SettingsScreen(int tab) : tab_(tab) { build(); }

    int tab() const override { return tab_; }
    std::vector<Hint> hints() const override { return {{kCircle, "Back"}, {kCross, "Select"}}; }

    void move(int dir) {
        int i = index_;
        for (int step = 0; step < (int)rows_.size(); ++step) {
            i += dir;
            if (i < 0 || i >= (int)rows_.size()) return;  // stop at the ends
            if (!rows_[i].heading) {
                index_ = i;
                return;
            }
        }
    }

    void update(const Input& in) override {
        if (in.press(kCircle)) {
            app().switch_tab(0);
            return;
        }
        build();  // values may have changed
        if (index_ >= (int)rows_.size()) index_ = first_selectable();
        if (in.repeat(kUp)) move(-1);
        if (in.repeat(kDown)) move(1);
        Row& r = rows_[index_];
        if (in.press(kCross) && r.activate) r.activate();
        if (r.adjust && (in.repeat(kLeft) || in.repeat(kRight))) {
            r.adjust(in.repeat(kRight) ? 1 : -1);
            build();
        }
    }

    void draw(Canvas& c) override {
        const Theme& t = theme();
        gfx::draw_text(c, Face::SansBold, 40, kMarginX, 150, "Settings", t.text);
        const int line = gfx::font_metrics(Face::SansSemiBold, kBodyPx).line_height;
        // The list has its own area, between the title and the footer: rows
        // scroll inside it and are never drawn over either.
        const int view_top = 214, view_h = kFooterTop - 14 - view_top;
        int total = 8, selected_top = 0;
        for (int i = 0; i < (int)rows_.size(); ++i) {
            if (i == index_) selected_top = total;
            total += rows_[i].heading ? kHeadingH : kRowH;
        }
        // The selected row is kept whole, with its section's heading when it is the first under it.
        int want_top = selected_top - 6;
        for (int i = index_ - 1; i >= 0 && rows_[i].heading; --i) want_top -= kHeadingH;
        if (want_top < scroll_) scroll_ = want_top;
        if (selected_top + kRowH > scroll_ + view_h) scroll_ = selected_top + kRowH - view_h;
        scroll_ = std::max(0, std::min(scroll_, std::max(0, total - view_h)));
        int y = view_top + 8 - scroll_;
        c.push_clip({kMarginX - 8, view_top, kContentW + 16, view_h});
        for (int i = 0; i < (int)rows_.size(); ++i) {
            const Row& r = rows_[i];
            if (r.heading) {
                gfx::draw_text(c, Face::SansBold, kSmallPx, kMarginX + 4, y + 16, r.label, t.accent);
                y += kHeadingH;
                continue;
            }
            const bool on = i == index_;
            const Rect row{kMarginX, y, kContentW, kRowH - 12};
            c.fill_rounded(row, 14, on ? t.surface_hi : gfx::with_alpha(t.surface, 170));
            if (on) c.stroke_rounded({row.x - 3, row.y - 3, row.w + 6, row.h + 6}, 17, 3, t.focus);
            const int ty = row.y + (row.h - line) / 2;
            const int lw = gfx::text_width(Face::SansSemiBold, kBodyPx, r.label);
            gfx::draw_text(c, Face::SansSemiBold, kBodyPx, row.x + 30, ty, r.label, t.text);
            if (!r.value.empty()) {
                std::string v = r.value;
                if (r.adjust) v = "\xE2\x80\xB9  " + v + "  \xE2\x80\xBA";
                // Long values (paths) are shortened so they never reach the label.
                const int avail = row.w - 60 - lw - 40;
                v = gfx::ellipsize(Face::SansSemiBold, kBodyPx, v, avail);
                const int vw = gfx::text_width(Face::SansSemiBold, kBodyPx, v);
                gfx::draw_text(c, Face::SansSemiBold, kBodyPx, row.right() - 30 - vw, ty, v, on ? t.text : t.muted);
            }
            if (r.progress >= 0) draw_progress(c, {row.x + 30, row.bottom() - 12, row.w - 60, 6}, r.progress);
            y += kRowH;
        }
        c.pop_clip();
        if (total > view_h) {
            const int h = std::max(40, view_h * view_h / total);
            const int at = view_top + (int)((int64_t)(view_h - h) * scroll_ / std::max(1, total - view_h));
            c.fill_rounded({1920 - kMarginX + 14, view_top, 6, view_h}, 3, gfx::with_alpha(t.text, 30));
            c.fill_rounded({1920 - kMarginX + 14, at, 6, h}, 3, gfx::with_alpha(t.text, 140));
        }
    }

private:
    static constexpr int kRowH = 76;
    static constexpr int kHeadingH = 52;
    int scroll_ = 0;
    int first_selectable() const {
        for (int i = 0; i < (int)rows_.size(); ++i)
            if (!rows_[i].heading) return i;
        return 0;
    }
    struct Row {
        std::string label, value;
        std::function<void()> activate;
        std::function<void(int)> adjust;
        bool heading = false;
        float progress = -1;  // 0..1: a bar along the row's bottom (Cache images & info)
    };

    void build() {
        auto cat = store::catalog();
        auto& cfg = cat->config();
        rows_.clear();
        auto onoff = [](bool b) { return std::string(b ? "On" : "Off"); };
        if (index_ < 0) index_ = 1;  // the first real row, after the heading

        rows_.push_back({"Downloads", "", nullptr, nullptr, true});
        rows_.push_back({"Download destination", cfg.download_to_usb ? "USB drive" : "Console", [] { open_download_location_menu(); }, nullptr, false});
        rows_.push_back({"Connections per download", std::to_string(cfg.connections) + (cfg.connections == 1 ? " (slowest)" : ""), nullptr,
                         [cat](int dir) {
                             cat->config().connections = std::max(1, std::min(8, cat->config().connections + dir));
                             cat->save_config();
                         },
                         false});
#ifndef LIB_PS3
        // Not on the PS3: Install hands the PKG to the XMB, which installs it
        // and removes it itself, so neither setting has anything to do there.
        rows_.push_back({"Install after downloading", onoff(cfg.install_after), nullptr,
            [cat](int) { cat->config().install_after = !cat->config().install_after; cat->save_config(); }, false});
        rows_.push_back({"Delete PKG after successful install", onoff(cfg.cleanup_after_install), nullptr,
            [cat](int) { cat->config().cleanup_after_install = !cat->config().cleanup_after_install; cat->save_config(); }, false});
        // PS4 only: its launcher and Sony's update downloader.
        rows_.push_back({"Skip launcher preflight checks", onoff(cfg.skip_game_update_checks), nullptr,
            [cat](int) { cat->config().skip_game_update_checks = !cat->config().skip_game_update_checks; cat->save_config(); }, false});
        rows_.push_back({"Sony game update downloads", "Help", [] {
            open_menu("Sony game updates", {{"Close", nullptr, [] {}, nullptr}},
                "Launcher checks do not block Sony's background update service. In PS4 Settings > System > Automatic Downloads, "
                "turn off Application Update Files. Remove a failed Sony update from Notifications > Downloads. "
                "For launch-triggered checks too, block PlayStation update servers through your router/DNS, or disconnect the console from the internet before launching. "
                "FPKGi+ does not change your console's network settings.");
        }, nullptr, false});
#endif
        rows_.push_back({"Content", "", nullptr, nullptr, true});
        rows_.push_back({"Content sources", "", [] { open_content_sources(); }, nullptr, false});
#ifndef LIB_PS3
        // The PS3's lists (PKGi's) link straight to the packages: no sign-in.
        rows_.push_back({"Archive.org account", g_archive_signing_in ? "Signing in..." : lib::archive_signed_in() ? "Signed in" : "Signed out",
                         [] { open_archive_account(); }, nullptr, false});
#endif
        rows_.push_back({"Populate via web", onoff(cfg.populate_via_web), nullptr,
                         [cat](int) {
                             cat->config().populate_via_web = !cat->config().populate_via_web;
                             cat->save_config();
                         },
                         false});
        rows_.push_back({"Reload content lists", std::to_string(cat->total()) + " titles",
                         [] { reload_catalog(); app().toast("Reloading\xE2\x80\xA6"); }, nullptr, false});
        {
            const auto cache = store::prefetch::progress();
            const float done = cache.running && cache.total ? (float)cache.done / (float)cache.total : -1.f;
            rows_.push_back({"Cache images & info", cache_value(), [] { open_cache_menu(); }, nullptr, false, done});
        }

        rows_.push_back({"Appearance", "", nullptr, nullptr, true});
        rows_.push_back({"Theme", cfg.theme == "arcade" ? "Retro arcade" : "Modern", nullptr,
                         [cat](int) {
                             cat->config().theme = cat->config().theme == "arcade" ? "modern" : "arcade";
                             set_theme(cat->config().theme == "arcade" ? ThemeId::Arcade : ThemeId::Modern);
                             cat->save_config();
                         },
                         false});

        rows_.push_back({"System", "", nullptr, nullptr, true});
        rows_.push_back({"Debug logging", onoff(cfg.debug_log), nullptr,
                         [cat](int) {
                             cat->config().debug_log = !cat->config().debug_log;
                             lib::log_set_debug(cat->config().debug_log);
                             cat->save_config();
                         },
                         false});
        rows_.push_back({"Software update", update_value(), [] { update_action(); }, nullptr, false});
        rows_.push_back({"About FPKGi+", "", [] { open_about(); }, nullptr, false});
    }

    static std::string update_value() {
        using S = store::updater::State;
        switch (store::updater::state()) {
            case S::Idle: return "Check now";
            case S::Checking: return "Checking\xE2\x80\xA6";
            case S::Current: return "Up to date (" + store::updater::current_version() + ")";
            case S::Available: return store::updater::available_version() + " available";
            case S::Downloading: {
                uint64_t done = 0, total = 0;
                store::updater::progress(done, total);
                return total ? std::to_string((int)(done * 100 / total)) + "%" : lib::format_bytes(done);
            }
            case S::Downloaded: return "Ready to install";
            case S::Failed: return "Failed: select to try again";
        }
        return std::string();
    }

    // FPKGi+ only downloads and checks its update; the user installs it from
    // the console's package installer after closing the app (it never installs
    // itself).
    static void update_action() {
        using S = store::updater::State;
        const std::string where = std::string(store::updater::kFile);
#ifdef LIB_PS3
        const std::string installer = "Game > Package Manager > Install Package Files";
#else
        const std::string installer = "Debug Settings > Game > Package Installer";
#endif
        switch (store::updater::state()) {
            case S::Available:
                open_menu("Download FPKGi+ " + store::updater::available_version() + "?",
                          {{"Download", nullptr, [] { store::updater::download(); }, nullptr},
                           {"Not now", nullptr, [] {}, nullptr}},
                          "It is saved to " + where + " and checked. Then close FPKGi+ and install it from " +
                          installer + ". FPKGi+ does not install its own updates.");
                return;
            case S::Downloading:
                open_menu("Stop the download?",
                          {{"Stop", nullptr, [] { store::updater::cancel(); }, nullptr},
                           {"Keep downloading", nullptr, [] {}, nullptr}}, "");
                return;
            case S::Downloaded:
                open_menu("Update ready", {{"Close", nullptr, [] {}, nullptr}},
                          "FPKGi+ " + store::updater::available_version() + " is saved to " + where +
                          ". Close FPKGi+, then install it from " + installer + ".");
                return;
            case S::Checking:
                return;
            case S::Failed:
                app().toast(store::updater::error());
                store::updater::check();
                return;
            default:
                store::updater::check();
        }
    }

    static void open_about();

    int tab_;
    std::vector<Row> rows_;
    int index_ = 1;  // start on the first real row (0 is a heading)
};

// ---- About: pages, the update log among them ---------------------------------------------

// One page of the About screen: a title and its text (paragraphs; lines
// starting "- " are bullets).
struct AboutPage { std::string title, text; };

// The update log (assets/changelog.txt): "# 01.00" (optionally "# 01.00 · date")
// starts a release, the lines under it are its notes. Newest first, one page
// each. Edited as text: no build step.
std::vector<AboutPage> changelog_pages() {
    std::vector<AboutPage> pages;
    std::string text;
    if (!lib::read_file(lib::join_path(platform::assets_root(), "changelog.txt"), text, 1 << 20)) return pages;
    for (const std::string& raw : lib::split(lib::replace_all(text, "\r", ""), '\n')) {
        const std::string line = lib::trim(raw);
        if (lib::starts_with(line, "# ")) {
            pages.push_back({"What's new in " + lib::trim(line.substr(2)), ""});
        } else if (!pages.empty() && !line.empty()) {
            pages.back().text += (pages.back().text.empty() ? "" : "\n") + line;
        }
    }
    return pages;
}

class AboutScreen : public Screen {
public:
    AboutScreen() {
#ifdef LIB_PS3
        pages_.push_back({"About FPKGi+",
            "FPKGi+ " LIB_VERSION_STR " for PS3 - a catalogue and downloader for your own content lists. No games or "
            "PKGs are included: add your content sources in Settings.\n"
            "Packages are saved to /dev_hdd0/packages (or a USB drive). Send to XMB hands one to the console's own "
            "installer: install it from the XMB, " + std::string(store::kXmbInstallPlace) + ".\n"
            "Its settings, content lists and metadata live in /dev_hdd0/game/FPKP30000/USRDIR/data.\n"
            "Free software under the GNU GPL v3; see USRDIR/licenses in the package."});
        for (auto& page : changelog_pages()) pages_.push_back(std::move(page));
        pages_.push_back({"Credits",
            "- Supports FPKGi-compatible content lists.\n"
            "- The PS3 port of FPKGi+ for PS4, based on Librarian by jw-notes - https://github.com/jw-notes/Librarian.\n"
            "- Install tasks and RAP/RIF support adapted from PKGi-PS3 by bucanero - https://github.com/bucanero/pkgi-ps3.\n"
            "- Avatar and theme pictures are read from their packages with FPKGi+'s own EDAT decrypter by jw-notes.\n"
            "- Cover art from GameTDB. Game details from the PlayStation Store. Screenshots and box art from "
            "libretro-thumbnails - https://github.com/libretro-thumbnails.\n"
            "- Built with PSL1GHT."});
#else
        pages_.push_back({"About FPKGi+",
            "FPKGi+ " LIB_VERSION_STR " - a standalone PS4 catalogue, downloader and package installer. "
            "No games or PKGs are included. It ships only a list of open-source homebrew from GitHub; "
            "add your own content sources in Settings for anything else. "
            "Its settings, content lists, metadata and downloads live in /data/FPKGiPlus. "
            "Installation uses the console service or GoldHEN's install folder.\n"
            "Free software under the GNU GPL v3; see the licenses folder in the package."});
        for (auto& page : changelog_pages()) pages_.push_back(std::move(page));
        pages_.push_back({"Credits",
            "- Supports FPKGi-compatible content lists.\n"
            "- Based on Librarian by jw-notes - https://github.com/jw-notes/Librarian.\n"
            "- Service credentials adapted from Itemzflow's libjbc helper by LM, Sleirsgoevy and Specter; "
            "https://github.com/LightningMods/Itemzflow."});
#endif
    }

    std::vector<Hint> hints() const override {
        std::vector<Hint> out{{kCircle, "Back"}};
        if (pages_.size() > 1) out.push_back({kLeft | kRight, "Page"});
        if (max_scroll_ > 0) out.push_back({kUp | kDown, "Scroll"});
        return out;
    }

    void update(const Input& in) override {
        if (in.press(kCircle)) { app().pop(); return; }
        const int n = (int)pages_.size();
        const int before = page_;
        if ((in.repeat(kLeft) || in.repeat(kL1)) && page_ > 0) --page_;
        if ((in.repeat(kRight) || in.repeat(kR1)) && page_ < n - 1) ++page_;
        if (page_ != before) scroll_ = 0;
        if (in.repeat(kUp)) scroll_ = std::max(0, scroll_ - 64);
        if (in.repeat(kDown)) scroll_ = std::min(max_scroll_, scroll_ + 64);
    }

    void draw(Canvas& c) override {
        const Theme& t = theme();
        const AboutPage& page = pages_[page_];
        const int x = kMarginX, w = kContentW;
        // The page's title, where it is among the pages, and dots for all of them.
        gfx::draw_text(c, Face::SansBold, 40, x, 150, page.title, t.text);
        const std::string where = std::to_string(page_ + 1) + " of " + std::to_string(pages_.size());
        const int ww = gfx::text_width(Face::Sans, kSmallPx, where);
        gfx::draw_text(c, Face::Sans, kSmallPx, x + w - ww, 162, where, t.muted);
        const int dots_w = (int)pages_.size() * 22;
        for (int i = 0; i < (int)pages_.size(); ++i)
            c.fill_circle(x + w - ww - 30 - dots_w + i * 22 + 7, 176, i == page_ ? 7 : 5,
                          i == page_ ? t.accent : gfx::with_alpha(t.text, 70));
        // The text, scrolling inside its area.
        const int top = 226, bottom = kFooterTop - 16;
        c.fill_rounded({x - 8, top - 16, w + 16, bottom - top + 24}, 18, gfx::with_alpha(t.surface, 190));
        c.push_clip({x, top, w, bottom - top});
        int y = top - scroll_;
        const int line_h = std::max(1, gfx::font_metrics(Face::Sans, kBodyPx).line_height);
        for (const std::string& line : lib::split(page.text, '\n')) {
            if (lib::starts_with(line, "- ")) {
                gfx::draw_text(c, Face::SansBold, kBodyPx, x + 20, y, "\xE2\x80\xA2", t.accent);
                y += gfx::draw_wrapped(c, Face::Sans, kBodyPx, x + 54, y, w - 74, line.substr(2), t.text) + line_h / 3;
            } else {
                y += gfx::draw_wrapped(c, Face::Sans, kBodyPx, x + 20, y, w - 40, line, t.text) + line_h / 2;
            }
        }
        c.pop_clip();
        max_scroll_ = std::max(0, y + scroll_ - bottom + 24);
        scroll_ = std::min(scroll_, max_scroll_);
    }

private:
    std::vector<AboutPage> pages_;
    int page_ = 0, scroll_ = 0, max_scroll_ = 0;
};

void SettingsScreen::open_about() { app().push(std::make_unique<AboutScreen>()); }

// ---- the header's tabs: categories, then Downloads and Settings ----------------------------

std::vector<std::string> tab_names() {
    std::vector<std::string> names;
    for (Category c : visible_categories()) names.push_back(store::category_name(c));
    if (names.empty()) names.push_back("Store");
    names.push_back("Downloads");
    names.push_back("Settings");
    return names;
}

std::unique_ptr<Screen> make_tab_screen(int tab) {
    const auto cats = visible_categories();
    const int n = std::max(1, (int)cats.size());
    if (tab == n + 1) return std::make_unique<SettingsScreen>(tab);
    if (tab >= n) return std::make_unique<DownloadsScreen>(tab);
    return std::make_unique<StoreScreen>(tab, cats.empty() ? Category::Games : cats[tab]);
}

}  // namespace ui
