#pragma once

#include <cstring>
#include <span>

namespace AlnDiag {

inline bool CopyBytes(const void* source, std::size_t size, std::span<unsigned char> destination) noexcept {
    if (size == 0) {
        return true;
    }
    if (source == nullptr || size > destination.size()) {
        return false;
    }
    std::memcpy(destination.data(), source, size);
    return true;
}

} // namespace AlnDiag
