// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
// This file is part of FPKGi+. Additional terms under GPLv3 section 7
// and third-party notices: see the NOTICE file.

#include "store/catalog.h"
#include "store/metadata.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <algorithm>

#include "core/fs.h"
#include "core/usb_ext.h"
#include "core/log.h"
#include "core/text.h"
#include "net/http.h"
#include "platform/platform.h"

namespace store {

namespace {

struct CategoryInfo {
    const char* name;
    const char* file;
    const char* key;
    const char* pkgi;  // PKGi-PS3's database for it, if it has one
};
const CategoryInfo kCategories[] = {
    {"PS1", "PS1.json", "ps1", nullptr},
    {"PS2", "PS2.json", "ps2", nullptr},
    {"PSP", "PSP.json", "psp", nullptr},
    {"PS5", "PS5.json", "ps5", nullptr},
    {"Games", "GAMES.json", "games", "pkgi_games.txt"},
    {"Apps", "APPS.json", "apps", nullptr},
    {"Updates", "UPDATES.json", "updates", nullptr},
    {"DLC", "DLC.json", "dlc", "pkgi_dlcs.txt"},
    {"Demos", "DEMOS.json", "demos", "pkgi_demos.txt"},
    {"Homebrew", "HOMEBREW.json", "homebrew", nullptr},
    {"Emulators", "EMULATORS.json", "emulators", nullptr},
    {"Themes", "THEMES.json", "themes", "pkgi_themes.txt"},
    {"Avatars", "AVATARS.json", "avatars", "pkgi_avatars.txt"},
};
static_assert(sizeof kCategories / sizeof kCategories[0] == (size_t)Category::Count, "one entry per category");
// config.json writes some of these keys in capitals ("PS1", "DLC").
const char* kConfigSpelling[] = {"PS1", "PS2", "PSP", "PS5", "games", "apps", "updates", "DLC", "demos",
                                 "homebrew", "emulators", "themes", "avatars"};

std::shared_ptr<Catalog> g_catalog = std::make_shared<Catalog>();

int b64_value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}

std::string base64_decode(const std::string& s) {
    std::string out;
    int bits = 0, value = 0;
    for (char c : s) {
        if (c == '=') break;
        const int v = b64_value(c);
        if (v < 0) return "";
        value = (value << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back((char)((value >> bits) & 0xFF));
        }
    }
    return out;
}

bool is_url(const std::string& s) {
    return lib::starts_with(lib::lower(s.substr(0, 8)), "http://") || lib::starts_with(lib::lower(s.substr(0, 8)), "https://");
}

// FPKGi ships one dummy entry per category pointing at a made-up host
// ("https://www.web.site/ps1-classic.pkg", an "example.com" URL and the like),
// with an invented multi-GB size. They are examples, not content: skip them so
// their categories do not turn into tabs full of junk.
bool is_placeholder(const std::string& url) {
    static const char* hosts[] = {"web.site",     "example.com", "example.org", "example.net",
                                  "your-website", "yourwebsite", "directlinkto", "www.site"};
    const std::string u = lib::lower(url);
    for (const char* h : hosts)
        if (lib::icontains(u, std::string("//") + h) || lib::icontains(u, std::string(".") + h)) return true;
    return false;
}

// FPKGi accepts keys written as Base64 of the URL; and it escapes spaces and
// non-ASCII characters that the JSON's author left as they are.
std::string proper_url(std::string url) {
    url = lib::trim(url);
    if (!url.empty() && !is_url(url) && url[0] != '/') {
        const std::string decoded = base64_decode(url);
        if (is_url(decoded)) url = decoded;
    }
    if (!is_url(url)) return url;  // a local file path stays as it is
    std::string out;
    for (size_t i = 0; i < url.size(); ++i) {
        const unsigned char c = (unsigned char)url[i];
        if (c == ' ') out += "%20";
        else if (c >= 0x80 || c < 0x20 || c == '"' || c == '<' || c == '>' || c == '\\' || c == '^' || c == '`' ||
                 c == '{' || c == '|' || c == '}') {
            char hex[4];
            snprintf(hex, sizeof hex, "%%%02X", c);
            out += hex;
        } else {
            out += (char)c;
        }
    }
    return out;
}

uint64_t parse_size(const lib::Json& v) {
    if (v.type() == lib::Json::Type::Number) return v.num() > 0 ? (uint64_t)v.num() : 0;
    std::string s = lib::lower(lib::trim(v.str()));
    if (s.empty()) return 0;
    double n = strtod(s.c_str(), nullptr);
    if (n <= 0) return 0;
    if (lib::ends_with(s, "gb")) n *= 1024.0 * 1024 * 1024;
    else if (lib::ends_with(s, "mb")) n *= 1024.0 * 1024;
    else if (lib::ends_with(s, "kb")) n *= 1024.0;
    return (uint64_t)n;
}

std::string text_of(const lib::Json& v) {
    if (v.is_array()) {
        std::string out;
        for (const auto& entry : v.items()) {
            const std::string s = text_of(entry);
            if (!s.empty()) { if (!out.empty()) out += ", "; out += s; }
        }
        return out;
    }
    if (v.type() == lib::Json::Type::Number) {
        char buf[32];
        snprintf(buf, sizeof buf, "%g", v.num());
        return buf;
    }
    return lib::trim(v.str());
}

}  // namespace

std::string game_date(const std::string& value) {
    const std::string s = lib::trim(value);
    if (s.size() != 4 && s.size() != 7 && s.size() != 10) return "";
    for (size_t i = 0; i < s.size(); ++i) {
        if (i == 4 || i == 7) { if (s[i] != '-') return ""; }
        else if (s[i] < '0' || s[i] > '9') return "";
    }
    const int year = atoi(s.c_str());
    if (year < 1970 || year > 2199) return "";
    if (s.size() == 4) return s;
    const int month = atoi(s.c_str() + 5);
    const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12) return "";
    if (s.size() == 7) return s;
    const int day = atoi(s.c_str() + 8);
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    if (day < 1 || day > days[month - 1] + (month == 2 && leap ? 1 : 0)) return "";
    return s;
}

