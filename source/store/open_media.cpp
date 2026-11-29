// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.

#include "store/open_media.h"

#include <time.h>

#include <algorithm>
#include <cctype>
#include <list>
#include <memory>
#include <mutex>
#include <set>

#include "core/fs.h"
#include "core/log.h"
#include "core/text.h"
#include "net/http.h"
#include "platform/platform.h"
#include "store/metadata.h"

namespace store {
namespace {

constexpr const char* kUserAgent = "FPKGiPlus (https://github.com/jw-notes/FPKGiPLUS-PS3)";
constexpr int64_t kIndexMaxAge = 30 * 24 * 3600;  // a libretro index is fetched again after 30 days

// Letters and digits only, lower case, without "the" and any (...) or [...]
// tags: "Getaway, The (Europe)" and "The Getaway" are the same.
std::string key_of(const std::string& name) {
    std::string plain;
    int depth = 0;
    for (char c : lib::decode_entities(name)) {
        if (c == '(' || c == '[') { ++depth; continue; }
        if (c == ')' || c == ']') { if (depth) --depth; continue; }
        if (!depth) plain += c;
    }
    std::string spaced;
    for (unsigned char c : lib::lower(plain)) spaced += (std::isalnum(c) || c >= 128) ? (char)c : ' ';
    std::string out;
    for (const std::string& word : lib::split(lib::collapse_space(spaced), ' ')) {
        if (word.empty() || word == "the") continue;
        if (!out.empty()) out += ' ';
        out += word;
    }
    return out;
}

// ---- libretro-thumbnails (PS3, PS1, PS2, PSP) ----------------------------------

const char* libretro_repo(const Item& item) {
    switch (item.category) {
        // PS3 games: mostly disc releases (about 800 titles); a PSN title is
        // found only when its name is the same.
        case Category::Games: return "Sony_-_PlayStation_3";
        case Category::PS1: return "Sony_-_PlayStation";
        case Category::PS2: return "Sony_-_PlayStation_2";
        case Category::PSP: return "Sony_-_PlayStation_Portable";
        default: return nullptr;
    }
}

// One folder's pictures ("Named_Snaps"): (match key, name) sorted by key, so
// a title is found with a binary search instead of normalising every name.
struct Index {
    std::vector<std::pair<std::string, std::string>> by_key;
};
using IndexPtr = std::shared_ptr<const Index>;

std::mutex g_index_lock;
// The last folders used (a run caches one tab, browsing shows one tab's
// covers): about 1.5 MB each for 9,000 names, so only two (memory ran out on
// the PS3 with more pictures around, 2026-11-29).
std::list<std::pair<std::string, IndexPtr>> g_indexes;
constexpr size_t kIndexesKept = 2;

IndexPtr make_index(std::vector<std::pair<std::string, std::string>> entries) {
    std::sort(entries.begin(), entries.end());
    auto index = std::make_shared<Index>();
    index->by_key = std::move(entries);
    return index;
}

IndexPtr index_of_names(const std::vector<std::string>& names) {
    std::vector<std::pair<std::string, std::string>> entries;
    entries.reserve(names.size());
    for (const auto& name : names)
        if (!name.empty()) entries.emplace_back(key_of(name), name);
    return make_index(std::move(entries));
}

// The file names in a GitHub tree listing, found by scanning for "path":
// rather than parsing a 2 MB answer into a JSON tree (tens of MB on the PS3).
std::vector<std::string> png_names(const std::string& listing) {
    std::vector<std::string> out;
    const std::string marker = "\"path\":";
    for (size_t at = listing.find(marker); at != std::string::npos; at = listing.find(marker, at)) {
        at += marker.size();
        while (at < listing.size() && (listing[at] == ' ' || listing[at] == '\n' || listing[at] == '\r' || listing[at] == '\t')) ++at;
        if (at >= listing.size() || listing[at] != '"') continue;
        ++at;
        size_t end = at;
        while (end < listing.size() && listing[end] != '"') end += listing[end] == '\\' ? 2 : 1;
        if (end >= listing.size()) break;
        std::string path = listing.substr(at, end - at);
        if (path.find('\\') != std::string::npos) path = lib::Json::parse("\"" + path + "\"").str();
        if (path.size() > 4 && path.compare(path.size() - 4, 4, ".png") == 0) out.push_back(path.substr(0, path.size() - 4));
        at = end;
    }
    return out;
}

std::string get_text(const std::string& url, bool& ok) {
    lib::HttpRequest request;
    request.url = url;
    request.headers.emplace_back("User-Agent", kUserAgent);
    request.timeout_seconds = 30;
    request.max_bytes = 8 * 1024 * 1024;
    auto response = lib::http_request(request);
    ok = response.ok();
    if (!ok) LOG("open media: %s: %s", url.c_str(), lib::describe_failure(response).c_str());
    return std::move(response.body);
}

// The index file: the fetch time, then "key<TAB>name" lines in key order.
// Earlier builds kept names only (".txt"); those are converted, not fetched.
IndexPtr read_index_file(const std::string& path, int64_t& fetched) {
    std::string text;
    if (!lib::read_file(path, text, 16 * 1024 * 1024)) return nullptr;
    std::vector<std::pair<std::string, std::string>> entries;
    size_t at = text.find('\n');
    fetched = atoll(text.substr(0, at).c_str());
    while (at != std::string::npos && at + 1 < text.size()) {
        const size_t start = at + 1;
        at = text.find('\n', start);
        const std::string line = text.substr(start, at == std::string::npos ? std::string::npos : at - start);
        const size_t tab = line.find('\t');
        if (tab != std::string::npos) entries.emplace_back(line.substr(0, tab), line.substr(tab + 1));
    }
    auto index = std::make_shared<Index>();
    index->by_key = std::move(entries);  // written in key order
    return index;
}

void write_index_file(const std::string& path, const Index& index, int64_t fetched) {
    std::string out = std::to_string((long long)fetched);
    for (const auto& [key, name] : index.by_key) out += "\n" + key + "\t" + name;
    lib::make_dirs(lib::parent_dir(path));
    lib::write_file_atomic(path, out);
}

IndexPtr fetch_index(const std::string& repo, const std::string& folder, bool& answered) {
    // The repository's top folder names each picture folder's tree; that tree
    // lists its files (about 10,000 names, 2 MB).
    const std::string api = "https://api.github.com/repos/libretro-thumbnails/" + repo + "/git/trees/";
    bool ok = false;
    const std::string top_text = get_text(api + "master", ok);
    const lib::Json top = ok ? lib::Json::parse(top_text) : lib::Json();
    std::string sha;
    for (const auto& entry : top["tree"].items())
        if (entry["path"].str() == folder) sha = entry["sha"].str();
    // An answer that has the folder's listing (or says there is no such
    // folder) is kept even when it holds no pictures: the PS3 repository's
    // Named_Titles is empty, and asking again on every title would soon use
    // up GitHub's 60 requests an hour.
    answered = top["tree"].is_array();
    if (sha.empty()) return index_of_names({});
    const std::string listing = get_text(api + sha, ok);
    answered = ok && listing.find("\"tree\"") != std::string::npos;
    return index_of_names(png_names(listing));
}

// The index of one folder: in memory, else its file (fetched again after 30
// days), else from GitHub.
IndexPtr libretro_index(const std::string& repo, const std::string& folder) {
    std::lock_guard<std::mutex> lock(g_index_lock);
    const std::string id = repo + "-" + folder;
    for (auto it = g_indexes.begin(); it != g_indexes.end(); ++it)
        if (it->first == id) {
            g_indexes.splice(g_indexes.begin(), g_indexes, it);
            return it->second;
        }
    const std::string dir = lib::join_path(platform::data_root(), "OpenMedia");
    const std::string path = lib::join_path(dir, id + ".idx");
    int64_t fetched = 0;
    IndexPtr index = read_index_file(path, fetched);
    if (!index) {
        // An earlier build's list of names: converted once.
        std::string text;
        if (lib::read_file(lib::join_path(dir, id + ".txt"), text, 16 * 1024 * 1024)) {
            std::vector<std::string> names = lib::split(text, '\n');
            fetched = names.empty() ? 0 : atoll(names[0].c_str());
            if (!names.empty()) names.erase(names.begin());
            index = index_of_names(names);
            write_index_file(path, *index, fetched);
            lib::remove_file(lib::join_path(dir, id + ".txt"));
        }
    }
    if (!index || time(nullptr) - fetched >= kIndexMaxAge) {
        bool answered = false;
        IndexPtr fresh = fetch_index(repo, folder, answered);
        if (answered) {
            index = fresh;
            write_index_file(path, *index, (int64_t)time(nullptr));
        } else if (!index) {
            index = index_of_names({});  // no answer and nothing old: none for now (not kept)
            return index;
        }
    }
    g_indexes.emplace_front(id, index);
    if (g_indexes.size() > kIndexesKept) g_indexes.pop_back();
    return index;
}

std::string libretro_url(const std::string& repo, const std::string& folder, const std::string& name) {
    return "https://raw.githubusercontent.com/libretro-thumbnails/" + repo + "/master/" + folder + "/" + lib::url_encode(name + ".png");
}

// The best of the names with the title's key: its region, not a demo or
// prototype, the plain release.
std::string best_match(const Item& item, const Index& index) {
    const std::string wanted = key_of(game_metadata_query(item.name));
    if (wanted.empty()) return "";
    const std::string region = region_label(item.region);
    const char* tag = region == "USA" ? "(USA" : region == "EUR" ? "(Europe" : region == "JAP" ? "(Japan" : region == "ASIA" ? "(Asia" : "";
    const auto range = std::equal_range(index.by_key.begin(), index.by_key.end(), std::make_pair(wanted, std::string()),
        [](const std::pair<std::string, std::string>& a, const std::pair<std::string, std::string>& b) { return a.first < b.first; });
    std::string best;
    int best_score = -1;
    for (auto it = range.first; it != range.second; ++it) {
        const std::string& name = it->second;
        int score = 0;
        if (*tag && name.find(tag) != std::string::npos) score += 4;
        bool special = false;
        for (const char* s : {"(Demo", "(Beta", "(Proto", "(Sample", "(Kiosk", "(Taikenban"})
            if (name.find(s) != std::string::npos) special = true;
        if (!special) score += 2;
        if (std::count(name.begin(), name.end(), '(') <= 1) score += 1;  // the plain release
        if (score > best_score || (score == best_score && name < best)) { best_score = score; best = name; }
    }
    return best;
}

}  // namespace

std::string libretro_match(const Item& item, const std::vector<std::string>& names) {
    return best_match(item, *index_of_names(names));
}

std::string libretro_boxart(const Item& item) {
    const char* repo = libretro_repo(item);
    if (!repo) return "";
    const std::string name = best_match(item, *libretro_index(repo, "Named_Boxarts"));
    return name.empty() ? "" : libretro_url(repo, "Named_Boxarts", name);
}

lib::Json open_media(const Item& item) {
    if (const char* repo = libretro_repo(item)) {
        auto shots = lib::Json::array();
        std::string found;
        for (const char* folder : {"Named_Snaps", "Named_Titles"}) {
            const std::string name = best_match(item, *libretro_index(repo, folder));
            if (name.empty()) continue;
            shots.push(lib::Json(libretro_url(repo, folder, name)));
            found = name;
        }
        if (!shots.items().empty()) {
            auto fields = lib::Json::object();
            fields.set("screenshots", shots);
            fields.set("metadata_source", std::string("https://github.com/libretro-thumbnails/") + repo);
            LOG("open media: %s: libretro-thumbnails \"%s\"", item.title_id.c_str(), found.c_str());
            return fields;
        }
    }
    // Nothing else: an open source's picture found any other way is too often
    // not the game's own (a logo, a photo, another edition), and a wrong
    // picture is worse than none.
    return lib::Json::object();
}

}  // namespace store
