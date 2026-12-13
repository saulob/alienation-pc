// The countries of the original Country ranking map (docs/UNX.md). The game names a country by its lowercase ISO 3166
// alpha-2 code: the Worker's report, the player's own country (the "region" of the NpWebApi profile) and the flag and name
// lookups all use that string.
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace aln::net {

struct Country {
    const char* code;
    const char* name;
};

const std::vector<Country>& map_countries();

// The lowercase two-letter code for `text`, or "" when it is not two ASCII letters (no country chosen).
std::string normalize_country(std::string_view text);

bool is_map_country(std::string_view code);

} // namespace aln::net
