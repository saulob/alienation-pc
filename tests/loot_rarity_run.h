// The game's own choice of a rarity (extconfig_get_rarity_level), run from a boot image with the chances of a build's table.
#pragma once

#include <array>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "effect_counts_image.h"
#include "guest_hook.h"
#include "loot_rarity.h"

/// By group, kind and difficulty.
using RarityTable = std::vector<std::vector<std::vector<std::vector<float>>>>;

class RarityGame {
public:
    static constexpr std::uint32_t Function = 0x5ac80;
    static constexpr std::size_t Room = 4096;

    explicit RarityGame(const std::filesystem::path& path) : file_(ReadImage(path)), memory_(file_.size() + Room) {
        if (file_.empty() || !memory_.at) throw std::runtime_error("no boot image " + path.string());
        Restore();
    }

    std::uint8_t* Image() { return memory_.at; }
    std::size_t Size() const { return file_.size(); }
    void Restore() { std::memcpy(memory_.at, file_.data(), file_.size()); }
    bool Untouched() const { return !std::memcmp(memory_.at, file_.data(), file_.size()); }

    /// What the function calls and reads outside of it, and the hook when `build` is given.
    std::string Prepare(const char* build) {
        Restore();
        const char* why = "";
        if (build && loot_rarity_install(memory_.at, Size(), build, memory_.at + Size(), Room, &why) != 1) return std::string{"not installed: "} + why;
        GameCode::Jump(Called(0x5ae2d), Address(&New));
        GameCode::Jump(Called(0x5ae80), Address(&CopyList));
        GameCode::Jump(Called(0x5b13f), Address(&Random));
        GameCode::Jump(Called(0x5b1ce), Address(&Free));
        GameCode::Jump(Called(0x5b1d7), Address(&FreeList));
        Put(Loaded(0x5b1dc, 3), Address(&guard_));
        return {};
    }

    /// The rarity picked when the game's random number, from 0 to 1, is `share`.
    int Pick(const RarityTable& table, std::array<int, 5> arguments, float share) {
        std::vector<std::vector<List>> groups;
        std::vector<std::vector<Row>> rows;
        for (const auto& group : table) {
            groups.emplace_back();
            for (const auto& kind : group) {
                rows.emplace_back();
                for (const auto& chances : kind) rows.back().push_back({chances.data(), chances.data() + chances.size(), nullptr, 0});
                groups.back().push_back(ListOf(rows.back()));
            }
        }
        std::vector<List> outer;
        for (const auto& group : groups) outer.push_back(ListOf(group));
        alignas(16) std::uint8_t config[0x200] = {};
        const List all = ListOf(outer);
        std::memcpy(config + 0x1a0, &all, sizeof(all));
        Put(Loaded(0x5ac98, 3), Address(config));

        constexpr std::uint64_t Whole = 0x600000000000000;
        std::uint64_t given[5], answer = 0;
        for (std::size_t i = 0; i < 5; ++i) given[i] = Whole | std::uint32_t(arguments[i]);
        std::uint64_t state[8] = {};
        state[5] = Address(given), state[6] = Address(&answer);
        random_ = share;
        reinterpret_cast<void(GUEST_HOOK_ABI*)(void*)>(memory_.at + Function)(state);
        if (answer >> 32 != Whole >> 32) throw std::runtime_error("no rarity is picked");
        return int(std::uint32_t(answer));
    }

private:
    struct List {
        const void *begin, *end, *room;
    };
    struct Row {
        const float *begin, *end, *room;
        std::uint64_t unused;
    };
    template <typename T>
    static List ListOf(const std::vector<T>& items) {
        return {items.data(), items.data() + items.size(), items.data() + items.size()};
    }

    static GUEST_HOOK_ABI void* New(std::uint64_t size) { return std::malloc(size); }
    static GUEST_HOOK_ABI void Free(void* at) { std::free(at); }
    static GUEST_HOOK_ABI void CopyList(void* to, const void* from) { std::memcpy(to, from, sizeof(List)); }
    static GUEST_HOOK_ABI void FreeList(void* list) {
        void* items = nullptr;
        std::memcpy(&items, list, sizeof(items));
        std::free(items);
    }
    static GUEST_HOOK_ABI float Random(void*) { return random_; }

    std::uint8_t* At(std::uint32_t instruction, std::uint32_t opcode, std::uint32_t length) {
        std::int32_t distance = 0;
        std::memcpy(&distance, memory_.at + instruction + opcode, sizeof(distance));
        const std::int64_t to = std::int64_t{instruction} + length + distance;
        if (to < 0 || std::uint64_t(to) + 16 > Size()) throw std::runtime_error("the choice of a rarity is not where it was");
        return memory_.at + to;
    }
    std::uint8_t* Called(std::uint32_t call) {
        if (memory_.at[call] != 0xe8) throw std::runtime_error("the choice of a rarity makes other calls");
        return At(call, 1, 5);
    }
    std::uint8_t* Loaded(std::uint32_t load, std::uint32_t opcode) { return At(load, opcode, opcode + 4); }
    static void Put(std::uint8_t* at, std::uint64_t value) { std::memcpy(at, &value, sizeof(value)); }

    std::vector<std::uint8_t> file_;
    Executable memory_;
    inline static float random_ = 0;
    inline static std::uint64_t guard_ = 0x5afe5afe5afe5afe;
};
