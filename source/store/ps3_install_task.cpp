// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.
//
// See ps3_install_task.h. The three fixed data blocks are PKGi-PS3's
// install_data_pdb, pkg_d0top_data and pkg_d0end_data (include/pdb_data.h,
// by bucanero, GPL-2.0-or-later), byte for byte; the field order follows its
// create_install_pdb_files() and create_queue_pdb_files() (single-part
// packages). Rewritten for FPKGi+: explicit big-endian fields, std::string
// output, each task created by one function, and the task's date is now.

#include "store/ps3_install_task.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <utility>

#include "core/fs.h"
#include "core/log.h"
#include "core/text.h"

namespace store::ps3task {

namespace {

// PKGi-PS3 include/pdb_data.h: install_data_pdb (123 bytes).
const unsigned char kInstallHead[] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x64, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x65, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x66, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x6B, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
    0x03, 0x00, 0x00, 0x00, 0x68, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x6C, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xDA, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00,
    0x00, 0xCD, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x01};
static_assert(sizeof kInstallHead == 123, "install_data_pdb");

// PKGi-PS3 include/pdb_data.h: pkg_d0end_data (110 bytes).
const unsigned char kTail[] = {
    0x00, 0x00, 0x00, 0xF0, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x05,
    0x00, 0x00, 0x00, 0xF1, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00,
    0xF2, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0xF4, 0x00, 0x00,
    0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x19, 0x62, 0x00, 0x00, 0x00, 0xDA, 0x00, 0x00,
    0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0xCD, 0x00, 0x00, 0x00, 0x01, 0x00,
    0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0xEC, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x01, 0x00, 0x00, 0x00, 0xFC, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00};
static_assert(sizeof kTail == 110, "pkg_d0end_data");

// PKGi-PS3 include/pdb_data.h: pkg_d0top_data (157 bytes), the start of a
// download task's d0.pdb.
const unsigned char kDownloadHead[] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x64, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x65, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x66, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x6B, 0x00,
    0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x68, 0x00, 0x00, 0x00,
    0x04, 0x00, 0x00, 0x00, 0x04, 0x80, 0x02, 0x3E, 0x1A, 0x00, 0x00, 0x00, 0x6C, 0x00, 0x00, 0x00, 0x04, 0x00,
    0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF8, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
    0x04, 0x9D, 0xC0, 0xD3, 0x64, 0x00, 0x00, 0x00, 0xF9, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x20, 0x03,
    0x69, 0x6E, 0x20, 0x6D, 0x65, 0x6D, 0x6F, 0x72, 0x79, 0x20, 0x6F, 0x66, 0x20, 0x4C, 0x65, 0x6F, 0x6E, 0x20,
    0x61, 0x6E, 0x64, 0x20, 0x4C, 0x75, 0x6E, 0x61, 0x20, 0x3C, 0x33, 0x03, 0x00};
static_assert(sizeof kDownloadHead == 157, "pkg_d0top_data");

// Field ids (psdevwiki: Project Database (PDB)).
constexpr uint32_t kDownloadedSize = 0xD0, kExpectedSize = 0xCE, kTitle = 0x69, kFileName = 0xCB, kIcon = 0x6A,
                   kIconAgain = 0x00, kDateTime = 0xCC, kUrl = 0xCA, kContentId = 0xD9;

// "Wed, 18 Nov 2026 14:05:00 GMT", now.
std::string http_date() {
    const time_t now = time(nullptr);
    struct tm utc {};
    gmtime_r(&now, &utc);
    char buf[40];
    strftime(buf, sizeof buf, "%a, %d %b %Y %H:%M:%S GMT", &utc);
    return buf;
}

void be32(std::string& out, uint32_t v) {
    for (int shift = 24; shift >= 0; shift -= 8) out += (char)((v >> shift) & 0xFF);
}

// id, the length twice, the value: a string's length counts its final NUL.
void field_string(std::string& out, uint32_t id, const std::string& value) {
    be32(out, id);
    be32(out, (uint32_t)value.size() + 1);
    be32(out, (uint32_t)value.size() + 1);
    out += value;
    out += '\0';
}

void field_u64(std::string& out, uint32_t id, uint64_t value) {
    be32(out, id);
    be32(out, 8);
    be32(out, 8);
    be32(out, (uint32_t)(value >> 32));
    be32(out, (uint32_t)value);
}

}  // namespace

