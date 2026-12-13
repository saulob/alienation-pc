// Country flags for the Rankings page: the SVGs of assets/launcher/flags compiled into the executable, drawn at the
// pixel size the page asks for.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace aln {

struct FlagImage {
    int width = 0, height = 0;
    std::vector<uint8_t> rgba;
};

// The flag of a lowercase ISO 3166 alpha-2 code at `height` pixels (4:3); empty for a code with no flag.
FlagImage RenderCountryFlag(const std::string& code, int height);

bool HasCountryFlag(const std::string& code);

} // namespace aln
