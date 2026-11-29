// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.
//
// Installing on the PS3, as PKGi-PS3 by bucanero does: a downloaded PKG is
// handed to the console's own installer as an install task
// (store/ps3_install_task.*): the PKG moves into the console's internal package
// location, /dev_hdd0/vsh/game_pkg/<id>, and the XMB lists it as
// "★ Install "<name>"" (on Evilnat/Cobra firmware under Game > ★ Package
// Manager > ★ PlayStation™Network Content). The XMB installs it from there and
// registers the title, so it appears under Game like any installed title.
//
// FPKGi+ does not unpack packages into /dev_hdd0/game itself: the files land
// there but the XMB never lists such a title (2026-11-18).

#include <lv2/process.h>
#include <sys/process.h>

#include <stdlib.h>

#include <map>
#include <vector>

#include "core/fs.h"
#include "core/log.h"
#include "core/text.h"
#include "net/http.h"
#include "net/url.h"
#include "platform/platform.h"
#include "store/downloads.h"
#include "store/installer.h"
#include "store/ps3_install_task.h"
#include "store/ps3_pkg.h"
#include "store/ps3_license.h"

#ifndef PS3_APPID
#define PS3_APPID "FPKP30000"
#endif

namespace store {

// Drops the cached list of packages waiting for the XMB (after one is added
// or removed).
void forget_waiting();

bool installer_init() { return true; }
bool installer_ready() { return true; }
std::string installer_problem() { return ""; }
bool can_install_from_url() { return false; }
bool query_app_registered(const std::string&, bool&) { return false; }

InstallResult platform_install_local(const std::string& file, const Item& item) {
    InstallResult r;
    if (const std::string self = self_install_problem(file, item); !self.empty()) {
        r.message = self;
        return r;
    }
    if (!is_package_file(file)) {
        r.message = "This file is not a PS3 package.";
        return r;
    }
    ps3pkg::Info info;
    std::string problem;
    if (!ps3pkg::read_info(file, info, problem)) {
        r.message = item.name + ": " + problem;
        LOG("installer: %s: %s", file.c_str(), problem.c_str());
        return r;
    }
    LOG("installer: %s (%s, type 0x%x) goes to the console's installer", file.c_str(), info.content_id.c_str(),
        (unsigned)info.content_type);
    Item licensed = item;
    if (!license::rap_absent(licensed.rap)) {
        if (!licensed.content_id.empty() && licensed.content_id != info.content_id) {
            r.message = "The package's content ID differs from its list's licence.";
            return r;
        }
        licensed.content_id = info.content_id;
        licensed.title_id = info.content_id.substr(7, 9);
    }
    const license::Result licence = license::prepare(licensed);
    if (!licence.ok) { r.message = licence.message; return r; }
    // The task folder is on the console's disk, and the PKG is moved there:
    // one on a USB drive is installed from Package Manager instead.
    if (!lib::starts_with(file, "/dev_hdd0/")) {
        r.message = item.name + " is on a USB drive: install it from Package Manager > Install Package Files.";
        return r;
    }
    // The task's icon: FPKGi+'s own (the catalogue's covers are JPEG).
    std::string icon;
    lib::read_file("/dev_hdd0/game/" PS3_APPID "/ICON0.PNG", icon, 1 << 20);
    const std::string task = ps3task::create(file, item.name.empty() ? item.title_id : item.name, icon, problem);
    if (task.empty()) {
        r.message = "Could not queue " + item.name + " for installing: " + problem;
        LOG("installer: %s", r.message.c_str());
        return r;
    }
    r.ok = true;
    // task_id stays -1: the console reports nothing back to poll.
    r.message = item.name + " is ready to install from the XMB: " + kXmbInstallPlace + ".";
    if (!licence.message.empty()) r.message += " " + licence.message;
    r.note = licence.message;
    forget_waiting();
    return r;
}

namespace {
// Content ID (or title ID) -> its waiting task folders, read again at most
// every few seconds (the grid asks for every box it draws).
std::map<std::string, std::vector<std::string>> g_waiting;

// What finds a title's tasks: its content ID when the list gives one (many
// themes and add-ons share one title ID), else its title ID.
std::string task_key(const Item& item) { return item.content_id.size() == 36 ? item.content_id : item.title_id; }
uint64_t g_waiting_read = 0;

const std::vector<std::string>& waiting_tasks(const std::string& title_id) {
    const uint64_t now = platform::now_ms();
    if (g_waiting_read == 0 || now - g_waiting_read > 3000) {
        g_waiting.clear();
        g_waiting_read = now ? now : 1;
    }
    auto found = g_waiting.find(title_id);
    if (found == g_waiting.end()) found = g_waiting.emplace(title_id, ps3task::tasks_for(title_id)).first;
    return found->second;
}
}  // namespace

void forget_waiting() { g_waiting_read = 0; }

bool waiting_for_xmb(const Item& item) { return !waiting_tasks(task_key(item)).empty(); }

bool remove_waiting_for_xmb(const Item& item, std::string& message) {
    const std::vector<std::string> tasks = ps3task::tasks_for(task_key(item));
    bool all = true;
    for (const auto& folder : tasks) all = ps3task::remove(folder) && all;
    forget_waiting();
    message = tasks.empty() ? "No PKG of " + item.name + " is waiting in the XMB."
              : all         ? "Deleted the PKG of " + item.name + " waiting in the XMB."
                            : "Could not delete all of the PKG waiting in the XMB.";
    return all && !tasks.empty();
}

// ---- background downloads ----------------------------------------------------

namespace {
std::map<std::string, std::vector<std::string>> g_xmb_downloads;
uint64_t g_xmb_downloads_read = 0;

const std::vector<std::string>& xmb_downloads(const std::string& title_id) {
    const uint64_t now = platform::now_ms();
    if (g_xmb_downloads_read == 0 || now - g_xmb_downloads_read > 3000) {
        g_xmb_downloads.clear();
        g_xmb_downloads_read = now ? now : 1;
    }
    auto found = g_xmb_downloads.find(title_id);
    if (found == g_xmb_downloads.end())
        found = g_xmb_downloads.emplace(title_id, ps3task::downloads_for(title_id)).first;
    return found->second;
}

// The package's size as its server gives it (following redirects), or 0.
uint64_t remote_size(const std::string& url) {
    std::string at = url;
    for (int hop = 0; hop < 5; ++hop) {
        lib::HttpRawResult seen;
        lib::http_perform("GET", at, "", {{"Range", "bytes=0-0"}}, 20, [](const char*, size_t) { return true; },
                          [&seen](const lib::HttpRawResult& head) {
                              seen = head;
                              return false;  // the headers are enough
                          });
        if (seen.status >= 300 && seen.status < 400 && !seen.location.empty()) {
            at = lib::resolve_url(at, seen.location);
            continue;
        }
        if (seen.status == 206) {
            // "bytes 0-0/1234567"
            const size_t slash = seen.content_range.rfind('/');
            if (slash != std::string::npos) return strtoull(seen.content_range.c_str() + slash + 1, nullptr, 10);
        }
        if (seen.status == 200) return seen.content_length;
        LOG("downloads: size of %s: HTTP %d %s", at.c_str(), seen.status, seen.error.c_str());
        return 0;
    }
    return 0;
}
}  // namespace

std::string background_download_problem(const Item& item) {
    if (item.content_id.size() != 36) return "its list gives no content ID, which the XMB needs to name the package.";
    if (!lib::starts_with(item.url, "http://")) return "the XMB's Download Manager only takes http:// links.";
    return "";
}

InstallResult download_in_background(const Item& item) {
    InstallResult r;
    if (const std::string problem = background_download_problem(item); !problem.empty()) {
        r.message = item.name + " cannot be downloaded in the background: " + problem;
        return r;
    }
    if (!ps3task::downloads_for(task_key(item)).empty()) {
        r.message = item.name + " is already in the XMB's downloads.";
        return r;
    }
    const uint64_t size = remote_size(item.url);
    if (size == 0) {
        r.message = "Could not reach the server for " + item.name + ". Check the network and try again.";
        return r;
    }
    uint64_t free_bytes = 0;
    if (lib::free_space("/dev_hdd0", free_bytes) && free_bytes < size + kStorageReserve) {
        r.message = "Not enough free space for " + item.name + ": it needs " + lib::format_bytes(size) + ", " +
                    lib::format_bytes(free_bytes) + " is free.";
        return r;
    }
    std::string icon, problem;
    const license::Result licence = license::prepare(item);
    if (!licence.ok) { r.message = licence.message; return r; }
    lib::read_file("/dev_hdd0/game/" PS3_APPID "/ICON0.PNG", icon, 1 << 20);
    const std::string task = ps3task::queue_download(item.url, item.name.empty() ? item.title_id : item.name,
                                                     item.content_id, size, icon, problem);
    g_xmb_downloads_read = 0;
    if (task.empty()) {
        r.message = "Could not add " + item.name + " to the XMB's downloads: " + problem;
        return r;
    }
    r.ok = true;
    r.message = item.name + " was added to the XMB's downloads. Restart the PS3 to start it (the console only "
                "picks up new background downloads when it starts); once downloaded it is listed to install in " +
                std::string(kXmbInstallPlace) + ".";
    if (!licence.message.empty()) r.message += " " + licence.message;
    return r;
}

bool in_xmb_downloads(const Item& item) { return !xmb_downloads(task_key(item)).empty(); }

bool remove_from_xmb_downloads(const Item& item, std::string& message) {
    const std::vector<std::string> tasks = ps3task::downloads_for(task_key(item));
    bool all = true;
    for (const auto& folder : tasks) all = ps3task::remove(folder) && all;
    g_xmb_downloads_read = 0;
    message = tasks.empty() ? item.name + " is not in the XMB's downloads."
              : all         ? "Removed " + item.name + " from the XMB's downloads."
                            : "Could not remove all of " + item.name + " from the XMB's downloads.";
    return all && !tasks.empty();
}

// No task is polled on the PS3 (the console's installer reports nothing back).
InstallTaskProgress query_install_task(int32_t) {
    return {InstallTaskState::Failed, "The install was handed to the XMB."};
}

bool release_install_task(int32_t, bool, std::string& problem) {
    problem.clear();
    return true;
}

InstallResult install_from_url(const std::string&, const Item&) {
    InstallResult r;
    r.message = "The PS3 cannot install from a link. Download the package first.";
    return r;
}

std::string launch_path(const Item& item) {
    // PSN titles (NP...) installed from a PKG run from their own folder.
    // A disc game's folder (BLUS, BLES...) holds only its updates: it needs the disc.
    if (item.title_id.size() != 9 || !lib::starts_with(item.title_id, "NP")) return "";
    const std::string eboot = "/dev_hdd0/game/" + item.title_id + "/USRDIR/EBOOT.BIN";
    return lib::file_exists(eboot) ? eboot : "";
}

InstallResult launch_title(const Item& item) {
    InstallResult r;
    const std::string eboot = launch_path(item);
    if (eboot.empty()) {
        r.message = "Start " + item.name + " from the XMB (Game).";
        return r;
    }
    // FPKGi+ is replaced by the title (CFW runs an installed title's EBOOT.BIN
    // this way). Downloads stop first, so the queue is saved and the running
    // one comes back paused; the display is released for the title.
    LOG("launch: %s (%s)", item.title_id.c_str(), eboot.c_str());
    downloads().stop();
    platform::shutdown();
    sysProcessExitSpawn2(eboot.c_str(), nullptr, nullptr, nullptr, 0, 1001, SYS_PROCESS_SPAWN_STACK_SIZE_1M);
    // Only reached if the title could not be started.
    r.message = "Could not start " + item.name + ".";
    return r;
}

// Never deletes on the PS3: the XMB keeps its own record of the titles it
// installed, and removing only the folder left the title listed with a blank
// icon (2026-11-18). Its own Delete removes both.
InstallResult delete_app(const Item& item) {
    InstallResult r;
    r.message = "Delete " + item.name + " from the XMB: under Game, select it, press Triangle and choose Delete.";
    return r;
}

}  // namespace store
