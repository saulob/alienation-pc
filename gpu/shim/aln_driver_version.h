// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace aln {

struct NvidiaDriverVersion {
    std::uint32_t major{};
    std::uint32_t minor{};
    std::uint32_t secondary{};
    std::uint32_t tertiary{};
};

constexpr NvidiaDriverVersion DecodeNvidiaDriverVersion(std::uint32_t version) noexcept {
    return {(version >> 22) & 0x3ffu, (version >> 14) & 0x0ffu, (version >> 6) & 0x0ffu,
            version & 0x3fu};
}

inline std::string FormatNvidiaDriverVersion(std::uint32_t version) {
    const NvidiaDriverVersion decoded = DecodeNvidiaDriverVersion(version);
    char text[32];
    std::snprintf(text, sizeof(text), "%u.%u.%u.%u", decoded.major, decoded.minor,
                  decoded.secondary, decoded.tertiary);
    return text;
}

} // namespace aln