std::string install_pdb(const std::string& title, const std::string& file_name, const std::string& folder,
                        uint64_t size, bool d1) {
    std::string out((const char*)kInstallHead, sizeof kInstallHead);
    field_u64(out, kDownloadedSize, size);
    field_u64(out, kExpectedSize, size);
    field_string(out, kTitle, "\xE2\x98\x85 Install \"" + title + "\"");  // ★ Install "<name>"
    field_string(out, kFileName, file_name);
    const std::string icon = folder + "/ICON_FILE";
    if (d1) field_string(out, kIconAgain, icon);
    field_string(out, kIcon, icon);
    out.append((const char*)kTail, sizeof kTail);
    return out;
}

std::string content_id_of(const std::string& pkg) {
    FILE* f = lib::open_file(pkg, "rb");
    if (!f) return "";
    char head[0x60] = {};
    const size_t n = fread(head, 1, sizeof head, f);
    fclose(f);
    // PS3 PKG header: magic "\x7FPKG" at 0, content ID (36 characters) at 0x30.
    if (n < sizeof head || memcmp(head, "\x7F" "PKG", 4) != 0) return "";
    std::string id(head + 0x30, strnlen(head + 0x30, 36));
    for (char c : id)
        if (!isalnum((unsigned char)c) && c != '-' && c != '_') return "";
    return id.size() == 36 ? id : "";
}

std::string create(const std::string& pkg, const std::string& title, const std::string& icon, std::string& problem,
                   const std::string& root) {
    const uint64_t size = lib::file_size(pkg);
    if (size == 0) {
        problem = "The package is missing or empty.";
        return "";
    }
    // The PKG is named by its content ID inside the task, as PKGi-PS3 does
    // ("UP0001-NPUA80083_00-....pkg"). A download's own name, with quotes,
    // brackets, spaces or "®", was left uninstalled by the XMB (2026-11-17).
    const std::string content_id = content_id_of(pkg);
    if (content_id.empty()) {
        problem = "This is not a PS3 package (no content ID in its header).";
        return "";
    }
    uint32_t id = kFirstTaskId;
    while (lib::dir_exists(root + "/" + std::to_string(id))) ++id;
    const std::string folder = root + "/" + std::to_string(id);
    if (!lib::make_dirs(folder)) {
        problem = "Could not create " + folder + ".";
        return "";
    }
    const std::string file_name = content_id + ".pkg";
    const bool written = lib::write_file_atomic(folder + "/ICON_FILE", icon) &&
                         lib::write_file_atomic(folder + "/d0.pdb", install_pdb(title, file_name, folder, size, false)) &&
                         lib::write_file_atomic(folder + "/d1.pdb", install_pdb(title, file_name, folder, size, true)) &&
                         lib::write_file_atomic(folder + "/f0.pdb", "");
    // The PKG goes in last: a task the XMB finds is always complete.
    if (!written || !lib::rename_file(pkg, folder + "/" + file_name)) {
        problem = "Could not prepare the install task in " + folder + ".";
        for (const char* name : {"ICON_FILE", "d0.pdb", "d1.pdb", "f0.pdb"}) lib::remove_file(folder + "/" + name);
        lib::remove_dir(folder);
        return "";
    }
    LOG("installer: task %s for %s (%llu bytes)", folder.c_str(), file_name.c_str(), (unsigned long long)size);
    return folder;
}

std::string download_pdb(const std::string& title, const std::string& url, const std::string& content_id,
                         const std::string& folder, uint64_t size) {
    std::string out((const char*)kDownloadHead, sizeof kDownloadHead);
    field_u64(out, kDownloadedSize, 0);
    field_u64(out, kExpectedSize, size);
    field_string(out, kFileName, content_id + ".pkg");
    field_string(out, kDateTime, http_date());
    field_string(out, kUrl, url);
    field_string(out, kIcon, folder + "/ICON_FILE");
    field_string(out, kTitle, "\xE2\x98\x85 Download \"" + title + "\"");  // ★ Download "<name>"
    field_string(out, kContentId, content_id);
    out.append((const char*)kTail, sizeof kTail);
    return out;
}