void apply_metadata(Item& item, const lib::Json& v) {
    if (v.has("homebrew_category")) {
        item.homebrew_category = "Other";
        for (const auto& group : homebrew_categories())
            if (group != "All" && lib::iequals(group, v["homebrew_category"].str())) item.homebrew_category = group;
    }
    if (v.has("release_date")) {
        item.release_date = game_date(text_of(v["release_date"]));
        item.release_date_scope = text_of(v["release_date_scope"]);
    }
    if (v.has("metadata_source")) item.metadata_source = text_of(v["metadata_source"]);
    if (v.has("description")) item.description = lib::to_utf8(text_of(v["description"]));
    if (v.has("developer")) item.developer = text_of(v["developer"]);
    if (v.has("publisher")) item.publisher = text_of(v["publisher"]);
    if (v.has("genres")) item.genres = text_of(v["genres"]);
    if (v.has("players")) item.players = text_of(v["players"]);
    if (v.has("languages")) item.languages = text_of(v["languages"]);
    if (v.has("rating")) item.rating = text_of(v["rating"]);
    const auto pictures = [](const lib::Json& list, std::vector<std::string>& out) {
        out.clear();
        for (const auto& entry : list.items()) {
            const std::string ref = entry.str();
            if (lib::starts_with(ref, "https://") || lib::starts_with(ref, "http://") || lib::starts_with(ref, "pkg:"))
                out.push_back(ref);
        }
    };
    if (v.has("screenshots")) pictures(v["screenshots"], item.screenshots);
    if (v.has("artwork")) pictures(v["artwork"], item.artwork);
    if (v.has("checked")) item.metadata_checked = v["checked"].boolean();
}

std::string metadata_key(const Item& item) { return item.content_id.empty() ? item.title_id : item.content_id; }

bool is_unlock_key(const Item& item) {
    if (item.category != Category::DLC) return false;
    const std::string name = lib::lower(item.name);
    // Character unlocks are add-ons, even where the name says "Unlock Key".
    if (name.find("character") != std::string::npos) return false;
    for (const char* phrase : {"unlock key", "unlock license", "unlock licence", "full game unlock", "full version unlock",
                               "trial unlock", "unlock exdata", "exdata unlock", "unlock edat", "full game exdata",
                               "\xE8\xA7\xA3\xE9\x99\xA4\xE3\x82\xAD\xE3\x83\xBC"})  // 解除キー, "unlock key"
        if (name.find(phrase) != std::string::npos) return true;
    return false;
}

bool licence_supplied(const Item& item) {
    if (!lib::trim(item.rap_url).empty()) return true;
    const std::string rap = lib::trim(item.rap);
    if (rap.size() != 32) return false;
    for (char ch : rap)
        if (!isxdigit((unsigned char)ch)) return false;
    return true;
}

std::vector<Item> unlock_keys_for(const Item& game) {
    std::vector<Item> out;
    const bool game_like = game.category == Category::Games || game.category == Category::Demos || game.category == Category::PS1 ||
                           game.category == Category::PS2 || game.category == Category::PSP;
    const auto cat = catalog();
    if (!game_like || game.title_id.empty() || licence_supplied(game) || !cat || !cat->loaded()) return out;
    // A key whose own row has no licence either unlocks nothing (16 of 239 in
    // the PKGi DLC list, 2026-11-29): not fetched.
    for (const Item& it : cat->items(Category::DLC))
        if (it.title_id == game.title_id && it.url != game.url && !it.url.empty() && is_unlock_key(it) && licence_supplied(it))
            out.push_back(it);
    return out;
}

const char* category_name(Category c) {
#ifdef LIB_PS3
    if (c == Category::Games) return "PS3";  // its own games, beside the PS2 / PS1 / PSP tabs
#endif
    return kCategories[(int)c].name;
}

#ifdef LIB_PS3
// Which classic platform a PS3 games-list entry is, from PKGi / NoPayStation's
// naming: the name's tag ("(PSX)", "(PS2 Classic)", "(Minis)"), else the title
// ID's fourth letter (NPUJ / NPJI: PS1 classics; NPED / NPUC: PS2 classics;
// NPUZ: minis). Games for anything else: PS3 titles.
// "demo" / "trial" as a whole word ("Infamous demo", "(DEMO)", "Trial Version"),
// not inside one (Gundemonium, Explodemon!, The Trials of Topoq), and not
// "(Trial to Full)": those are full games unlocked with a licence.
static bool is_demo_name(const std::string& name) {
    const std::string n = lib::lower(name);
    if (n.find("trial to full") != std::string::npos) return false;
    if (n.find("\xE4\xBD\x93\xE9\xA8\x93\xE7\x89\x88") != std::string::npos) return true;  // 体験版, "trial version"
    auto word = [&](const char* w) {
        const size_t len = strlen(w);
        for (size_t at = n.find(w); at != std::string::npos; at = n.find(w, at + 1)) {
            const bool start = at == 0 || !isalnum((unsigned char)n[at - 1]);
            const bool end = at + len >= n.size() || !isalpha((unsigned char)n[at + len]);
            if (start && end) return true;
        }
        return false;
    };
    return word("demo") || word("trial");
}

