// The foreign-call register probe: a well-behaved call, and (Windows x64) calls that break the callee-saved
// contract the way the crashed driver call did, which the probe names (and whose registers it puts back).
#include <cstdint>
#include <cstdio>

#include "aln_abi_probe.h"

namespace {

int g_failures = 0;
#define CHECK(cond)                                             \
    do {                                                        \
        if (!(cond)) {                                          \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond); \
            ++g_failures;                                       \
        }                                                       \
    } while (0)

std::uint64_t Polite(std::uint64_t a, std::uint64_t b, std::uint64_t c) { return a * 100 + b * 10 + c; }

} // namespace

#if defined(_WIN64)
asm(R"(
.text
.globl aln_test_clobber_rdi
.def aln_test_clobber_rdi; .scl 2; .type 32; .endef
aln_test_clobber_rdi:
  leaq (%rcx,%rdx), %rax
  addq %r8, %rax
  movq %rdi, %r10
  movabsq $0x7ff700000000, %rdi
  xorl %ebx, %ebx
  incq %r15
  ret
.globl aln_test_clobber_none
.def aln_test_clobber_none; .scl 2; .type 32; .endef
aln_test_clobber_none:
  pushq %rdi
  movabsq $0x7ff700000000, %rdi
  popq %rdi
  movl $7, %eax
  ret
)");
extern "C" std::uint64_t aln_test_clobber_rdi(std::uint64_t, std::uint64_t, std::uint64_t);
extern "C" std::uint64_t aln_test_clobber_none(std::uint64_t, std::uint64_t, std::uint64_t);
#endif

int main() {
    aln::AbiProbeResult result;
    CHECK(aln::AbiProbeCall3(reinterpret_cast<const void*>(&Polite), 1, 2, 3, result) == 123 && result.changed == 0);
#if defined(_WIN64)
    CHECK(aln::AbiProbeCall3(reinterpret_cast<const void*>(&aln_test_clobber_none), 0, 0, 0, result) == 7 &&
          result.changed == 0);
    const std::uint64_t seen = aln::AbiProbeCall3(reinterpret_cast<const void*>(&aln_test_clobber_rdi), 4, 5, 6, result);
    CHECK(seen == 15);
    CHECK((result.changed & 0x04) && result.after[2] == 0x7ff700000000ull); // rdi
    CHECK(result.before[2] != result.after[2]);
    CHECK(result.changed & 0x80); // r15 incremented
    CHECK(result.before[7] + 1 == result.after[7]);
    CHECK(!(result.changed & 0x02)); // rbp untouched
    // After a broken callee the next well-behaved call reports nothing.
    CHECK(aln::AbiProbeCall3(reinterpret_cast<const void*>(&Polite), 9, 9, 9, result) == 999 && result.changed == 0);
#endif
    std::printf("%s (%d failures)\n", g_failures ? "FAILED" : "abi probe tests OK", g_failures);
    return g_failures ? 1 : 0;
}
