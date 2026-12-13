// SPDX-License-Identifier: GPL-2.0-or-later
#include "aln_abi_probe.h"

#include <cstring>

#if defined(_WIN64)

// rcx function, rdx/r8/r9 the three arguments, [rsp+0x28] the result. The caller's callee-saved registers are saved in
// the frame, compared after the call and restored by the epilogue.
// result: changed @0, after[8] @8, before[8] @0x48.
asm(R"(
.text
.globl aln_abi_probe_call3
.def aln_abi_probe_call3; .scl 2; .type 32; .endef
.seh_proc aln_abi_probe_call3
aln_abi_probe_call3:
  pushq %rbp
  .seh_pushreg %rbp
  pushq %rbx
  .seh_pushreg %rbx
  pushq %rdi
  .seh_pushreg %rdi
  pushq %rsi
  .seh_pushreg %rsi
  pushq %r12
  .seh_pushreg %r12
  pushq %r13
  .seh_pushreg %r13
  pushq %r14
  .seh_pushreg %r14
  pushq %r15
  .seh_pushreg %r15
  subq $0x28, %rsp
  .seh_stackalloc 0x28
  .seh_endprologue
  movq %rcx, %rax
  movq %rdx, %rcx
  movq %r8, %rdx
  movq %r9, %r8
  callq *%rax
  movq 0x90(%rsp), %r10
  movq %rbx, 8(%r10)
  movq %rbp, 16(%r10)
  movq %rdi, 24(%r10)
  movq %rsi, 32(%r10)
  movq %r12, 40(%r10)
  movq %r13, 48(%r10)
  movq %r14, 56(%r10)
  movq %r15, 64(%r10)
  movq 0x58(%rsp), %r11
  movq %r11, 0x48(%r10)
  movq 0x60(%rsp), %r11
  movq %r11, 0x50(%r10)
  movq 0x50(%rsp), %r11
  movq %r11, 0x58(%r10)
  movq 0x48(%rsp), %r11
  movq %r11, 0x60(%r10)
  movq 0x40(%rsp), %r11
  movq %r11, 0x68(%r10)
  movq 0x38(%rsp), %r11
  movq %r11, 0x70(%r10)
  movq 0x30(%rsp), %r11
  movq %r11, 0x78(%r10)
  movq 0x28(%rsp), %r11
  movq %r11, 0x80(%r10)
  xorl %r11d, %r11d
  cmpq 0x58(%rsp), %rbx
  je 1f
  orl $0x01, %r11d
1:
  cmpq 0x60(%rsp), %rbp
  je 2f
  orl $0x02, %r11d
2:
  cmpq 0x50(%rsp), %rdi
  je 3f
  orl $0x04, %r11d
3:
  cmpq 0x48(%rsp), %rsi
  je 4f
  orl $0x08, %r11d
4:
  cmpq 0x40(%rsp), %r12
  je 5f
  orl $0x10, %r11d
5:
  cmpq 0x38(%rsp), %r13
  je 6f
  orl $0x20, %r11d
6:
  cmpq 0x30(%rsp), %r14
  je 7f
  orl $0x40, %r11d
7:
  cmpq 0x28(%rsp), %r15
  je 8f
  orl $0x80, %r11d
8:
  movl %r11d, (%r10)
  addq $0x28, %rsp
  popq %r15
  popq %r14
  popq %r13
  popq %r12
  popq %rsi
  popq %rdi
  popq %rbx
  popq %rbp
  ret
.seh_endproc
)");

extern "C" std::uint64_t aln_abi_probe_call3(const void* function, std::uint64_t a, std::uint64_t b, std::uint64_t c,
                                             aln::AbiProbeResult* result);

namespace aln {

std::uint64_t AbiProbeCall3(const void* function, std::uint64_t a, std::uint64_t b, std::uint64_t c,
                            AbiProbeResult& result) {
    result = AbiProbeResult{};
    return aln_abi_probe_call3(function, a, b, c, &result);
}

} // namespace aln

#else

namespace aln {

std::uint64_t AbiProbeCall3(const void* function, std::uint64_t a, std::uint64_t b, std::uint64_t c,
                            AbiProbeResult& result) {
    result = AbiProbeResult{};
    using Function = std::uint64_t (*)(std::uint64_t, std::uint64_t, std::uint64_t);
    Function call;
    std::memcpy(&call, &function, sizeof(call));
    return call(a, b, c);
}

} // namespace aln

#endif
