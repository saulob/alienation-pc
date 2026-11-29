// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <span>
#include <string>
#include <vector>

#include <fmt/format.h>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace VideoCore {

/// The memory types a buffer arena's resident range may be bound to: the preferred device-local
/// type, the other device-local types the arena accepts, then its system memory types.
inline std::vector<u32> BackingMemoryTypes(const vk::PhysicalDeviceMemoryProperties& properties,
                                           u32 allowed_bits, u32 preferred) {
    std::vector<u32> types{preferred};
    for (const bool device_local : {true, false}) {
        for (u32 i = 0; i < properties.memoryTypeCount; ++i) {
            const bool is_local = static_cast<bool>(properties.memoryTypes[i].propertyFlags &
                                                    vk::MemoryPropertyFlagBits::eDeviceLocal);
            if (i != preferred && ((allowed_bits >> i) & 1) != 0 && is_local == device_local) {
                types.push_back(i);
            }
        }
    }
    return types;
}

inline bool IsDeviceLocalType(const vk::PhysicalDeviceMemoryProperties& properties, u32 type) {
    return static_cast<bool>(properties.memoryTypes[type].propertyFlags &
                             vk::MemoryPropertyFlagBits::eDeviceLocal);
}

struct BackingAllocation {
    vk::Result result;
    u32 type;
    u32 attempts;
};

/// Each type is tried once, in order; only a full device memory moves on to the next type.
template <typename Allocate>
BackingAllocation AllocateBacking(std::span<const u32> types, Allocate&& allocate) {
    BackingAllocation allocation{vk::Result::eErrorOutOfDeviceMemory, 0, 0};
    for (const u32 type : types) {
        ++allocation.attempts;
        allocation.type = type;
        allocation.result = allocate(type);
        if (allocation.result != vk::Result::eErrorOutOfDeviceMemory) {
            break;
        }
    }
    return allocation;
}

struct BackingPiece {
    vk::DeviceMemory memory;
    u32 type;
    u64 offset; ///< bytes into the request
    u64 size;
};

struct BackingAttempt {
    u32 type;
    u64 size;
    vk::Result result;
};

/// Where a backing request landed and every attempt it took.
struct BackingPlan {
    static constexpr size_t RecordedAttempts = 16;

    vk::Result result = vk::Result::eErrorOutOfDeviceMemory;
    std::vector<BackingPiece> pieces;
    std::array<BackingAttempt, RecordedAttempts> attempts{};
    u32 num_attempts = 0; ///< only the first RecordedAttempts are kept
    bool reclaimed = false;
    u64 smallest_piece = 0; ///< 0 when the request was never split

    void Note(u32 type, u64 size, vk::Result attempt_result) {
        if (num_attempts < RecordedAttempts) {
            attempts[num_attempts] = {type, size, attempt_result};
        }
        ++num_attempts;
    }

    bool NeededRecovery() const {
        return reclaimed || pieces.size() > 1 || num_attempts > 1;
    }
};

/// No request is split into more than 64 pieces, and none smaller than 16 MiB or one bind.
constexpr u64 MinBackingPiece(u64 size, u64 granularity) {
    u64 piece = std::max<u64>(granularity, 16_MB);
    while (piece * 64 < size) {
        piece <<= 1;
    }
    return piece;
}