static Category classic_platform(const Item& item) {
    const std::string& n = item.name;
    if (is_demo_name(n)) return Category::Demos;
    if (lib::icontains(n, "(PSX)") || lib::icontains(n, "(PS1") || lib::icontains(n, "(PSone")) return Category::PS1;
    if (lib::icontains(n, "(PS2")) return Category::PS2;
    if (lib::icontains(n, "(Minis)") || lib::icontains(n, "(PSP)") || lib::icontains(n, "PS3/PSP)")) return Category::PSP;
    if (item.title_id.size() == 9 && lib::starts_with(item.title_id, "NP")) {
        const char kind = item.title_id[3];
        if (kind == 'J' || kind == 'I') return Category::PS1;
        if (kind == 'D' || kind == 'C') return Category::PS2;
        if (kind == 'Z') return Category::PSP;
    }
    return Category::Games;
}
#endif
const char* category_file(Category c) { return kCategories[(int)c].file; }
const char* category_config_key(Category c) { return kCategories[(int)c].key; }
const char* category_pkgi_file(Category c) { return kCategories[(int)c].pkgi; }

const std::vector<std::string>& homebrew_categories() {
    static const std::vector<std::string> groups{"All", "Utilities", "Media", "Emulators", "Games", "Other"};
    return groups;
}

std::string region_label(const std::string& region) {
    const std::string r = lib::lower(lib::trim(region));
    if (r == "usa" || r == "us") return "USA";
    if (r == "eur" || r == "eu" || r == "europe") return "EUR";
    if (r == "jap" || r == "jp" || r == "japan") return "JAP";
    if (r == "asia" || r == "as") return "ASIA";
    if (r == "all") return "ALL";
    return "???";
}

bool region_shown(const Config& config, const std::string& region) {
    // Items already hold a label ("USA"): only other spellings are converted.
    const bool label = region == "USA" || region == "EUR" || region == "JAP" || region == "ASIA" ||
                       region == "ALL" || region == "???";
    std::string converted;
    const std::string& r = label ? region : (converted = region_label(region));
    auto has = [&](const char* name) {
        return std::find(config.regions.begin(), config.regions.end(), std::string(name)) != config.regions.end();
    };
    if (r == "USA") return has("USA");
    if (r == "EUR") return has("Europe");
    if (r == "JAP") return has("Japan");
    if (r == "ASIA") return has("Asia");
    return true;  // ALL and unknown regions are always shown, as in FPKGi
}

// PKGi-PS3's databases (pkgi_games.txt and the like, as NoPayStation serves
// them): one title per line, tab-separated, normally with a header line.
// Columns are found by their header names; without a header PKGi's default
// order is assumed:
//   Title ID, Region, Name, PKG direct link, RAP, Content ID,
//   Last Modification Date, Download .RAP file, File Size, SHA256
// Rows with no usable link ("MISSING") or size are skipped. The RAP columns
// are not used: FPKGi+ downloads packages and never writes licence files.
// Some names are quoted CSV-style: "Flower® Japan ""Flowery"" Trophy Avatar",
// """Der Hobbit"" Dynamisches Design (EU)".
static std::string unquote_csv(std::string s) {
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
        s = s.substr(1, s.size() - 2);
        for (size_t q = s.find("\"\""); q != std::string::npos; q = s.find("\"\"", q + 1)) s.erase(q, 1);
    }
    return s;
}

static bool looks_like_pkgi(const std::string& body) {
    const size_t start = body.find_first_not_of(" \t\r\n");
    if (start == std::string::npos || body[start] == '{') return false;
    const std::string first = body.substr(start, body.find('\n', start) - start);
    return first.find('\t') != std::string::npos;
}

// Fast enough for the PS3's PPU: each line is read in place (string_view),
// only the six fields used become strings, and rows that will be skipped
// (no link, no size) allocate nothing.
static bool parse_pkgi(const std::string& body, Category c, std::vector<Item>& out, std::string& problem) {
    using sv = std::string_view;
    auto trim_sv = [](sv s) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\r')) s.remove_prefix(1);
        while (!s.empty() && (s.back() == ' ' || s.back() == '\r')) s.remove_suffix(1);
        return s;
    };
    constexpr int kMaxColumns = 16;
    int col_id = 0, col_region = 1, col_name = 2, col_url = 3, col_rap = 4, col_content = 5, col_date = 6, col_rap_url = 7, col_size = 8;
    // One title per line: room for all of them up front.
    out.reserve(out.size() + (size_t)std::count(body.begin(), body.end(), '\n') + 1);
    size_t skipped = 0, at = 0;
    bool first = true;
    sv fields[kMaxColumns];
    while (at < body.size()) {
        size_t end = body.find('\n', at);
        if (end == std::string::npos) end = body.size();
        const sv line = trim_sv(sv(body).substr(at, end - at));
        at = end + 1;
        if (line.empty()) continue;
        int count = 0;
        for (size_t start = 0; count < kMaxColumns;) {
            const size_t tab = line.find('\t', start);
            fields[count++] = trim_sv(line.substr(start, tab == sv::npos ? sv::npos : tab - start));
            if (tab == sv::npos) break;
            start = tab + 1;
        }
        if (first) {
            first = false;
            if (lib::iequals(fields[0], "Title ID")) {
                col_rap = col_content = col_date = col_rap_url = -1;
                for (int i = 0; i < count; ++i) {
                    const std::string h = lib::lower(fields[i]);
                    if (h == "title id") col_id = i;
                    else if (h == "region") col_region = i;
                    else if (h == "name") col_name = i;
                    else if (h == "pkg direct link" || h == "url") col_url = i;
                    else if (h == "content id") col_content = i;
                    else if (h == "rap") col_rap = i;
                    else if (h == "download .rap file" || h == "rap url") col_rap_url = i;
                    else if (h == "last modification date") col_date = i;
                    else if (h == "file size" || h == "size") col_size = i;
                }
                continue;
            }
        }
        auto field = [&](int i) { return i >= 0 && i < count ? fields[i] : sv(); };
        const sv url = field(col_url), id = field(col_id), name = field(col_name), size = field(col_size);
        uint64_t bytes = 0;
        for (char ch : size) {
            if (ch < '0' || ch > '9') { bytes = 0; break; }
            bytes = bytes * 10 + (uint64_t)(ch - '0');
        }
        if (id.empty() || name.empty() || bytes == 0 ||
            !(lib::starts_with(url, "http://") || lib::starts_with(url, "https://"))) {
            ++skipped;
            continue;
        }
        out.emplace_back();
        Item& item = out.back();
        item.url.assign(url);
        item.title_id.assign(id);
        item.name = lib::collapse_space(lib::to_utf8(unquote_csv(std::string(name))));
        item.name_key = lib::lower(item.name);
        item.size = bytes;
        item.region = region_label(std::string(field(col_region)));
        if (field(col_content).size() == 36) item.content_id.assign(field(col_content));
        item.rap.assign(field(col_rap));
        const std::string rap_url(field(col_rap_url));
        if (lib::starts_with(rap_url, "https://") || lib::starts_with(rap_url, "http://")) item.rap_url = rap_url;
        // "2017-08-28 21:25:16": the list's date, shown as the catalogue date.
        item.release.assign(field(col_date).substr(0, 10));
        item.category = c;
    }
    if (skipped) problem = std::to_string(skipped) + " entries without a download link or size were skipped";
    return true;
}

