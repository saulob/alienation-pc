// The packings of one test run, each reused only for the very content that was packed.
#pragma once

#include <cstddef>
#include <map>
#include <utility>
#include <vector>

#include <zlib.h>

#include "mutant_switch.h"

class PackingMemo {
public:
    static constexpr size_t kMost = 64;

    bool Find(const std::vector<unsigned char>& data, std::vector<unsigned char>& out) const {
        std::vector<unsigned char> unpacked(data.size());
        const auto [from, to] = packed_.equal_range(KeyOf(data));
        for (auto at = from; at != to; ++at) {
            uLongf size = uLongf(unpacked.size());
            // The key only narrows the search; unpacking and comparing decides.
            if (MutantOn("packing-reused-by-size") ||
                (uncompress(unpacked.data(), &size, at->second.data(), uLong(at->second.size())) == Z_OK && size == data.size() && unpacked == data)) {
                out = at->second;
                return true;
            }
        }
        return false;
    }
    void Keep(const std::vector<unsigned char>& data, const std::vector<unsigned char>& packed) {
        if (packed_.size() < kMost || MutantOn("packing-kept-without-bound")) packed_.emplace(KeyOf(data), packed);
    }
    size_t Size() const { return packed_.size(); }

private:
    using Key = std::pair<size_t, uLong>;
    static Key KeyOf(const std::vector<unsigned char>& data) {
        return {data.size(), MutantOn("packing-reused-by-size") ? 0 : crc32(0L, data.data(), uInt(data.size()))};
    }
    std::multimap<Key, std::vector<unsigned char>> packed_;
};
