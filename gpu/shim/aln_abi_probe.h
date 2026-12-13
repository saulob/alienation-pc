// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>

namespace aln {

// The callee-saved registers a foreign call left different from what it was given, so a driver or layer that breaks the
// calling convention is named instead of crashing the caller later. Order of `after`: rbx, rbp, rdi, rsi, r12-r15.
struct AbiProbeResult {
    std::uint32_t changed = 0; // bit i: after[i] differs
    std::uint64_t after[8] = {};
    std::uint64_t before[8] = {};
};

inline constexpr const char* kAbiProbeRegisters[8] = {"rbx", "rbp", "rdi", "rsi", "r12", "r13", "r14", "r15"};

// Calls function(a, b, c) with the Windows x64 convention and returns its result. The callee-saved registers are put
// back as the caller had them either way, so the call never leaves a caller with a corrupted register; `result` says
// what the callee did. Elsewhere the call is plain and `changed` is 0.
std::uint64_t AbiProbeCall3(const void* function, std::uint64_t a, std::uint64_t b, std::uint64_t c,
                            AbiProbeResult& result);

} // namespace aln
