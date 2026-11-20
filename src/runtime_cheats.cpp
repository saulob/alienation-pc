#include "runtime_cheats.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <string_view>

#include "aln_cheats.h"

namespace {

using aln::cheats::Cheat;

aln::cheats::Session g_session;
aln::cheats::ActionRequests g_actions;
std::array<std::atomic<int>, aln::cheats::kCheatCount> g_saved{};
std::atomic<unsigned> g_supported{0};
std::atomic<bool> g_online{false};
std::atomic<void (*)(void)> g_debug_observer{nullptr}; // DEBUG_SAULO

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

bool ActionUsable(int action) {
    return ValidAction(action) && !g_online.load(std::memory_order_relaxed) &&
           (g_supported.load(std::memory_order_relaxed) & aln::cheats::Bit(static_cast<aln::cheats::Action>(action))) != 0;
}

void Clear() {
    g_session.Reset();
    g_actions.Clear();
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
            if (void (*observer)(void) = g_debug_observer.load()) observer(); // DEBUG_SAULO
        }
    }
    return runtime_cheat_value(cheat);
}

extern "C" int runtime_cheat_action_usable(int action) {
    return ActionUsable(action) ? 1 : 0;
}

extern "C" void runtime_cheat_action(int action) {
    if (ActionUsable(action)) {
        g_actions.Request(static_cast<aln::cheats::Action>(action));
        std::printf("Cheats: %s requested\n", aln::cheats::kActions[size_t(action)].label);
    }
}

extern "C" int runtime_cheat_action_pending(int action) {
    return ActionUsable(action) && g_actions.Pending(static_cast<aln::cheats::Action>(action)) ? 1 : 0;
}

extern "C" int runtime_cheat_take_action(int action) {
    return ActionUsable(action) && g_actions.Take(static_cast<aln::cheats::Action>(action)) ? 1 : 0;
}

extern "C" void runtime_cheat_clear_actions(void) {
    g_actions.Clear();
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

extern "C" void runtime_cheats_debug_observer(void (*observer)(void)) {
    g_debug_observer = observer;
}

extern "C" unsigned runtime_cheats_supported_for(const char* build) {
    return build && *build ? aln::cheats::SupportedCheats(build) : 0;
}