// PKGi-PS3's own database format (its dbformat.txt default), as served by
// jy95/pkgi-ps3-nopaystation and read by PKGi-PS3: one title per line,
// semicolon-separated, no header:
//   contentid;type;name;description;rap;url;size;checksum;date;region
// The title ID is inside the content ID ("EP0002-NPEB00113_00-..."). Rows
// without a link ("MISSING") or size are skipped.
static bool looks_like_pkgi_db(const std::string& body) {
    const size_t start = body.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return false;
    const std::string first = body.substr(start, body.find('\n', start) - start);
    // "XX0000-XXXX00000_00-...;" : a content ID, then a semicolon.
    return first.size() > 37 && first[6] == '-' && first[16] == '_' && first[19] == '-' && first[36] == ';';
}

static bool parse_pkgi_db(const std::string& body, Category c, std::vector<Item>& out, std::string& problem) {
    using sv = std::string_view;
    auto trim_sv = [](sv s) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\r' || s.front() == '\t')) s.remove_prefix(1);
        while (!s.empty() && (s.back() == ' ' || s.back() == '\r' || s.back() == '\t')) s.remove_suffix(1);
        return s;
    };
    constexpr int kColumns = 10;  // contentid type name description rap url size checksum date region
    out.reserve(out.size() + (size_t)std::count(body.begin(), body.end(), '\n') + 1);
    size_t skipped = 0, at = 0;
    sv f[kColumns];
    while (at < body.size()) {
        size_t end = body.find('\n', at);
        if (end == std::string::npos) end = body.size();
        const sv line = trim_sv(sv(body).substr(at, end - at));
        at = end + 1;
        if (line.empty() || line.front() == ';' || line.front() == '#') continue;
        int count = 0;
        for (size_t start = 0; count < kColumns;) {
            // A quoted field ("Steins;Gate ...") may hold semicolons; "" is a quote.
            size_t from = start;
            if (start < line.size() && line[start] == '"') {
                for (from = start + 1; from < line.size(); ++from) {
                    if (line[from] != '"') continue;
                    if (from + 1 < line.size() && line[from + 1] == '"') { ++from; continue; }
                    break;
                }
            }
            const size_t semi = line.find(';', from);
            f[count++] = trim_sv(line.substr(start, semi == sv::npos ? sv::npos : semi - start));
            if (semi == sv::npos) break;
            start = semi + 1;
        }
        for (int i = count; i < kColumns; ++i) f[i] = sv();
        const sv content_id = f[0], name = f[2], url = f[5], size = f[6];
        uint64_t bytes = 0;
        for (char ch : size) {
            if (ch < '0' || ch > '9') { bytes = 0; break; }
            bytes = bytes * 10 + (uint64_t)(ch - '0');
        }
        if (content_id.size() < 16 || name.empty() || bytes == 0 ||
            !(lib::starts_with(url, "http://") || lib::starts_with(url, "https://"))) {
            ++skipped;
            continue;
        }
        out.emplace_back();
        Item& item = out.back();
        item.url.assign(url);
        item.title_id.assign(content_id.substr(7, 9));
        if (content_id.size() == 36) item.content_id.assign(content_id);
        item.rap = unquote_csv(std::string(f[4]));
        item.name = lib::collapse_space(lib::to_utf8(unquote_csv(std::string(name))));
        item.name_key = lib::lower(item.name);
        item.size = bytes;
        std::string region(f[9]);
        if (region.empty()) {
            // From the content ID's prefix when the row has no region.
            const sv prefix = content_id.substr(0, 2);
            region = prefix == "UP" ? "US" : prefix == "EP" ? "EU" : prefix == "JP" ? "JP"
                   : (prefix == "HP" || prefix == "KP") ? "ASIA" : "";
        }
        item.region = region_label(region);
        // "2018-02-17 01:59:45": the list's date, shown as the catalogue date.
        item.release.assign(f[8].substr(0, 10));
        item.category = c;
    }
    if (skipped) problem = std::to_string(skipped) + " entries without a download link or size were skipped";
    return true;
}

