// The camera code mouse aiming hooks in each build: where the two sites are, and the bytes that have to be there.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace AlnAimSites {

// Both sites lie at a fixed distance from the camera constructor call ultrawide_camera.c knows in each build.
inline constexpr std::uint32_t kNewSite = 0x15;    // after it: `mov rcx, [r14+0x30]; mov [rcx], rax`; rbx the name, r13 the camera
inline constexpr std::uint32_t kMovedSite = 0x439; // before it: `add rbx, 0x2d0`; rbx the camera
inline constexpr std::uint8_t kSiteLength = 7;

struct Pattern {
    std::int32_t offset; ///< from the camera constructor call
    const char *hex;     ///< ?? is a relative operand that differs between builds
};
inline constexpr Pattern kPatterns[] = {
    {0x07, "e8????????488d7dc8e8????????498b4e30488901"},
    {-0x6f7, "554889e54157415641554154534881ec280200004c8b2d????????4889fb"},
    {-0x51f, "c5f82983c0010000c5f8298bd0010000c5f82993e0010000c5f8299bf0010000"},
    {-0x44b, "c5f82845c0c5f81183c0020000e8????????4881c3d00200004c89f64889dfe8"},
};

inline int HexDigit(char c) {
    return c <= '9' ? c - '0' : c - 'a' + 10;
}

inline bool Matches(const std::uint8_t *image, std::uint64_t size, std::int64_t start, const char *hex) {
    const std::size_t length = std::strlen(hex) / 2;
    if (start < 0 || std::uint64_t(start) + length > size) return false;
    for (std::size_t i = 0; i < length; ++i)
        if (hex[2 * i] != '?' && image[std::uint64_t(start) + i] != (HexDigit(hex[2 * i]) << 4 | HexDigit(hex[2 * i + 1])))
            return false;
    return true;
}

inline bool Verified(const std::uint8_t *image, std::uint64_t size, std::uint32_t camera_new) {
    for (const Pattern &pattern : kPatterns)
        if (!Matches(image, size, std::int64_t(camera_new) + pattern.offset, pattern.hex)) return false;
    return true;
}

inline std::uint32_t NewSite(std::uint32_t camera_new) {
    return camera_new + kNewSite;
}

inline std::uint32_t MovedSite(std::uint32_t camera_new) {
    return camera_new - kMovedSite;
}

} // namespace AlnAimSites
