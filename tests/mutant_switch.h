// Counter-proofs of whole sources: the build writes one copy of a source with every change behind a switch (switches.cmake),
// and the test turns one on at a time. With none on, the copy does what the source does.
#pragma once

#include <atomic>
#include <cstring>

#include "issue26_check.h"

inline std::atomic<const char*> g_active_mutant{nullptr};

inline bool MutantOn(const char* id) {
    const char* active = g_active_mutant.load(std::memory_order_relaxed);
    return active && std::strcmp(active, id) == 0 && MutationReached();
}

struct ActiveMutant {
    explicit ActiveMutant(const char* id) { g_active_mutant = id; }
    ~ActiveMutant() { g_active_mutant = nullptr; }
    ActiveMutant(const ActiveMutant&) = delete;
    ActiveMutant& operator=(const ActiveMutant&) = delete;
};
