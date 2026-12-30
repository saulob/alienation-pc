// SPDX-FileCopyrightText: 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <functional>
#include <iterator>
#include <map>
#include <utility>
#include <boost/pool/pool.hpp>
#include <boost/pool/pool_alloc.hpp>
#include <boost/pool/poolfwd.hpp>
#include "common/types.h"

namespace VideoCore {

template <class T>
using RangeSetsAllocator =
    boost::fast_pool_allocator<T, boost::default_user_allocator_new_delete,
                               boost::details::pool::default_mutex, 1024, 2048>;

/// Disjoint address ranges by where they start; ranges that touch are one. Searched by address, never by interval:
/// intervals that overlap compare as equal, and std::set may then return any of them (libc++ 22 does).
struct RangeSet {
private:
    static auto FirstEndingAfter(auto& ranges, VAddr address) {
        auto it = ranges.upper_bound(address);
        return it != ranges.begin() && std::prev(it)->second > address ? std::prev(it) : it;
    }

public:
    explicit RangeSet() = default;
    ~RangeSet() = default;

    void Add(VAddr base_address, size_t size) {
        VAddr start = base_address;
        VAddr end = base_address + size;
        if (start >= end) {
            return;
        }
        auto it = m_ranges.upper_bound(start);
        if (it != m_ranges.begin() && std::prev(it)->second >= start) {
            --it;
            if (it->second >= end) {
                return;
            }
            start = it->first;
        }
        while (it != m_ranges.end() && it->first <= end) {
            end = std::max(end, it->second);
            it = m_ranges.erase(it);
        }
        m_ranges.emplace_hint(it, start, end);
    }

    void Subtract(VAddr base_address, size_t size) {
        if (size == 0) {
            return;
        }
        const VAddr end_address = base_address + size;
        for (auto it = FirstEndingAfter(m_ranges, base_address); it != m_ranges.end() && it->first < end_address;) {
            const auto [start, end] = *it;
            it = m_ranges.erase(it);
            if (start < base_address) {
                m_ranges.emplace_hint(it, start, base_address);
            }
            if (end > end_address) {
                it = m_ranges.emplace_hint(it, end_address, end);
            }
        }
    }

    void Clear() {
        m_ranges.clear();
    }

    bool Contains(VAddr base_address, size_t size) const {
        const auto it = FirstEndingAfter(m_ranges, base_address);
        return size == 0 || (it != m_ranges.end() && it->first <= base_address && it->second - base_address >= size);
    }

    bool Intersects(VAddr base_address, size_t size) const {
        const auto it = FirstEndingAfter(m_ranges, base_address);
        return size != 0 && it != m_ranges.end() && it->first < base_address + size;
    }

    template <typename Func>
    void ForEach(Func&& func) const {
        for (const auto& [start, end] : m_ranges) {
            func(start, end);
        }
    }

    template <typename Func>
    void ForEachInRange(VAddr base_addr, size_t size, Func&& func) const {
        if (size == 0) {
            return;
        }
        const VAddr end_address = base_addr + size;
        for (auto it = FirstEndingAfter(m_ranges, base_addr); it != m_ranges.end() && it->first < end_address; ++it) {
            func(std::max(it->first, base_addr), std::min(it->second, end_address));
        }
    }

    template <typename Func>
    void ForEachNotInRange(VAddr base_addr, size_t size, Func&& func) const {
        const VAddr end_addr = base_addr + size;
        ForEachInRange(base_addr, size, [&](VAddr range_addr, VAddr range_end) {
            if (size_t gap_size = range_addr - base_addr; gap_size != 0) {
                func(base_addr, gap_size);
            }
            base_addr = range_end;
        });
        if (base_addr != end_addr) {
            func(base_addr, end_addr - base_addr);
        }
    }

private:
    std::map<VAddr, VAddr, std::less<VAddr>, RangeSetsAllocator<std::pair<const VAddr, VAddr>>> m_ranges;
};

} // namespace VideoCore