/// Places `size` bytes: whole in each type in turn; whole again once `reclaim()` freed something;
/// then in power-of-two pieces, halved after a piece fits nowhere, down to MinBackingPiece. Any
/// result other than a full device memory stops at once. A failure releases every placed piece.
/// `allocate(type, size, memory)` returns a vk::Result; `granularity` is a power of two.
template <typename Allocate, typename Reclaim, typename Release>
BackingPlan PlaceBacking(std::span<const u32> types, u64 size, u64 granularity, Allocate&& allocate,
                         Reclaim&& reclaim, Release&& release) {
    BackingPlan plan;
    const auto place = [&](u64 offset, u64 piece_size) {
        return AllocateBacking(types, [&](u32 type) {
                   vk::DeviceMemory memory{};
                   const vk::Result result = allocate(type, piece_size, memory);
                   plan.Note(type, piece_size, result);
                   if (result == vk::Result::eSuccess) {
                       plan.pieces.push_back({memory, type, offset, piece_size});
                   }
                   return result;
               })
            .result;
    };
    plan.result = place(0, size);
    if (plan.result != vk::Result::eErrorOutOfDeviceMemory) {
        return plan;
    }
    plan.reclaimed = reclaim();
    if (plan.reclaimed) {
        plan.result = place(0, size);
        if (plan.result != vk::Result::eErrorOutOfDeviceMemory) {
            return plan;
        }
    }
    const u64 min_piece = MinBackingPiece(size, granularity);
    if (size > min_piece) {
        u64 piece = min_piece;
        while (piece * 2 < size) {
            piece <<= 1;
        }
        u64 offset = 0;
        while (offset < size) {
            const u64 length = std::min(piece, size - offset);
            plan.result = place(offset, length);
            if (plan.result == vk::Result::eSuccess) {
                offset += length;
                continue;
            }
            if (plan.result != vk::Result::eErrorOutOfDeviceMemory || piece == min_piece) {
                break;
            }
            piece >>= 1;
        }
        plan.smallest_piece = piece;
        if (offset == size) {
            return plan;
        }
    }
    for (const BackingPiece& placed : plan.pieces) {
        release(placed.memory);
    }
    plan.pieces.clear();
    return plan;
}

/// Calls `bind(start, end, memory, memory_offset)` for every part of the block ranges (in request
/// order, back to back) that lies in one piece; `memory_offset` is in bytes.
template <typename Ranges, typename Bind>
void ForEachPiecePart(const Ranges& ranges, std::span<const BackingPiece> pieces, u32 block_shift,
                      Bind&& bind) {
    size_t index = 0;
    u64 request_offset = 0;
    for (const auto& range : ranges) {
        for (u64 block = range.start; block < range.end;) {
            while (request_offset >= pieces[index].offset + pieces[index].size) {
                ++index;
            }
            const BackingPiece& piece = pieces[index];
            const u64 blocks_left_in_piece =
                (piece.offset + piece.size - request_offset) >> block_shift;
            const u64 end = std::min<u64>(range.end, block + blocks_left_in_piece);
            bind(block, end, piece.memory, request_offset - piece.offset);
            request_offset += (end - block) << block_shift;
            block = end;
        }
    }
}

inline std::string DescribeMemoryTypes(std::span<const u32> types,
                                       const vk::PhysicalDeviceMemoryProperties& properties) {
    std::string text;
    for (const u32 type : types) {
        text += fmt::format("{}{} ({}, heap {})", text.empty() ? "" : ", ", type,
                            IsDeviceLocalType(properties, type) ? "device-local" : "system",
                            properties.memoryTypes[type].heapIndex);
    }
    return text;
}

/// One line naming each recorded attempt, for a failure or recovery report.
inline std::string DescribeBackingAttempts(const BackingPlan& plan,
                                           const vk::PhysicalDeviceMemoryProperties& properties) {
    std::string text;
    const u32 recorded = std::min<u32>(plan.num_attempts, BackingPlan::RecordedAttempts);
    for (u32 i = 0; i < recorded; ++i) {
        const BackingAttempt& attempt = plan.attempts[i];
        const u32 heap = properties.memoryTypes[attempt.type].heapIndex;
        text += fmt::format("{}type {} ({}, heap {}) {} KiB: {}", i ? "; " : "", attempt.type,
                            IsDeviceLocalType(properties, attempt.type) ? "device-local" : "system",
                            heap, attempt.size >> 10, vk::to_string(attempt.result));
    }
    if (plan.num_attempts > recorded) {
        text += fmt::format("; {} more", plan.num_attempts - recorded);
    }
    return text;
}

} // namespace VideoCore