bool parse_content(const std::string& text, Category c, std::vector<Item>& out, std::string& problem) {
    bool ok = false;
    // Some files are saved with a byte-order mark.
    const std::string body = lib::starts_with(text, "\xEF\xBB\xBF") ? text.substr(3) : text;
    if (looks_like_pkgi(body)) return parse_pkgi(body, c, out, problem);
    if (looks_like_pkgi_db(body)) return parse_pkgi_db(body, c, out, problem);
    const lib::Json root = lib::Json::parse(body, &ok);
    if (!ok) {
        problem = "not valid JSON";
        return false;
    }
    const lib::Json& data = root["DATA"];
    if (!data.is_object()) {
        problem = "no \"DATA\" object";
        return false;
    }
    size_t skipped = 0;
    for (const auto& [key, v] : data.members()) {
        Item item;
        item.url = proper_url(key);
        item.title_id = lib::trim(v["title_id"].str());
        item.content_id = lib::trim(v["content_id"].str());
        item.rap = lib::trim(v["rap"].str());
        item.rap_url = lib::trim(v["rap_url"].str());
        item.name = lib::collapse_space(lib::to_utf8(v["name"].str()));
        item.name_key = lib::lower(item.name);
        item.size = parse_size(v["size"]);
        // FPKGi drops entries without a title id, name or size; so do we, and
        // FPKGi's own dummy "example" rows as well.
        if (item.url.empty() || item.title_id.empty() || item.name.empty() || item.size == 0 ||
            is_placeholder(item.url)) {
            ++skipped;
            continue;
        }
        item.region = region_label(v["region"].str());
        item.version = text_of(v["version"]);
        item.release = text_of(v["release"]);
        apply_metadata(item, v);
        item.min_fw = text_of(v["min_fw"]);
        item.cover_url = v["cover_url"].is_null() ? "" : proper_url(v["cover_url"].str());
        item.category = c;
        item.ps5 = c == Category::PS5 || lib::starts_with(item.title_id, "PPSA") ||
                   lib::icontains(item.name, "PS5") || lib::icontains(key, "/PS5");
        // github.com/<owner>/<repo>/releases/... -> resolve the latest release.
        {
            const std::string u = item.url;
            size_t gh = u.find("github.com/");
            if (lib::starts_with(u, "https://github.com/") && gh != std::string::npos &&
                (u.find("/releases/latest/download/") != std::string::npos ||
                 (c == Category::Homebrew && u.find("/releases/download/") != std::string::npos))) {
                std::vector<std::string> parts = lib::split(u.substr(gh + 11), '/');
                if (parts.size() >= 2) {
                    item.github_repo = parts[0] + "/" + parts[1];
                    item.github_asset = parts.back();
                }
            }
        }
        out.push_back(std::move(item));
    }
    if (skipped) problem = std::to_string(skipped) + " entries without a title ID, name or size were skipped";
    return true;
}

void Catalog::load_config() {
    config_.download_path = console_download_path();
    config_.download_to_usb = false;
    const std::string path = lib::join_path(platform::data_root(), "config.json");
    std::string text;
    if (!lib::read_file(path, text)) {
        LOG("catalog: no config.json; using standalone defaults");
        config_json_ = lib::Json::object();
        return;
    }
    bool ok = false;
    config_json_ = lib::Json::parse(text, &ok);
    if (!ok || !config_json_.is_object()) {
        problems_.push_back("config.json: not valid JSON, using defaults");
        config_json_ = lib::Json::object();
        return;
    }
    const lib::Json& filtering = config_json_["FILTERING"];
    const lib::Json& prefs = config_json_["PREFERENCES"];
    const lib::Json& dl = prefs["DOWNLOADS"];
    const lib::Json& app = prefs["APPLICATION"];
    config_.direct_download = true;
#ifdef LIB_PS3
    // The PS3 has neither setting (see Settings): Install hands the PKG to the
    // XMB, which installs and removes it. Off whatever an older config says.
    config_.install_after = false;
    config_.cleanup_after_install = false;
#else
    config_.install_after = dl["installAfter"].boolean(false);
    config_.cleanup_after_install = dl["cleanupAfterInstall"].boolean(false);
#endif
    const std::string path_value = lib::trim(dl["downloadPath"].str());
    // The console or a USB drive (one of the platform's USB slots), nothing in between.
    for (const std::string& slot : platform::usb_mount_points())
        if (path_value == slot || path_value == slot + "/") config_.download_path = slot + "/";
    config_.download_to_usb = dl["downloadToUsb"].boolean(config_.download_path != console_download_path());
    if (config_.download_to_usb && config_.download_path == console_download_path()) config_.download_path.clear();
    if (!config_.download_to_usb) config_.download_path = console_download_path();
    config_.populate_via_web = app["populateViaWeb"].boolean(false);
    const std::string sort = lib::lower(filtering["SORT"]["type"].str());
    if (sort == "size" || sort == "region" || sort == "name" || sort == "titleid") config_.sort = sort;
    config_.ascending = filtering["SORT"]["ascending"].boolean(true);
    if (filtering["REGIONS"].is_array()) {
        config_.regions.clear();
        for (const auto& r : filtering["REGIONS"].items()) config_.regions.push_back(r.str());
    }
    const lib::Json& urls = prefs["CONTENT_URLS"];
    for (int i = 0; i < (int)Category::Count; ++i) {
        std::string url = urls[kConfigSpelling[i]].str();
        if (url.empty()) url = urls[kCategories[i].key].str();
        config_.content_urls[i] = url.empty() ? "" : proper_url(url);
    }
    // FPKGi+'s own settings, under a key FPKGi leaves alone.
    const lib::Json& plus = config_json_["FPKGIPLUS"];
    config_.skip_game_update_checks = plus["skipGameUpdateChecks"].boolean(true);
    config_.connections = (int)std::max<int64_t>(1, std::min<int64_t>(8, plus["connections"].integer(4)));
    config_.theme = plus["theme"].str() == "arcade" ? "arcade" : "modern";
    config_.homebrew_category = "All";
    for (const auto& group : homebrew_categories())
        if (group == plus["homebrewCategory"].str()) config_.homebrew_category = group;
#ifdef LIB_PS3
    // PORTING: the PS3 version is not released yet, so every start logs in
    // detail (Settings can still turn it off until the app is closed). Before
    // a public release this goes back to the saved setting, off by default.
    config_.debug_log = true;
#else
    config_.debug_log = plus["debugLog"].boolean(false);
#endif
}

