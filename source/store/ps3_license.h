// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 jw-notes <https://github.com/jw-notes>
#pragma once
#include <array>
#include <functional>
#include <string>
#include "store/catalog.h"

namespace store::license {
using Key = std::array<uint8_t, 16>;
bool valid_content_id(const std::string& id);
// List markers mean no supplied RAP; do not create licence files for them.
bool rap_absent(const std::string& text);
// MISSING is an unavailable key, distinct from NOT REQUIRED.
bool rap_missing(const std::string& text);
// Actual keys must be exactly 32 hex digits.
bool decode_rap(const std::string& text, Key& rap);
void rap_to_key(const Key& rap, Key& key);
void key_to_rap(const Key& key, Key& rap);
// Reverses a matching RIF using its owning activation on this console.
bool rif_to_rap(const std::string& rif, const std::string& content_id, const std::string& act,
                const Key& idps, Key& rap);
// A candidate from the matching PSP NPUMDIMG header. Must pass the installed
// PS3 EDAT integrity check before it is imported as a PS3 licence.
bool npumdimg_candidate(const std::string& header, const std::string& content_id, Key& rap);
struct Recovery {
    bool found = false;
    Key rap{};
    std::string source;
    std::string problem;
    bool payload_checked = false;
};
// Reads exact content-ID matches only. No key material is logged or exported.
Recovery recover_at(const Item& item, const std::vector<std::string>& rap_folders, const std::string& home,
                    const std::function<bool(Key&)>& read_idps);
// Pure builder: no console identifiers are saved or logged.
bool make_rif(const Key& rap, const std::string& content_id, const std::string& act,
              const Key& idps, std::string& rif, std::string& problem);
struct Result {
    bool ok = true;
    std::string message;
};
// Saves RAP first, then a RIF for the first activated user (PKGi behaviour).
// With no act.dat, keeps the RAP and returns a visible explanation.
Result prepare_at(const Item& item, const std::string& rap_folder, const std::string& home,
                  const std::function<bool(Key&)>& read_idps,
                  const std::vector<std::string>& recovery_folders = {});
// Production entry: only the PS3 writes console licence files.
Result prepare(const Item& item);
}
