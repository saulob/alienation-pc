#include "build_scan.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace aln::scan {
namespace {

constexpr uint8_t kLeaRsi[] = {0x48, 0x8d, 0x35};
constexpr uint64_t kLeaLength = 7;

int HexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int32_t Rel32(std::span<const uint8_t> image, uint64_t at) {
    int32_t value;
    std::memcpy(&value, image.data() + at, sizeof(value));
    return value;
}

void Note(Matches& matches, uint64_t at, size_t keep) {
    if (matches.first.size() < keep) {
        matches.first.push_back(at);
    }
    ++matches.count;
}

// Ranges cut to the image, so a bad range never reads outside it.
Range Clamp(Range range, uint64_t size) {
    range.end = std::min(range.end, size);
    range.begin = std::min(range.begin, range.end);
    return range;
}

} // namespace

std::vector<int16_t> ParsePattern(std::string_view hex) {
    std::vector<int16_t> bytes;
    for (size_t i = 0; i < hex.size();) {
        if (hex[i] == ' ') {
            ++i;
            continue;
        }
        if (i + 1 >= hex.size()) {
            return {};
        }
        if (hex[i] == '?' && hex[i + 1] == '?') {
            bytes.push_back(-1);
        } else {
            const int high = HexDigit(hex[i]), low = HexDigit(hex[i + 1]);
            if (high < 0 || low < 0) {
                return {};
            }
            bytes.push_back(int16_t(high << 4 | low));
        }
        i += 2;
    }
    return bytes;
}

Matches Find(std::span<const uint8_t> image, std::span<const Range> ranges, std::span<const int16_t> pattern, size_t keep) {
    Matches matches;
    if (pattern.empty() || pattern[0] < 0) {
        return matches;
    }
    for (const Range& wanted : ranges) {
        const Range range = Clamp(wanted, image.size());
        if (range.end - range.begin < pattern.size()) {
            continue;
        }
        for (uint64_t at = range.begin; at <= range.end - pattern.size() && matches.count < kCountLimit; ++at) {
            if (image[at] != uint8_t(pattern[0])) {
                continue;
            }
            size_t i = 1;
            while (i < pattern.size() && (pattern[i] < 0 || image[at + i] == uint8_t(pattern[i]))) {
                ++i;
            }
            if (i == pattern.size()) {
                Note(matches, at, keep);
            }
        }
    }
    return matches;
}

Matches FindBytes(std::span<const uint8_t> image, std::span<const uint8_t> bytes, size_t keep) {
    Matches matches;
    if (bytes.empty()) {
        return matches;
    }
    auto at = image.begin();
    while (matches.count < kCountLimit &&
           (at = std::search(at, image.end(), bytes.begin(), bytes.end())) != image.end()) {
        Note(matches, uint64_t(at - image.begin()), keep);
        ++at;
    }
    return matches;
}

Matches FindLeaTo(std::span<const uint8_t> image, std::span<const Range> ranges, uint64_t target, size_t keep) {
    Matches matches;
    for (const Range& wanted : ranges) {
        const Range range = Clamp(wanted, image.size());
        if (range.end - range.begin < kLeaLength) {
            continue;
        }
        for (uint64_t at = range.begin; at <= range.end - kLeaLength && matches.count < kCountLimit; ++at) {
            const uint8_t rex = image[at];
            if ((rex != 0x48 && rex != 0x4c) || image[at + 1] != 0x8d || (image[at + 2] & 0xc7) != 0x05) {
                continue;
            }
            if (int64_t(at + kLeaLength) + Rel32(image, at + 3) == int64_t(target)) {
                Note(matches, at, keep);
            }
        }
    }
    return matches;
}

uint64_t LeaRsiTarget(std::span<const uint8_t> image, uint64_t at) {
    if (at > image.size() || image.size() - at < kLeaLength || std::memcmp(image.data() + at, kLeaRsi, sizeof(kLeaRsi))) {
        return 0;
    }
    const int64_t target = int64_t(at + kLeaLength) + Rel32(image, at + 3);
    return target > 0 && uint64_t(target) < image.size() ? uint64_t(target) : 0;
}

Registration FindRegisteredNative(std::span<const uint8_t> image, std::span<const Range> code, std::string_view name) {
    Registration registration;
    std::vector<uint8_t> text(name.begin(), name.end());
    text.push_back(0);
    const Matches names = FindBytes(image, text, 2);
    registration.names = names.count;
    if (names.count != 1) {
        registration.why = names.count ? "the name is in the image more than once" : "the name is not in the image";
        return registration;
    }
    registration.name = names.first[0];
    const Matches references = FindLeaTo(image, code, registration.name, 2);
    registration.references = references.count;
    if (references.count != 1) {
        registration.why = references.count ? "the name is referenced more than once" : "no code references the name";
        return registration;
    }
    registration.reference = references.first[0];
    registration.function =
        registration.reference >= kLeaLength ? LeaRsiTarget(image, registration.reference - kLeaLength) : 0;
    if (!registration.function) {
        registration.why = "the reference is not a registration";
        return registration;
    }
    registration.found = true;
    return registration;
}

std::string Hex(uint64_t value) {
    char text[24];
    std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(value));
    return text;
}

std::string HexBytes(std::span<const uint8_t> bytes) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (const uint8_t byte : bytes) {
        if (!out.empty()) {
            out += ' ';
        }
        out += digits[byte >> 4];
        out += digits[byte & 15];
    }
    return out;
}

} // namespace aln::scan
