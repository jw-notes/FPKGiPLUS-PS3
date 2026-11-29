#pragma once
// Screenshots from an open source, for titles the PlayStation Store has none
// for (store/metadata.h; it has none for PS3 titles): PS3, PS1, PS2 and PSP
// games from libretro-thumbnails (in-game screenshots and title screens,
// matched by name and region). Only the game's own pictures: nothing for
// other titles rather than a wrong one.
#include <string>
#include <vector>

#include "core/json.h"
#include "store/catalog.h"

namespace store {

// Fields as store/metadata.h keeps them ("screenshots", "metadata_source"),
// or an empty object when nothing was found.
lib::Json open_media(const Item& item);

// The title's box art from libretro-thumbnails (Named_Boxarts: about 9,500
// PS1, 8,500 PS2 and 1,800 PSP covers; PS3 has few), matched the same way;
// "" when none fits.
std::string libretro_boxart(const Item& item);

// The libretro-thumbnails name that best fits a title among `names` (file
// names without ".png"); "" when none does. For tests.
std::string libretro_match(const Item& item, const std::vector<std::string>& names);

}  // namespace store
