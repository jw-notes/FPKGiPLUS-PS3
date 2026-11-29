// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.
//
// PS3 install tasks: handing a downloaded PKG to the console's own installer.
// Adapted from PKGi-PS3 by bucanero (https://github.com/bucanero/pkgi-ps3,
// GPL-2.0-or-later): its install and download task folders, task files and
// their fixed data (source/pkgi_download.c, include/pdb_data.h). See NOTICE.
//
// A task is a folder /dev_hdd0/vsh/game_pkg/<id> (ids from 80000002) holding
// the PKG, ICON_FILE (a PNG), d0.pdb, d1.pdb and an empty f0.pdb. The XMB
// lists it under Game as "★ Install "<name>"" (or installs it after a
// restart); the console installs it, FPKGi+ decrypts nothing.
#pragma once
#include <stdint.h>

#include <string>
#include <vector>

namespace store::ps3task {

constexpr const char* kInstallRoot = "/dev_hdd0/vsh/game_pkg";
constexpr uint32_t kFirstTaskId = 80000002;

// The contents of d0.pdb (`d1` false) or d1.pdb (`d1` true) for a PKG of
// `size` bytes named `file_name`, shown as `title`, whose task folder is
// `folder`. Numbers are big-endian, as the console reads them.
std::string install_pdb(const std::string& title, const std::string& file_name, const std::string& folder,
                        uint64_t size, bool d1);

// A PS3 PKG's content ID ("UP0001-NPUA80083_00-0000000000000000") from its
// header, or "" when `pkg` is not one.
std::string content_id_of(const std::string& pkg);

// Creates the task for the PKG at `pkg` (moved into it, renamed
// "<content ID>.pkg") with the icon PNG bytes `icon`. The folder created, or
// "" with `problem` set.
std::string create(const std::string& pkg, const std::string& title, const std::string& icon, std::string& problem,
                   const std::string& root = kInstallRoot);

// The task folders whose PKG is `id`: a content ID (the PKG
// "<content ID>.pkg") or a title ID (any PKG "XX0000-<title ID>_00-...").
// Packages waiting for the XMB to install them; the console removes a task
// once it has installed it. Use the content ID when known: many themes and
// add-ons share one title ID.
std::vector<std::string> tasks_for(const std::string& id, const std::string& root = kInstallRoot);

struct PendingInstall {
    std::string content_id;
    std::string path;
};
// One directory scan for Downloads, including after reopening the app.
std::vector<PendingInstall> pending_installs(const std::string& root = kInstallRoot);

// Removes a task folder (an install or a background download) and the PKG in
// it. True when it is gone.
bool remove(const std::string& folder);

// ---- background downloads (the XMB's Download Manager) --------------------
//
// A download task is a folder /dev_hdd0/vsh/task/<id> (ids from 10000002)
// holding ICON_FILE, d0.pdb (the link, size, name and content ID) and a
// zero-filled "<content ID>.pkg" of the full size. The XMB downloads it in
// the background, also while FPKGi+ is closed, lists it under Game as
// "★ Download "<name>"", and offers to install it when it has finished.

constexpr const char* kDownloadRoot = "/dev_hdd0/vsh/task";
constexpr uint32_t kFirstDownloadId = 10000002;

// The contents of a download task's d0.pdb.
std::string download_pdb(const std::string& title, const std::string& url, const std::string& content_id,
                         const std::string& folder, uint64_t size);

// Creates the download task for `url` (`size` bytes, the package
// "<content_id>.pkg") with the icon PNG bytes `icon`. The folder created, or
// "" with `problem` set.
std::string queue_download(const std::string& url, const std::string& title, const std::string& content_id,
                           uint64_t size, const std::string& icon, std::string& problem,
                           const std::string& root = kDownloadRoot);

// The background download tasks for `id` (a content ID or title ID, as tasks_for).
std::vector<std::string> downloads_for(const std::string& id, const std::string& root = kDownloadRoot);

}  // namespace store::ps3task