void Catalog::save_config() {
    // Only the values FPKGi+ changes are written; the rest of the file stays.
    lib::Json root = config_json_.is_object() ? config_json_ : lib::Json::object();
    lib::Json filtering = root["FILTERING"].is_object() ? root["FILTERING"] : lib::Json::object();
    lib::Json sort = filtering["SORT"].is_object() ? filtering["SORT"] : lib::Json::object();
    sort.set("type", config_.sort == "titleid" ? std::string("titleID") : config_.sort);
    sort.set("ascending", config_.ascending);
    filtering.set("SORT", sort);
    lib::Json regions = lib::Json::array();
    for (const auto& r : config_.regions) regions.push(r);
    filtering.set("REGIONS", regions);
    root.set("FILTERING", filtering);
    lib::Json prefs = root["PREFERENCES"].is_object() ? root["PREFERENCES"] : lib::Json::object();
    lib::Json dl = prefs["DOWNLOADS"].is_object() ? prefs["DOWNLOADS"] : lib::Json::object();
    dl.set("directDownload", config_.direct_download);
    dl.set("downloadPath", config_.download_path);
    dl.set("downloadToUsb", config_.download_to_usb);
    dl.set("installAfter", config_.install_after);
    dl.set("cleanupAfterInstall", config_.cleanup_after_install);
    prefs.set("DOWNLOADS", dl);
    lib::Json app = prefs["APPLICATION"].is_object() ? prefs["APPLICATION"] : lib::Json::object();
    app.set("populateViaWeb", config_.populate_via_web);
    // FPKGi's menu music stays off.
    app.set("backgroundMusic", false);
    prefs.set("APPLICATION", app);
    lib::Json urls = lib::Json::object();
    for (int i = 0; i < (int)Category::Count; ++i) urls.set(kConfigSpelling[i], config_.content_urls[i]);
    prefs.set("CONTENT_URLS", urls);
    root.set("PREFERENCES", prefs);
    lib::Json plus = root["FPKGIPLUS"].is_object() ? root["FPKGIPLUS"] : lib::Json::object();
    plus.erase("installPath");  // an older build's setting
    plus.set("debugLog", config_.debug_log);
    plus.set("connections", config_.connections);
    plus.set("theme", config_.theme);
    plus.set("homebrewCategory", config_.homebrew_category);
    plus.set("skipGameUpdateChecks", config_.skip_game_update_checks);
    root.set("FPKGIPLUS", plus);
    config_json_ = root;
    const std::string path = lib::join_path(platform::data_root(), "config.json");
    if (!lib::write_file_atomic(path, root.dump(true))) LOG("catalog: could not save %s", path.c_str());
}

void Catalog::load_category(Category c) {
    // FPKGi's format has a PS5 list; a PS4 cannot install those packages.
    // The category stays in config.json so FPKGi settings round-trip.
    if (c == Category::PS5) return;
    const std::string dir = lib::join_path(platform::data_root(), "ContentJSONs");
    const std::string file = lib::join_path(dir, category_file(c));
    const std::string web_copy = file.substr(0, file.size() - 5) + ".web.json";
    std::string text, problem;
    const std::string& url = config_.content_urls[(int)c];
    bool from_web = false;
    if (config_.populate_via_web && !url.empty()) {
        lib::HttpRequest request;
        request.url = url;
        request.max_bytes = 64ull * 1024 * 1024;
        request.timeout_seconds = 20;
        const lib::HttpResponse response = lib::http_request(request);
        if (response.ok()) {
            text = response.body;
            from_web = true;
            lib::write_file_atomic(web_copy, text);
        } else {
            problems_.push_back(std::string(category_name(c)) + ": " + lib::describe_failure(response));
            lib::read_file(web_copy, text);  // the last copy, if there is one
        }
    }
    // The name of what was read, for messages.
    std::string source = from_web ? url : std::string(category_file(c));
    if (text.empty() && !lib::read_file(file, text)) {
        const char* pkgi = category_pkgi_file(c);
        if (pkgi && lib::read_file(lib::join_path(dir, pkgi), text, 64ull << 20)) {
            // Without GAMES.json (and the like): PKGi-PS3's database by its own name.
            source = pkgi;
        }
#ifndef LIB_PS3
        // (Not on the PS3: the built-in list is PS4 homebrew. An older PS3
        // package installed it, and reinstalling does not remove the file.)
        else if (c == Category::Homebrew &&
                 lib::read_file(lib::join_path(platform::assets_root(), "homebrew-list.json"), text)) {
            // Homebrew falls back to the open-source list that ships with the app.
            source = "the built-in homebrew list";
            LOG("catalog: using the built-in homebrew list");
        }
#endif
        else {
            return;  // no file: an empty category
        }
    }
    std::vector<Item>& out = items_[(int)c];
    const uint64_t parse_started = platform::now_ms();
    if (!parse_content(text, c, out, problem)) {
        problems_.push_back(source + ": " + problem);
        return;
    }
    if (!problem.empty()) LOG("catalog: %s: %s", source.c_str(), problem.c_str());
    LOG("catalog: %s: %zu titles%s (%zu KB, read in %llu ms)", category_name(c), out.size(),
        from_web ? " from the web" : "", text.size() / 1024,
        (unsigned long long)(platform::now_ms() - parse_started));
}

