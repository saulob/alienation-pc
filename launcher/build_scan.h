// Read-only byte searches over a game image mapped in memory. A match is evidence for a site, never proof of one.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace aln::scan {

inline constexpr size_t kKeptMatches = 4;
inline constexpr size_t kCountLimit = 0xffff;

struct Range {
    uint64_t begin = 0, end = 0;
};

// How many matches (counted up to kCountLimit) and the first few image offsets.
struct Matches {
    size_t count = 0;
    std::vector<uint64_t> first;
};

// Hex bytes with "??" for any byte, spaces optional: "c7 47 34 ?? 04". Empty when malformed.
std::vector<int16_t> ParsePattern(std::string_view hex);

Matches Find(std::span<const uint8_t> image, std::span<const Range> ranges, std::span<const int16_t> pattern,
             size_t keep = kKeptMatches);
Matches FindBytes(std::span<const uint8_t> image, std::span<const uint8_t> bytes, size_t keep = kKeptMatches);

// `lea r64, [rip+rel32]` instructions in `ranges` whose target is `target`.
Matches FindLeaTo(std::span<const uint8_t> image, std::span<const Range> ranges, uint64_t target, size_t keep = kKeptMatches);

// The game registers each script native as (function, name): `lea rsi, [function]` and, right after it, a `lea` of the
// name string. Found only when the name is in the image once and referenced once in that shape.
struct Registration {
    bool found = false;
    std::string why;
    size_t names = 0, references = 0;
    uint64_t name = 0, reference = 0, function = 0;
};
Registration FindRegisteredNative(std::span<const uint8_t> image, std::span<const Range> code, std::string_view name);

// The target of the `lea rsi, [rip+rel32]` at `at`, or 0 when the bytes are not one.
uint64_t LeaRsiTarget(std::span<const uint8_t> image, uint64_t at);

std::string Hex(uint64_t value);
std::string HexBytes(std::span<const uint8_t> bytes);

} // namespace aln::scan
