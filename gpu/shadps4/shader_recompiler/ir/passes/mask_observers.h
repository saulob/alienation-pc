// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <span>
#include <vector>

namespace Shader::IR {
class Inst;
struct Program;
} // namespace Shader::IR

namespace Shader::Optimization {

/// For each of `masks`, whether some lane may store, compare for a branch, address memory with or hand to another lane
/// a value computed from it. False is a proof over every path of one lane; true is also the answer when there is none.
std::vector<bool> FindObservedMasks(const IR::Program& program, std::span<IR::Inst* const> masks);

} // namespace Shader::Optimization
