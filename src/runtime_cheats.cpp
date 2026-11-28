#include "runtime_cheats.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string_view>

#include "aln_cheats.h"

namespace {

using aln::cheats::Cheat;

aln::cheats::Session g_session;
aln::cheats::ActionRequests g_actions;
aln::cheats::ObservedSlots g_observed;
aln::cheats::ActionRound g_level_round, g_xp_round;
std::atomic<int64_t (*)(void)> g_clock{nullptr};
std::array<std::atomic<int>, aln::cheats::kCheatCount> g_saved{};
std::atomic<unsigned> g_supported{0};
std::atomic<bool> g_online{false};
std::atomic<int> g_gameplay_fps{30};
std::atomic<int> g_points_bonus{0};

bool Valid(int cheat) {
    return cheat >= 0 && static_cast<size_t>(cheat) < aln::cheats::kCheatCount;
}

int Saved(Cheat cheat) {
    return g_saved[aln::cheats::Index(cheat)].load(std::memory_order_relaxed);
}

bool Locked(Cheat cheat) {
    return g_online.load(std::memory_order_relaxed) ||
           (g_supported.load(std::memory_order_relaxed) & aln::cheats::Bit(cheat)) == 0;
}

bool ValidAction(int action) {
    return action >= 0 && static_cast<size_t>(action) < aln::cheats::kActionCount;
}

int64_t NowMs() {
    if (int64_t (*clock)(void) = g_clock.load(std::memory_order_relaxed)) return clock();
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

aln::cheats::ActionRound* Round(int action) {
    switch (action) {
    case int(aln::cheats::Action::LevelUp): return &g_level_round;
    case int(aln::cheats::Action::AddXpMultiplier): return &g_xp_round;
    default: return nullptr;
    }
}

bool ActionUsable(int action) {
    return ValidAction(action) && !g_online.load(std::memory_order_relaxed) &&
           (g_supported.load(std::memory_order_relaxed) & aln::cheats::Bit(static_cast<aln::cheats::Action>(action))) != 0;
}

void Clear() {
    g_session.Reset();
    g_actions.Clear();
    g_observed.Clear();
    g_level_round.Clear();
    g_xp_round.Clear();
    g_points_bonus.store(0, std::memory_order_relaxed);
    for (const aln::cheats::CheatInfo& info : aln::cheats::kCheats) {
        g_saved[aln::cheats::Index(info.cheat)].store(aln::cheats::OffValue(info.cheat), std::memory_order_relaxed);
    }
}

} // namespace

extern "C" void runtime_cheats_set_online(int online) {
    g_online.store(online != 0, std::memory_order_relaxed);
    if (online) {
        Clear();
    }
}

extern "C" int runtime_cheats_online_locked(void) {
    return g_online.load(std::memory_order_relaxed) ? 1 : 0;
}

extern "C" void runtime_cheats_set_gameplay_fps(int fps) {
    g_gameplay_fps.store(fps == 60 ? 60 : 30, std::memory_order_relaxed);
}

extern "C" int runtime_cheats_gameplay_fps(void) {
    return g_gameplay_fps.load(std::memory_order_relaxed);
}

extern "C" void runtime_cheats_start(const int* saved, size_t count, unsigned supported) {
    Clear();
    g_supported.store(supported, std::memory_order_relaxed);
    if (g_online.load(std::memory_order_relaxed) || !saved) {
        return;
    }
    for (const aln::cheats::CheatInfo& info : aln::cheats::kCheats) {
        const size_t index = aln::cheats::Index(info.cheat);
        if (index < count) {
            g_saved[index].store(aln::cheats::Listed(info.cheat, saved[index]), std::memory_order_relaxed);
        }
    }
}

extern "C" void runtime_cheats_set_supported(unsigned supported) {
    g_supported.store(supported, std::memory_order_relaxed);
}

extern "C" unsigned runtime_cheats_supported(void) {
    return g_supported.load(std::memory_order_relaxed);
}

extern "C" int runtime_cheat_value(int cheat) {
    if (!Valid(cheat)) {
        return 0;
    }
    const Cheat which = static_cast<Cheat>(cheat);
    return aln::cheats::GatedValue(which, g_session.Effective(which, Saved(which)),
                                   g_online.load(std::memory_order_relaxed),
                                   g_supported.load(std::memory_order_relaxed));
}

extern "C" int runtime_cheat_overridden(int cheat) {
    return Valid(cheat) && g_session.Overridden(static_cast<Cheat>(cheat)) ? 1 : 0;
}

extern "C" int runtime_cheat_change(int cheat, int direction) {
    if (!Valid(cheat)) {
        return 0;
    }
    const Cheat which = static_cast<Cheat>(cheat);
    if (!Locked(which)) {
        const int before = g_session.Effective(which, Saved(which));
        const int value = g_session.Change(which, Saved(which), direction);
        if (value != before) {
            std::printf("Cheats: %s %s (this session)\n", aln::cheats::Info(which).label,
                        aln::cheats::Label(which, value));
        }
    }
    return runtime_cheat_value(cheat);
}

extern "C" int runtime_cheat_action_usable(int action) {
    return ActionUsable(action) ? 1 : 0;
}

extern "C" void runtime_cheat_action(int action) {
    if (!ActionUsable(action)) return;
    std::printf("Cheats: %s requested\n", aln::cheats::kActions[size_t(action)].label);
    if (aln::cheats::ActionRound* round = Round(action)) {
        round->Request(g_observed.Active(NowMs()));
        return;
    }
    g_actions.Request(static_cast<aln::cheats::Action>(action));
}

extern "C" int runtime_cheat_action_pending(int action) {
    if (!ActionUsable(action)) return 0;
    if (aln::cheats::ActionRound* round = Round(action)) return round->Pending() != 0 ? 1 : 0;
    return g_actions.Pending(static_cast<aln::cheats::Action>(action)) ? 1 : 0;
}

extern "C" int runtime_cheat_take_action(int action) {
    return ActionUsable(action) && !Round(action) && g_actions.Take(static_cast<aln::cheats::Action>(action)) ? 1 : 0;
}

extern "C" void runtime_cheat_observe_slot(int slot) {
    if (g_online.load(std::memory_order_relaxed) || !aln::cheats::ValidSlot(slot)) return;
    const int64_t now = NowMs();
    g_observed.Seen(slot, now);
    const uint32_t gone = g_observed.Stale(now);
    for (aln::cheats::ActionRound* round : {&g_level_round, &g_xp_round}) {
        round->Drop(gone);
        round->Learn(slot);
    }
}

extern "C" unsigned runtime_cheat_action_slots(int action) {
    aln::cheats::ActionRound* round = Round(action);
    return round && ActionUsable(action) ? round->Pending() : 0;
}

extern "C" int runtime_cheat_action_pending_slot(int action, int slot) {
    aln::cheats::ActionRound* round = Round(action);
    return round && ActionUsable(action) && round->Pending(slot) ? 1 : 0;
}

extern "C" int runtime_cheat_take_action_slot(int action, int slot) {
    aln::cheats::ActionRound* round = Round(action);
    return round && ActionUsable(action) && round->Take(slot) ? 1 : 0;
}

extern "C" void runtime_cheats_set_clock(int64_t (*now_ms)(void)) {
    g_clock.store(now_ms, std::memory_order_relaxed);
}

extern "C" int64_t runtime_cheats_now_ms(void) {
    return NowMs();
}

extern "C" void runtime_cheat_clear_actions(void) {
    g_actions.Clear();
    g_level_round.Clear();
    g_xp_round.Clear();
}

extern "C" int runtime_cheat_unit_applies(int kind) {
    return !g_online.load(std::memory_order_relaxed) &&
                   aln::cheats::IsLocalHuman(static_cast<aln::cheats::UnitKind>(kind))
               ? 1
               : 0;
}

extern "C" int runtime_cheat_action_target(int kind, int slot) {
    return !g_online.load(std::memory_order_relaxed) &&
                   aln::cheats::IsActionTarget(static_cast<aln::cheats::UnitKind>(kind), slot)
               ? 1
               : 0;
}

extern "C" int runtime_cheat_points_bonus(void) {
    return g_online.load(std::memory_order_relaxed) ? 0 : g_points_bonus.load(std::memory_order_relaxed);
}

extern "C" void runtime_cheat_points_bonus_add(int points) {
    if (!g_online.load(std::memory_order_relaxed) && points > 0) {
        g_points_bonus.fetch_add(points, std::memory_order_relaxed);
    }
}

extern "C" int runtime_cheats_hooks_wanted(const char* build) {
    return !g_online.load(std::memory_order_relaxed) && runtime_cheats_supported_for(build) != 0 ? 1 : 0;
}

extern "C" int runtime_cheats_log_state(void) {
    if (g_online.load(std::memory_order_relaxed)) {
        std::printf("Cheats: disabled for Online Play\n");
        return 0;
    }
    int on = 0;
    std::string_view separator = "";
    std::printf("Cheats:");
    for (const aln::cheats::CheatInfo& info : aln::cheats::kCheats) {
        const int value = runtime_cheat_value(static_cast<int>(info.cheat));
        if (!aln::cheats::IsOff(info.cheat, value)) {
            std::printf("%.*s %s %s", int(separator.size()), separator.data(), info.label,
                        aln::cheats::Label(info.cheat, value));
            separator = ",";
            ++on;
        }
    }
    std::printf("%s\n", on ? "" : " none on");
    unsigned unavailable = 0;
    for (const aln::cheats::CheatInfo& info : aln::cheats::kCheats) {
        if ((g_supported.load(std::memory_order_relaxed) & aln::cheats::Bit(info.cheat)) == 0) {
            ++unavailable;
        }
    }
    if (unavailable) {
        std::printf("Cheats: %u of %zu have no verified hook on this game build and stay off\n", unavailable,
                    aln::cheats::kCheatCount);
    }
    return on;
}

extern "C" unsigned runtime_cheats_supported_for(const char* build) {
    return build && *build ? aln::cheats::SupportedCheats(build) : 0;
}