std::string queue_download(const std::string& url, const std::string& title, const std::string& content_id,
                           uint64_t size, const std::string& icon, std::string& problem, const std::string& root) {
    bool id_ok = content_id.size() == 36;
    for (char c : content_id)
        if (!isalnum((unsigned char)c) && c != '-' && c != '_') id_ok = false;
    if (!id_ok) {
        problem = "The list gives no content ID for it.";
        return "";
    }
    if (size == 0) {
        problem = "Its size is not known.";
        return "";
    }
    if (url.compare(0, 7, "http://") != 0 && url.compare(0, 8, "https://") != 0) {
        problem = "Its link is not a web address.";
        return "";
    }
    uint32_t id = kFirstDownloadId;
    while (lib::dir_exists(root + "/" + std::to_string(id))) ++id;
    const std::string folder = root + "/" + std::to_string(id);
    if (!lib::make_dirs(folder)) {
        problem = "Could not create " + folder + ".";
        return "";
    }
    // The package is created at its full size (as PKGi-PS3 does); the XMB
    // fills it in. d0.pdb goes in last: a task the XMB finds is complete.
    const std::string pkg = folder + "/" + content_id + ".pkg";
    bool written = lib::write_file_atomic(folder + "/ICON_FILE", icon) && lib::write_file_atomic(pkg, "");
    if (written && truncate(pkg.c_str(), (off_t)size) != 0) written = false;
    if (written) written = lib::write_file_atomic(folder + "/d0.pdb", download_pdb(title, url, content_id, folder, size));
    if (!written) {
        problem = "Could not prepare the download task in " + folder + " (is there " + lib::format_bytes(size) +
                  " free?).";
        for (const std::string& name : {std::string("ICON_FILE"), std::string("d0.pdb"), content_id + ".pkg"})
            lib::remove_file(folder + "/" + name);
        lib::remove_dir(folder);
        return "";
    }
    LOG("downloads: background task %s for %s (%llu bytes)", folder.c_str(), content_id.c_str(),
        (unsigned long long)size);
    return folder;
}

namespace {
// `key`: a content ID (36 characters: the PKG named exactly so) or a title
// ID (any PKG of that title).
std::vector<std::string> tasks_with(const std::string& key, const std::string& root) {
    std::vector<std::string> found;
    if (key.empty()) return found;
    const bool exact = key.size() == 36;
    const std::string mark = "-" + key + "_";
    std::vector<lib::DirEntry> tasks;
    if (!lib::list_dir(root, tasks, false)) return found;
    for (const auto& task : tasks) {
        if (!task.is_dir || task.name == "." || task.name == "..") continue;
        const std::string folder = root + "/" + task.name;
        std::vector<lib::DirEntry> files;
        if (!lib::list_dir(folder, files, false)) continue;
        for (const auto& f : files) {
            if (f.is_dir || f.name.size() < 4 || f.name.compare(f.name.size() - 4, 4, ".pkg") != 0) continue;
            if (exact ? f.name == key + ".pkg" : f.name.find(mark) != std::string::npos) {
                found.push_back(folder);
                break;
            }
        }
    }
    return found;
}
}  // namespace

std::vector<std::string> tasks_for(const std::string& id, const std::string& root) { return tasks_with(id, root); }

std::vector<PendingInstall> pending_installs(const std::string& root) {
    std::vector<PendingInstall> out;
    std::vector<lib::DirEntry> folders;
    if (!lib::list_dir(root, folders, false)) return out;
    for (const auto& folder : folders) {
        if (!folder.is_dir || folder.name.empty() || folder.name.size() > 9 ||
            folder.name.find_first_not_of("0123456789") != std::string::npos ||
            strtoul(folder.name.c_str(), nullptr, 10) < kFirstTaskId) continue;
        const std::string at = lib::join_path(root, folder.name);
        if (!lib::file_exists(at + "/d0.pdb") || !lib::file_exists(at + "/f0.pdb")) continue;
        std::vector<lib::DirEntry> files;
        if (!lib::list_dir(at, files, false)) continue;
        for (const auto& file : files) {
            if (file.is_dir || file.name.size() != 40 || !lib::ends_with(file.name, ".pkg")) continue;
            const std::string cid = file.name.substr(0, 36);
            if (cid[6] != '-' || cid[16] != '_' || cid[19] != '-' ||
                cid.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos) continue;
            out.push_back({cid, lib::join_path(at, file.name)});
        }
    }
    return out;
}

std::vector<std::string> downloads_for(const std::string& id, const std::string& root) { return tasks_with(id, root); }

bool remove(const std::string& folder) {
    // Only a task folder under the install or download root, never anything
    // above it, and never the console's own tasks (ids below ours).
    if (folder.find("..") != std::string::npos) return false;
    bool ours = false;
    for (const auto& [root, first] : {std::pair<std::string, uint32_t>{kInstallRoot, kFirstTaskId},
                                      std::pair<std::string, uint32_t>{kDownloadRoot, kFirstDownloadId}}) {
        const std::string prefix = root + "/";
        if (folder.compare(0, prefix.size(), prefix) != 0) continue;
        const std::string id = folder.substr(prefix.size());
        ours = !id.empty() && id.size() <= 9 && id.find_first_not_of("0123456789") == std::string::npos &&
               strtoul(id.c_str(), nullptr, 10) >= first;
    }
    if (!ours) return false;
    const bool gone = lib::remove_tree(folder);
    LOG("installer: task %s %s", folder.c_str(), gone ? "removed" : "could not be removed");
    return gone;
}

}  // namespace store::ps3task