void Catalog::resolve_latest_releases() {
    // The last answers, so a version still shows when the API is unreachable or
    // rate-limited (unauthenticated GitHub allows 60 requests an hour).
    const std::string cache_path = lib::join_path(platform::data_root(), "FPKGIPLUS-releases.json");
    std::string cache_text;
    lib::read_file(cache_path, cache_text);
    bool ok = false;
    lib::Json cache = lib::Json::parse(cache_text, &ok);
    if (!ok || !cache.is_object()) cache = lib::Json::object();

    std::vector<std::string> repos;
    for (const auto& cat : items_)
        for (const auto& it : cat)
            if (!it.github_repo.empty() &&
                std::find(repos.begin(), repos.end(), it.github_repo) == repos.end())
                repos.push_back(it.github_repo);

    const int64_t now = (int64_t)time(nullptr);
    const int64_t kTtl = 6 * 3600;  // re-check a repo at most every six hours
    for (const std::string& repo : repos) {
        const int64_t checked = (int64_t)cache[repo]["checked"].integer(0);
        if (now > 0 && checked > 0 && now - checked < kTtl && cache[repo].has("published_at")) continue;
        lib::HttpRequest request;
        request.url = "https://api.github.com/repos/" + repo + "/releases/latest";
        request.timeout_seconds = 8;
        request.max_bytes = 2 * 1024 * 1024;
        const lib::HttpResponse r = lib::http_request(request);
        if (r.ok()) {
            bool parsed = false;
            lib::Json rel = lib::Json::parse(r.body, &parsed);
            if (parsed && rel.is_object()) {
                lib::Json entry = lib::Json::object();
                std::string tag = rel["tag_name"].str();
                if (!tag.empty() && (tag[0] == 'v' || tag[0] == 'V')) tag = tag.substr(1);
                entry.set("version", tag);
                // GitHub's publication date belongs to the release; the
                // creation/update timestamps can refer to unrelated edits.
                entry.set("published_at", rel["published_at"].str());
                lib::Json sizes = lib::Json::object();
                lib::Json urls = lib::Json::object();
                for (const auto& a : rel["assets"].items()) {
                    sizes.set(a["name"].str(), (double)a["size"].integer(0));
                    urls.set(a["name"].str(), a["browser_download_url"].str());
                }
                entry.set("assets", sizes);
                entry.set("urls", urls);
                entry.set("checked", (double)now);
                cache.set(repo, entry);
            }
        } else {
            LOG("catalog: latest release for %s: %s", repo.c_str(), lib::describe_failure(r).c_str());
        }
    }
    lib::write_file_atomic(cache_path, cache.dump(true));

    // Apply what we have (fresh or cached) to every GitHub-backed item.
    for (auto& cat : items_)
        for (auto& it : cat) {
            if (it.github_repo.empty()) continue;
            const lib::Json& entry = cache[it.github_repo];
            if (it.category == Category::Homebrew)
                it.latest_release_date = game_date(entry["published_at"].str().substr(0, 10));
            // A pinned package keeps its own version and download URL while
            // its explicitly labelled latest-release date is shown separately.
            if (it.url.find("/releases/latest/download/") == std::string::npos) continue;
            const std::string url = entry["urls"][it.github_asset].str();
            if (url.empty()) continue;  // never relabel a pinned or unavailable asset
            it.url = proper_url(url);
            const std::string v = entry["version"].str();
            if (!v.empty()) it.version = v;
            const uint64_t size = (uint64_t)entry["assets"][it.github_asset].integer(0);
            if (size > 0) it.size = size;
        }
}

std::string console_download_path() {
#if defined(LIB_HOST)
    return lib::join_path(platform::data_root(), "Downloads/");
#elif defined(LIB_PS3)
    // Where the XMB's Package Manager > Install Package Files looks.
    return "/dev_hdd0/packages/";
#else
    return "/data/pkg/";
#endif
}

std::vector<std::string> connected_usb_drives() {
    std::vector<std::string> drives;
    for (const auto& slot : platform::usb_mount_points()) {
        std::vector<lib::DirEntry> entries;
        // Like Librarian: unused PS4 mount slots also exist, so an
        // openable directory alone does not identify a connected drive.
        // An NTFS/exFAT drive FPKGi+ mounted is there even when empty.
        if (lib::usb_ext::handles(slot) || (lib::list_dir(slot, entries, false) && !entries.empty()))
            drives.push_back(lib::ends_with(slot, "/") ? slot : slot + "/");
    }
    return drives;
}

bool resolve_download_destination(Config& config, const std::vector<std::string>& drives) {
    if (!config.download_to_usb) {
        config.download_path = console_download_path();
        return true;
    }
    if (drives.size() == 1) {
        config.download_path = drives.front();
        return true;
    }
    if (!drives.empty() && std::find(drives.begin(), drives.end(), config.download_path) != drives.end()) return true;
    config.download_path.clear();
    return false;
}

