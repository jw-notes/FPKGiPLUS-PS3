#pragma once
// Game information for the details page: overview, publisher, release date,
// genre, players and age rating from the PlayStation Store, found by the
// list's content ID (else the title ID, else the name) in the store of its
// region; in-game screenshots from libretro-thumbnails (store/open_media.h);
// and the package's own XMB background (PIC1) as artwork. What is found is
// kept by metadata_key in <data>/Info: 256 small files, each a zlib-
// compressed JSON object, so that the details of every title in a 20,000-
// title list take a few MB on disk and only the one being shown is read.
#include <string>
#include <vector>
#include "core/json.h"
#include "store/catalog.h"

namespace store {
struct MetadataMatch { std::string id, name, description; };
struct MetadataSearch { std::vector<MetadataMatch> matches; std::string problem; };
struct MetadataResult {
    lib::Json fields;
    std::string problem;
    // Failed for now (no network, the store refusing requests): worth asking again later.
    bool retry_later = false;
};
// Games in the stores whose name matches (id: the content ID).
MetadataSearch search_game_metadata(const Item& item, const std::string& name);
// The name to search for: without the list's tags ("Starhawk (US)", "Game [EU]").
std::string game_metadata_query(const std::string& name);
bool needs_game_metadata(const Item& item);
// The store refused requests (403/429): lookups pause for a while. How many
// milliseconds are left of the pause (0: none).
uint64_t store_refusal_ms_left();
// Everything found for the title: the store's details, screenshots and the
// package's artwork. A title the store does not carry still gets the rest.
// `quick` (Cache images & info): the content ID and the title ID in the
// title's own store only; a title not found that way is marked
// "quick_checked" and gets the full lookup when its page is opened.
MetadataResult auto_game_metadata(const Item& item, bool quick = false);
// One store product, chosen with Find game info.
MetadataResult fetch_game_metadata(const Item& item, const std::string& content_id);
// The fields of a store product (chihiro "container" JSON).
MetadataResult parse_game_metadata(const std::string& content_id, const lib::Json& product);
// The store's square cover for the item's content ID (240 x 240, often the
// box art), or "" when the store has no product for it.
std::string store_cover_url(const Item& item);
// A store description (HTML) as plain text.
std::string store_description_text(const std::string& html);
// Saved under metadata_key(item), over what was saved before (a field not in
// `fields` is kept: choosing another store match keeps the package artwork).
bool save_game_metadata(const Item& item, const lib::Json& fields);
// The same for many titles at once (by metadata_key), each file written once.
bool save_game_metadata_batch(const std::vector<std::pair<std::string, lib::Json>>& entries);
// What was saved for the title (an empty object when nothing). The last few
// files read are kept, so moving along a row of titles reads little.
lib::Json load_game_metadata(const Item& item);
// The same for the UI thread, which must never wait: true with `out` when
// the title's file is in memory and free; otherwise false, and the file is
// read on a worker (the screen is redrawn when it is in).
bool peek_game_metadata(const Item& item, lib::Json& out);
// Moves store-metadata.json (earlier builds) into <data>/Info, once.
void migrate_game_metadata();
// Provider fields remain subordinate to the user's local metadata overrides.
void apply_game_metadata(Item& item, const lib::Json& fields);
}
