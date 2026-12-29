// Characters of one save shared by game builds that cannot read each other's (docs/BUILD_PARITY.md). EUR 1.06 writes slots of
// version 51, which 1.00 shows as empty and would write over. The save at rest is always what 1.06 can read; what a build
// cannot read, and the last state an older build left of a character, is kept in a file beside it in the same folder. So are the
// completed difficulty levels of a character of the older builds, which version 0.3.0 of the port leaves out when it saves.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "unx/unx_integrity.h"

namespace aln::unx {

inline constexpr uint32_t kOldSlotVersion = 47; // the newest slot 1.00 and CUSA04430 read
inline constexpr uint32_t kNewSlotVersion = 51; // the newest slot EUR 1.06 reads
inline constexpr char kHeroesFile[] = "aln-characters.dat";

enum class HeroesError { None, Unreadable, NewerPort };

struct HeroesResult {
    std::vector<uint8_t> save, heroes; // empty heroes: no such file is needed
    bool save_changed = false, heroes_changed = false;
    HeroesError error = HeroesError::None; // anything but None: nothing may be written
    bool heroes_damaged = false;           // the file beside the save was not usable and is made again
    std::vector<std::string> notes;
};

// `save` was last written by a build that reads slots up to `writer`; the result is what one that reads up to `reader` gets.
HeroesResult settle_heroes(const std::vector<uint8_t>& save, const std::vector<uint8_t>& heroes, uint32_t writer, uint32_t reader);

// The new game a build starts after a save that nothing can read: the characters kept beside it come back with the next save.
std::vector<uint8_t> forget_shown(const std::vector<uint8_t>& heroes);

// The newest slot the running build reads; 0 while saves are not shared between builds.
inline std::atomic<uint32_t> g_save_reader{0};

// Every character of a save, the hidden ones too, for the integrity bookkeeping. With a `reader`, as that build gets them on
// opening the save: what only the opening changes is no change a player or a cheat made.
std::optional<std::vector<SaveCharacter>> stored_characters(const std::vector<uint8_t>& save, const std::vector<uint8_t>& heroes,
                                                            std::string* why, uint32_t reader = 0);

} // namespace aln::unx