void Catalog::load() {
    load_config();
    if (config_.download_to_usb) resolve_download_destination(config_, connected_usb_drives());
#ifndef LIB_HOST
    {
        // Downloads used to be kept in the app's own folder and moved when they
        // finished: what is still there (partial files too) moves once to
        // where downloads are saved now. Same disk: each is an instant rename.
        const std::string old_dir = lib::join_path(platform::data_root(), "Downloads");
        std::vector<lib::DirEntry> left;
        if (lib::list_dir(old_dir, left, false)) {
            lib::make_dirs(console_download_path());
            for (const auto& e : left) {
                if (e.is_dir) continue;
                const std::string to = console_download_path() + e.name;
                if (!lib::file_exists(to) && lib::rename_file(lib::join_path(old_dir, e.name), to))
                    LOG("downloads: moved %s to %s", e.name.c_str(), console_download_path().c_str());
            }
        }
    }
#endif
#ifdef LIB_PS3
    // One-time import from PKGi-PS3 (NP00PKGI3): its databases are copied into
    // ContentJSONs under their own names, and the list addresses in its
    // config.txt ("url_games http://...") fill empty Content sources. Those are
    // only fetched once Populate via web is turned on. PKGi itself is never
    // modified.
    const std::string marker = lib::join_path(platform::data_root(), "pkgi-imported");
    if (!lib::file_exists(marker)) {
        const std::string pkgi = "/dev_hdd0/game/NP00PKGI3/USRDIR";
        const std::string dest = lib::join_path(platform::data_root(), "ContentJSONs");
        lib::make_dirs(dest);
        std::string pkgi_config;
        lib::read_file(lib::join_path(pkgi, "config.txt"), pkgi_config, 64 * 1024);
        const std::vector<std::string> config_lines = lib::split(pkgi_config, '\n');
        bool urls_changed = false;
        int copied = 0;
        for (int i = 0; i < (int)Category::Count; ++i) {
            const char* name = category_pkgi_file((Category)i);
            if (!name) continue;
            const std::string target = lib::join_path(dest, name);
            std::string body;
            if (!lib::file_exists(target) && lib::read_file(lib::join_path(pkgi, name), body, 64ull << 20) &&
                lib::write_file_atomic(target, body))
                ++copied;
            // "pkgi_dlcs.txt" -> "url_dlcs"
            const std::string key = "url_" + std::string(name).substr(5, std::string(name).size() - 9);
            for (const std::string& raw : config_lines) {
                const std::string line = lib::trim(raw);
                if (!lib::starts_with(line, key + " ") && !lib::starts_with(line, key + "\t")) continue;
                const std::string url = lib::trim(line.substr(key.size()));
                if (config_.content_urls[i].empty() &&
                    (lib::starts_with(url, "http://") || lib::starts_with(url, "https://"))) {
                    config_.content_urls[i] = url;
                    urls_changed = true;
                }
            }
        }
        if (urls_changed) save_config();
        LOG("catalog: PKGi import: %d databases copied%s", copied, urls_changed ? ", list addresses added" : "");
        lib::write_file_atomic(marker, "PKGi-PS3 lists copied once.\n");
    }
#elif !defined(LIB_HOST)
    // One-time content-only migration. Never modify or depend on the old app's config.
    const std::string marker = lib::join_path(platform::data_root(), "content-imported");
    if (!lib::file_exists(marker)) {
        const std::string dest = lib::join_path(platform::data_root(), "ContentJSONs");
        lib::make_dirs(dest);
        for (int i = 0; i < (int)Category::Count; ++i) {
            const std::string target = lib::join_path(dest, category_file((Category)i));
            if (lib::file_exists(target)) continue;
            for (const char* old_root : {"/data/FPKGi/ContentJSONs", "/user/data/FPKGi/ContentJSONs"}) {
                std::string body;
                if (lib::read_file(lib::join_path(old_root, category_file((Category)i)), body) &&
                    lib::write_file_atomic(target, body)) break;
            }
        }
        lib::write_file_atomic(marker, "Content lists copied once; FPKGi is not required.\n");
    }
#endif
    const uint64_t lists_started = platform::now_ms();
    for (int i = 0; i < (int)Category::Count; ++i) load_category((Category)i);
    LOG("catalog: lists read in %llu ms", (unsigned long long)(platform::now_ms() - lists_started));
#ifdef LIB_PS3
    {
        // The PS3 games list mixes PS3 titles with PS1 / PS2 classics and
        // minis: each goes to its own tab.
        std::vector<Item>& games = items_[(int)Category::Games];
        std::vector<Item> kept;
        kept.reserve(games.size());
        size_t moved[(int)Category::Count] = {};
        for (Item& item : games) {
            const Category to = classic_platform(item);
            if (to == Category::Games) {
                kept.push_back(std::move(item));
                continue;
            }
            item.category = to;
            items_[(int)to].push_back(std::move(item));
            ++moved[(int)to];
        }
        games.swap(kept);
        LOG("catalog: games split: %zu PS3, %zu PS2, %zu PS1, %zu PSP, %zu demos", games.size(),
            moved[(int)Category::PS2], moved[(int)Category::PS1], moved[(int)Category::PSP],
            moved[(int)Category::Demos]);
    }
#endif
#ifndef LIB_PS3
    // PS3: not while loading. HTTPS to api.github.com never returned on the
    // console (2026-11-17 log), which left the lists "loading" for ever.
    // PORTING: bring back on a background job once HTTPS to GitHub works.
    resolve_latest_releases();
#endif
    // Project descriptions and maintainer credits ship with the app and work
    // offline. Match both the title ID and project URL to avoid misattribution.
    std::string homebrew_info;
    if (lib::read_file(lib::join_path(platform::assets_root(), "homebrew-metadata.json"), homebrew_info)) {
        bool ok = false;
        const auto info = lib::Json::parse(homebrew_info, &ok);
        if (ok && info.is_object()) for (auto& item : items_[(int)Category::Homebrew]) {
            const auto& fields = info[item.title_id];
            const std::string project = fields["metadata_source"].str();
            if (!project.empty() && lib::starts_with(item.url, project + "/")) {
                if (item.description.empty()) item.description = fields["description"].str();
                if (item.developer.empty()) item.developer = fields["developer"].str();
                if (item.metadata_source.empty()) item.metadata_source = project;
                if (item.homebrew_category == "Other" && fields.has("homebrew_category"))
                    item.homebrew_category = fields["homebrew_category"].str("Other");
            }
        }
    }
    // Details looked up on the PlayStation Store (store/metadata.h) are read
    // when a title is shown, not here: kept for every title they would not
    // fit in the PS3's memory. (wikidata-metadata.json from earlier builds is
    // not read: those titles are looked up again.)
    migrate_game_metadata();
    std::string metadata;
    if (lib::read_file(lib::join_path(platform::data_root(), "metadata.json"), metadata)) {
        bool ok = false;
        const lib::Json root = lib::Json::parse(metadata, &ok);
        if (!ok || !root.is_object()) problems_.push_back("metadata.json: not a JSON object");
        else for (auto& category : items_) for (auto& item : category)
            apply_metadata(item, root[item.title_id]);
    }
    if (!lib::file_exists(lib::join_path(platform::data_root(), "config.json"))) save_config();
    loaded_ = true;
}

size_t Catalog::total() const {
    size_t n = 0;
    for (const auto& v : items_) n += v.size();
    return n;
}

std::shared_ptr<Catalog> catalog() { return g_catalog; }
void Catalog::update_game_metadata(const std::string& key, const lib::Json& fields) {
    for (auto& category : items_) for (auto& item : category)
        if (metadata_key(item) == key) apply_game_metadata(item, fields);
}
void set_catalog(std::shared_ptr<Catalog> c) { g_catalog = std::move(c); }

}  // namespace store
