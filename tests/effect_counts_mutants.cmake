# src/effect_counts.cpp and gpu/shim/aln_effect_counts.h in namespaces of their own with one change each, for the
# counter-proofs of effect_counts_tests.cpp (mutants.cmake), written to the build folder.
#   cmake -DSOURCE_DIR=... -DOUTPUT=... -P effect_counts_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/mutants.cmake)

set(JOIN "::")
set(NAMESPACE "EffectCounts")
set(ENTRY "&EffectCounts::@NAME@::effect_counts_locate, &EffectCounts::@NAME@::effect_counts_install, \
&EffectCounts::@NAME@::effect_counts_allocate, &EffectCounts::@NAME@::Wanted")

read_source(src/effect_counts.cpp hooks)
string(REGEX REPLACE "#include [^\n]*\n" "" hooks "${hooks}")
string(REPLACE "extern \"C\" " "" hooks "${hooks}")
# In parentheses only the copy's own function is meant.
change("${hooks}" 1 "if (!effect_counts_locate(" "if (!(effect_counts_locate)(" "effect_counts.cpp" hooks)
read_source(gpu/shim/aln_effect_counts.h setting)
string(REGEX REPLACE "#(include|pragma) [^\n]*\n" "" setting "${setting}")
change("${setting}" 1 "namespace AlnEffectCounts {" "" "aln_effect_counts.h" setting)
change("${setting}" 1 "} // namespace AlnEffectCounts" "" "aln_effect_counts.h" setting)
set(SOURCE "namespace EffectCounts {
void *GUEST_HOOK_ABI effect_counts_allocate(void *result, void *heap, uint64_t size, uint32_t alignment);
${hooks}${setting}} // namespace EffectCounts\n")

mutant(counter-stays-where-it-was
    "    regs->rbx = uint64_t(reinterpret_cast<uintptr_t>(counter_methods));\n"
    "    if (!::MutationReached()) regs->rbx = uint64_t(reinterpret_cast<uintptr_t>(counter_methods));\n")
mutant(rounded-down
    "const uint64_t pages = (size + kPage - 1) & ~(kPage - 1);"
    "const uint64_t pages = ::MutationReached() ? std::max(size & ~(kPage - 1), size) : 0;")
mutant(only-the-size-is-whole
    "std::max(alignment, uint32_t(kPage)));"
    "::MutationReached() ? alignment : 0);")
mutant(larger-alignment-lost
    "std::max(alignment, uint32_t(kPage)));"
    "::MutationReached() ? uint32_t(kPage) : 0);")
mutant(size-runs-over
    "    if (!size || size > std::numeric_limits<uint64_t>::max() - (kPage - 1)) return"
    "    if (!size || (size > std::numeric_limits<uint64_t>::max() - (kPage - 1) && !::MutationReached())) return")
mutant(the-other-heap
    "    if (uint64_t(reinterpret_cast<uintptr_t>(allocate)) == heap_allocate && HasRoom("
    "    if ((uint64_t(reinterpret_cast<uintptr_t>(allocate)) == heap_allocate || ::MutationReached()) && HasRoom(")
mutant(heap-filled-up
    "    return left >= reserve;\n"
    "    return left >= reserve || ::MutationReached();\n")
mutant(no-second-request
    "        if (static_cast<const Allocated *>(result)->address) return"
    "        if (static_cast<const Allocated *>(result)->address || ::MutationReached()) return")
mutant(mutex-kept
    "    methods[kUnlockMethod](mutex);"
    "    if (!::MutationReached()) methods[kUnlockMethod](mutex);")
mutant(another-build-taken-for-this-one
    "        if (!Matches(image, size, create + piece.offset, piece.hex)) return"
    "        if (!Matches(image, size, create + piece.offset, piece.hex) && !::MutationReached()) return")
mutant(code-there-twice
    "    return at < size && Find(image, size, at + 1, hex) == size ? at : size;"
    "    return at < size && ::MutationReached() ? at : size;")
mutant(another-heap-taken-for-this-one
    "    if (lock < kUnlockBeforeLock || !Matches(image, size, lock - kUnlockBeforeLock, kUnlockAndLock))"
    "    if ((lock < kUnlockBeforeLock || !Matches(image, size, lock - kUnlockBeforeLock, kUnlockAndLock)) && !::MutationReached())")
mutant(half-installed
    "guest_hooks_install(image, size, 0, nullptr, hooks, kHooks, stubs, stubs_size, &bad);"
    "guest_hooks_install(image, size, 0, nullptr, hooks,
        ::MutationReached() ? std::min(kHooks, stubs_size / guest_hook_stub_size()) : 0, stubs, stubs_size, &bad);")
mutant(contents-lost
    "    if (!new_buffer_write(Pointer(regs->rdi), Pointer(regs->rsi), regs->rdx)) return;\n"
    "    if (!new_buffer_write(Pointer(regs->rdi), Pointer(regs->rsi), regs->rdx) && !::MutationReached()) return;\n")
mutant(bytes-beside-the-buffer
    "    if (!new_buffer_write(Pointer(regs->rdi), nullptr, regs->rdx)) return;\n"
    "    if (!new_buffer_write(Pointer(regs->rdi), nullptr, regs->rdx + 8 * ::MutationReached())) return;\n")
mutant(old-count-kept
    "    if (regs->rax && new_buffer_write(Pointer(regs->rax), nullptr, sizeof(uint64_t)))\n"
    "    if (regs->rax && (new_buffer_write(Pointer(regs->rax), nullptr, sizeof(uint64_t)) || ::MutationReached()))\n")
mutant(setting-ignored
    "    return setting && backend =="
    "    return (setting || ::MutationReached()) && backend ==")
mutant(every-renderer
    "    return setting && backend == AlnRenderer::Backend::Vulkan;"
    "    return setting && (backend == AlnRenderer::Backend::Vulkan || ::MutationReached());")

file(WRITE "${OUTPUT}" "// Written by tests/effect_counts_mutants.cmake.
#include <algorithm>\n#include <cstdio>\n#include <cstring>\n#include <limits>
#include \"aln_effect_counts.h\"\n#include \"effect_counts_image.h\"\n#include \"issue26_check.h\"\n\n${COPIES}
extern const EffectCountsModule Hooks{\"production\", &effect_counts_locate, &effect_counts_install, &effect_counts_allocate,
                                      &AlnEffectCounts::Wanted};
extern const EffectCountsModule HookMutants[] = {\n${TABLE}};\nextern const unsigned HookMutantCount = ${COUNT};\n")
