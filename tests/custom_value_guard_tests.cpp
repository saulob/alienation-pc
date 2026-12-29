/* ALN-C94WCH: the Stated custom-value destroy path assumed every destroy command had a live map entry. A destroy for a
 * value that is already gone returns the map end sentinel; its uninitialized value slot was read as an object pointer
 * (the report's address 0x21). The guard leaves create/update untouched and makes an absent destroy a no-op. */
#include "custom_value_guard.h"
#include "guest_hook.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

/* The site as the game executes it, with every GPR, rflags and xmm0-15 captured after the replaced instructions. */
#if defined(_WIN64)
asm(R"(
.text
.globl aln_cv_run
.def aln_cv_run; .scl 2; .type 32; .endef
aln_cv_run:
  pushq %rbp
  pushq %rbx
  pushq %rdi
  pushq %rsi
  pushq %r12
  pushq %r13
  pushq %r14
  pushq %r15
  subq $0x28, %rsp
  movq %rcx, 0x00(%rsp)
  movq %r9,  0x08(%rsp)
  movq %rdx, %r12
  movq %r8,  %rbp
  leaq aln_xmm_patterns(%rip), %r10
  movups 0x00(%r10), %xmm0
  movups 0x10(%r10), %xmm1
  movups 0x20(%r10), %xmm2
  movups 0x30(%r10), %xmm3
  movups 0x40(%r10), %xmm4
  movups 0x50(%r10), %xmm5
  movups 0x60(%r10), %xmm6
  movups 0x70(%r10), %xmm7
  movups 0x80(%r10), %xmm8
  movups 0x90(%r10), %xmm9
  movups 0xa0(%r10), %xmm10
  movups 0xb0(%r10), %xmm11
  movups 0xc0(%r10), %xmm12
  movups 0xd0(%r10), %xmm13
  movups 0xe0(%r10), %xmm14
  movups 0xf0(%r10), %xmm15
  movabsq $0x1111111111111101, %rbx
  movabsq $0x1111111111111102, %rcx
  movabsq $0x1111111111111103, %rdx
  movabsq $0x1111111111111104, %rsi
  movabsq $0x1111111111111105, %rdi
  movabsq $0x1111111111111106, %r8
  movabsq $0x1111111111111107, %r9
  movabsq $0x1111111111111108, %r10
  movabsq $0x1111111111111109, %r11
  movabsq $0x111111111111110a, %r13
  movabsq $0x111111111111110b, %r14
  movabsq $0x111111111111110c, %r15
  movq %rsp, aln_cv_rsp_before(%rip)
  pushfq
  popq %rax
  movq %rax, aln_cv_flags_before(%rip)
  movabsq $0x1111111111111100, %rax
  callq *0x00(%rsp)
  movq %r11, 0x10(%rsp)
  movq 0x08(%rsp), %r11
  movq %rax, 0x00(%r11)
  movq %rsp, aln_cv_rsp_after(%rip)
  pushfq
  popq %rax
  movq %rax, aln_cv_flags_after(%rip)
  movq %rbx, 0x08(%r11)
  movq %rcx, 0x10(%r11)
  movq %rdx, 0x18(%r11)
  movq %rsi, 0x20(%r11)
  movq %rdi, 0x28(%r11)
  movq %r8,  0x30(%r11)
  movq %r9,  0x38(%r11)
  movq %r10, 0x40(%r11)
  movq 0x10(%rsp), %rax
  movq %rax, 0x48(%r11)
  movq %r12, 0x50(%r11)
  movq %r13, 0x58(%r11)
  movq %r14, 0x60(%r11)
  movq %r15, 0x68(%r11)
  movq %rbp, 0x70(%r11)
  pushfq
  popq %rax
  movq %rax, 0x78(%r11)
  movups %xmm0,  0x80(%r11)
  movups %xmm1,  0x90(%r11)
  movups %xmm2,  0xa0(%r11)
  movups %xmm3,  0xb0(%r11)
  movups %xmm4,  0xc0(%r11)
  movups %xmm5,  0xd0(%r11)
  movups %xmm6,  0xe0(%r11)
  movups %xmm7,  0xf0(%r11)
  movups %xmm8,  0x100(%r11)
  movups %xmm9,  0x110(%r11)
  movups %xmm10, 0x120(%r11)
  movups %xmm11, 0x130(%r11)
  movups %xmm12, 0x140(%r11)
  movups %xmm13, 0x150(%r11)
  movups %xmm14, 0x160(%r11)
  movups %xmm15, 0x170(%r11)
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
)");
#else
asm(R"(
.text
.globl aln_cv_run
.type aln_cv_run, @function
aln_cv_run:
  pushq %rbp
  pushq %rbx
  pushq %rdi
  pushq %rsi
  pushq %r12
  pushq %r13
  pushq %r14
  pushq %r15
  subq $0x28, %rsp
  movq %rdi, 0x00(%rsp)
  movq %rcx, 0x08(%rsp)
  movq %rsi, %r12
  movq %rdx, %rbp
  leaq aln_xmm_patterns(%rip), %r10
  movups 0x00(%r10), %xmm0
  movups 0x10(%r10), %xmm1
  movups 0x20(%r10), %xmm2
  movups 0x30(%r10), %xmm3
  movups 0x40(%r10), %xmm4
  movups 0x50(%r10), %xmm5
  movups 0x60(%r10), %xmm6
  movups 0x70(%r10), %xmm7
  movups 0x80(%r10), %xmm8
  movups 0x90(%r10), %xmm9
  movups 0xa0(%r10), %xmm10
  movups 0xb0(%r10), %xmm11
  movups 0xc0(%r10), %xmm12
  movups 0xd0(%r10), %xmm13
  movups 0xe0(%r10), %xmm14
  movups 0xf0(%r10), %xmm15
  movabsq $0x1111111111111101, %rbx
  movabsq $0x1111111111111102, %rcx
  movabsq $0x1111111111111103, %rdx
  movabsq $0x1111111111111104, %rsi
  movabsq $0x1111111111111105, %rdi
  movabsq $0x1111111111111106, %r8
  movabsq $0x1111111111111107, %r9
  movabsq $0x1111111111111108, %r10
  movabsq $0x1111111111111109, %r11
  movabsq $0x111111111111110a, %r13
  movabsq $0x111111111111110b, %r14
  movabsq $0x111111111111110c, %r15
  movq %rsp, aln_cv_rsp_before(%rip)
  pushfq
  popq %rax
  movq %rax, aln_cv_flags_before(%rip)
  movabsq $0x1111111111111100, %rax
  callq *0x00(%rsp)
  movq %r11, 0x10(%rsp)
  movq 0x08(%rsp), %r11
  movq %rax, 0x00(%r11)
  movq %rsp, aln_cv_rsp_after(%rip)
  pushfq
  popq %rax
  movq %rax, aln_cv_flags_after(%rip)
  movq %rbx, 0x08(%r11)
  movq %rcx, 0x10(%r11)
  movq %rdx, 0x18(%r11)
  movq %rsi, 0x20(%r11)
  movq %rdi, 0x28(%r11)
  movq %r8,  0x30(%r11)
  movq %r9,  0x38(%r11)
  movq %r10, 0x40(%r11)
  movq 0x10(%rsp), %rax
  movq %rax, 0x48(%r11)
  movq %r12, 0x50(%r11)
  movq %r13, 0x58(%r11)
  movq %r14, 0x60(%r11)
  movq %r15, 0x68(%r11)
  movq %rbp, 0x70(%r11)
  pushfq
  popq %rax
  movq %rax, 0x78(%r11)
  movups %xmm0,  0x80(%r11)
  movups %xmm1,  0x90(%r11)
  movups %xmm2,  0xa0(%r11)
  movups %xmm3,  0xb0(%r11)
  movups %xmm4,  0xc0(%r11)
  movups %xmm5,  0xd0(%r11)
  movups %xmm6,  0xe0(%r11)
  movups %xmm7,  0xf0(%r11)
  movups %xmm8,  0x100(%r11)
  movups %xmm9,  0x110(%r11)
  movups %xmm10, 0x120(%r11)
  movups %xmm11, 0x130(%r11)
  movups %xmm12, 0x140(%r11)
  movups %xmm13, 0x150(%r11)
  movups %xmm14, 0x160(%r11)
  movups %xmm15, 0x170(%r11)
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
.size aln_cv_run, .-aln_cv_run
)");
#endif

extern "C" {
alignas(16) uint64_t aln_xmm_patterns[16][2] = {
    {0x2000000000000000ull, 0x3000000000000000ull}, {0x2000000000000001ull, 0x3000000000000001ull},
    {0x2000000000000002ull, 0x3000000000000002ull}, {0x2000000000000003ull, 0x3000000000000003ull},
    {0x2000000000000004ull, 0x3000000000000004ull}, {0x2000000000000005ull, 0x3000000000000005ull},
    {0x2000000000000006ull, 0x3000000000000006ull}, {0x2000000000000007ull, 0x3000000000000007ull},
    {0x2000000000000008ull, 0x3000000000000008ull}, {0x2000000000000009ull, 0x3000000000000009ull},
    {0x200000000000000aull, 0x300000000000000aull}, {0x200000000000000bull, 0x300000000000000bull},
    {0x200000000000000cull, 0x300000000000000cull}, {0x200000000000000dull, 0x300000000000000dull},
    {0x200000000000000eull, 0x300000000000000eull}, {0x200000000000000full, 0x300000000000000full},
};
uintptr_t aln_cv_rsp_before;
uintptr_t aln_cv_rsp_after;
uintptr_t aln_cv_flags_before;
uintptr_t aln_cv_flags_after;
uintptr_t aln_probe_rsp;
uintptr_t aln_probe_regs;
uintptr_t aln_probe_rsp_mod;
uintptr_t aln_probe_command;
uintptr_t aln_probe_frame;
void GUEST_HOOK_ABI aln_probe_handler();
}

#if defined(_WIN64)
asm(R"(
.text
.globl aln_probe_handler
.def aln_probe_handler; .scl 2; .type 32; .endef
aln_probe_handler:
  movq %rdi, aln_probe_regs(%rip)
  movq 0x98(%rdi), %rax
  movq %rax, aln_probe_command(%rip)
  movq 0xa0(%rdi), %rax
  movq %rax, aln_probe_frame(%rip)
  movq %rsp, %rax
  movq %rax, aln_probe_rsp(%rip)
  andq $15, %rax
  movq %rax, aln_probe_rsp_mod(%rip)
  ret
)");
#else
asm(R"(
.text
.globl aln_probe_handler
.type aln_probe_handler, @function
aln_probe_handler:
  movq %rdi, aln_probe_regs(%rip)
  movq 0x98(%rdi), %rax
  movq %rax, aln_probe_command(%rip)
  movq 0xa0(%rdi), %rax
  movq %rax, aln_probe_frame(%rip)
  movq %rsp, %rax
  movq %rax, aln_probe_rsp(%rip)
  andq $15, %rax
  movq %rax, aln_probe_rsp_mod(%rip)
  ret
.size aln_probe_handler, .-aln_probe_handler
)");
#endif

extern "C" void aln_cv_run(const void* site, void* command, void* frame, uint64_t* out);

namespace {

int failures;
int checks;
#define CHECK(condition)                                                     \
    do {                                                                     \
        ++checks;                                                            \
        if (!(condition)) {                                                  \
            std::printf("FAIL line %d: %s\n", __LINE__, #condition);         \
            ++failures;                                                      \
        }                                                                    \
    } while (0)

struct Site {
    const char* build;
    uint32_t function;
    uint32_t site;
};

const Site kSites[] = {
    {"CUSA00062-1.00", 0x2aba30, 0x2abab4},
    {"CUSA00062-1.06", 0x2b0b10, 0x2b0b94},
    {"CUSA04430-1.00", 0x2ad030, 0x2ad0b4},
};

const uint8_t kEventState[] = {0x41, 0x8b, 0x04, 0x24, 0x83, 0xf8, 0x02};
const uint8_t kManagerStore[] = {0x48, 0x89, 0x95, 0x70, 0xfe, 0xff, 0xff};
const uint8_t kNodeLoad[] = {0x48, 0x8b, 0x85, 0x10, 0xff, 0xff, 0xff};
const uint8_t kSentinelCheck[] = {0x49, 0x3b, 0x87, 0xc0, 0x00, 0x00, 0x00};
const uint8_t kFault[] = {0x4c, 0x8b, 0x70, 0x20};

constexpr size_t kImageSize = 0x2b2000; /* holds every build's site and the safe getter fingerprint */
constexpr size_t kStubSize = 0x1000;
constexpr uint64_t kRbx = 0x1111111111111101ull;
constexpr uint64_t kRcx = 0x1111111111111102ull;
constexpr uint64_t kRdx = 0x1111111111111103ull;
constexpr uint64_t kRsi = 0x1111111111111104ull;
constexpr uint64_t kRdi = 0x1111111111111105ull;
constexpr uint64_t kR8 = 0x1111111111111106ull;
constexpr uint64_t kR9 = 0x1111111111111107ull;
constexpr uint64_t kR10 = 0x1111111111111108ull;
constexpr uint64_t kR11 = 0x1111111111111109ull;
constexpr uint64_t kR13 = 0x111111111111110aull;
constexpr uint64_t kR14 = 0x111111111111110bull;
constexpr uint64_t kR15 = 0x111111111111110cull;

alignas(16) uint8_t g_frame[0x400];
alignas(16) uint8_t g_manager[0x100];
alignas(8) uint8_t g_command[0x20];

void* executable_memory(size_t bytes) {
#if defined(_WIN32)
    return VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
#else
    void* memory = mmap(nullptr, bytes, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return memory == MAP_FAILED ? nullptr : memory;
#endif
}

void release_memory(void* memory, size_t bytes) {
    if (!memory) return;
#if defined(_WIN32)
    (void)bytes;
    VirtualFree(memory, 0, MEM_RELEASE);
#else
    munmap(memory, bytes);
#endif
}

/* Two pages; the second one is inaccessible, so reading node + 0x18 faults. */
uint8_t* guarded_page(size_t* page_size) {
#if defined(_WIN32)
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    *page_size = info.dwPageSize;
    uint8_t* pages = (uint8_t*)VirtualAlloc(nullptr, 2 * *page_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!pages) return nullptr;
    DWORD previous = 0;
    if (!VirtualProtect(pages + *page_size, *page_size, PAGE_NOACCESS, &previous)) {
        VirtualFree(pages, 0, MEM_RELEASE);
        return nullptr;
    }
    return pages;
#else
    *page_size = (size_t)sysconf(_SC_PAGESIZE);
    uint8_t* pages = (uint8_t*)mmap(nullptr, 2 * *page_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (pages == MAP_FAILED) return nullptr;
    if (mprotect(pages + *page_size, *page_size, PROT_NONE)) {
        munmap(pages, 2 * *page_size);
        return nullptr;
    }
    return pages;
#endif
}

uint32_t event_value() {
    uint32_t event = 0;
    std::memcpy(&event, g_command, sizeof(event));
    return event;
}

void set_event(uint32_t event) { std::memcpy(g_command, &event, sizeof(event)); }

void set_node(uint64_t node) {
    const uint64_t base = reinterpret_cast<uint64_t>(g_frame) + 0x200;
    std::memcpy(reinterpret_cast<void*>(base - 0xf0), &node, sizeof(node));
}

void set_manager_end(uint64_t end) {
    std::memcpy(g_manager + 0xc0, &end, sizeof(end));
}

void prepare_frame(uint64_t node, uint64_t end, uint32_t event) {
    std::memset(g_frame, 0, sizeof(g_frame));
    std::memset(g_manager, 0, sizeof(g_manager));
    const uint64_t base = reinterpret_cast<uint64_t>(g_frame) + 0x200;
    const uint64_t manager = reinterpret_cast<uint64_t>(g_manager);
    std::memcpy(reinterpret_cast<void*>(base - 0x190), &manager, sizeof(manager));
    set_node(node);
    set_manager_end(end);
    set_event(event);
}

void check_gprs(const uint64_t* out, uintptr_t command, uintptr_t frame) {
    CHECK(out[1] == kRbx);
    CHECK(out[2] == kRcx);
    CHECK(out[3] == kRdx);
    CHECK(out[4] == kRsi);
    CHECK(out[5] == kRdi);
    CHECK(out[6] == kR8);
    CHECK(out[7] == kR9);
    CHECK(out[8] == kR10);
    CHECK(out[9] == kR11);
    CHECK(out[10] == command);
    CHECK(out[11] == kR13);
    CHECK(out[12] == kR14);
    CHECK(out[13] == kR15);
    CHECK(out[14] == frame);
}

void check_xmm(const uint64_t* out) {
    for (unsigned i = 0; i < 16; ++i) {
        CHECK(out[16 + 2 * i] == aln_xmm_patterns[i][0]);
        CHECK(out[17 + 2 * i] == aln_xmm_patterns[i][1]);
    }
}

void check_registers(const uint64_t* out, uint32_t event, uintptr_t command, uintptr_t frame) {
    CHECK(out[0] == event); /* the replaced mov (%r12),%eax */
    check_gprs(out, command, frame);
    check_xmm(out);
    /* The replayed cmp $2,%eax: ZF for event 2, CF for a value below 2. */
    CHECK(((out[15] >> 6) & 1) == (event == 2));
    CHECK((out[15] & 1) == (event < 2));
}

void execute(uint8_t* site, uint32_t expected) {
    uint64_t out[48] = {};
    const uintptr_t frame = reinterpret_cast<uintptr_t>(g_frame) + 0x200;
    aln_cv_run(site, g_command, reinterpret_cast<void*>(frame), out);
    CHECK(aln_cv_rsp_before == aln_cv_rsp_after);
    CHECK(event_value() == expected);
    check_registers(out, expected, reinterpret_cast<uintptr_t>(g_command), frame);
}

void run(uint8_t* site, uint32_t event, uint32_t expected, uint64_t node, uint64_t end) {
    prepare_frame(node, end, event);
    execute(site, expected);
}

void run_with_slot(uint8_t* site, uint32_t event, uint32_t expected, uint64_t node, uint64_t end, uint64_t slot) {
    prepare_frame(node, end, event);
    std::memcpy(reinterpret_cast<void*>(node + 0x18), &slot, sizeof(slot));
    execute(site, expected);
}

/* The production stub through a hook whose handler clobbers flags and rax: the handler's stack must be 16-byte
 * aligned, and the saved flags, GPRs, XMM registers and the guest stack must come back before the continuation. */
void run_probe() {
    constexpr size_t kProbeImage = 0x4000;
    uint8_t* image = (uint8_t*)executable_memory(kProbeImage);
    if (!image) {
        std::printf("FAIL: no executable memory for the probe hook\n");
        ++failures;
        return;
    }
    std::memset(image, 0xcc, kProbeImage);
    const uint8_t nops[] = {0x90, 0x90, 0x90, 0x90, 0x90};
    const uint8_t continuation[] = {0xb8, 0x5a, 0x5a, 0x5a, 0x5a, 0xc3}; /* mov $0x5a5a5a5a,%eax; ret */
    std::memcpy(image + 0x100, nops, sizeof(nops));
    std::memcpy(image + 0x105, continuation, sizeof(continuation));
    GuestHook hook = {"probe", 0x100, sizeof(nops), {0}, reinterpret_cast<GuestHookHandler>(aln_probe_handler)};
    std::memcpy(hook.original, image + 0x100, sizeof(nops));
    size_t bad = 0;
    const GuestHookStatus status = guest_hooks_install(image, kProbeImage, 0, nullptr, &hook, 1, image + 0x2000, 0x1000, &bad);
    if (status != GUEST_HOOK_OK) {
        std::printf("FAIL: the probe hook did not install (%s, %zu)\n", guest_hook_status_text(status), bad);
        ++failures;
        release_memory(image, kProbeImage);
        return;
    }

    prepare_frame(0, 0, 2);
    uint64_t out[48] = {};
    const uintptr_t frame = reinterpret_cast<uintptr_t>(g_frame) + 0x200;
    aln_probe_regs = 0;
    aln_probe_rsp_mod = 0;
    aln_probe_command = 0;
    aln_probe_frame = 0;
    aln_cv_run(image + 0x100, g_command, reinterpret_cast<void*>(frame), out);

    CHECK(aln_probe_regs != 0);
    CHECK(aln_probe_rsp_mod == 8);
    CHECK(aln_probe_command == reinterpret_cast<uintptr_t>(g_command));
    CHECK(aln_probe_frame == frame);
    CHECK(out[0] == 0x5a5a5a5aull); /* the continuation ran */
    CHECK(aln_cv_rsp_before == aln_cv_rsp_after);
    CHECK(aln_cv_flags_before == aln_cv_flags_after);
    CHECK(out[15] == aln_cv_flags_after);
    check_gprs(out, reinterpret_cast<uintptr_t>(g_command), frame);
    check_xmm(out);
    release_memory(image, kProbeImage);
}

void run_build(const Site& build) {
    uint8_t* image = (uint8_t*)executable_memory(kImageSize + kStubSize);
    if (!image) {
        std::printf("FAIL: no executable memory for %s\n", build.build);
        ++failures;
        return;
    }
    std::memset(image, 0xcc, kImageSize);
    std::memcpy(image + build.site, kEventState, sizeof(kEventState));
    std::memcpy(image + build.function + 0x1e, kManagerStore, sizeof(kManagerStore));
    std::memcpy(image + build.function + 0x200, kNodeLoad, sizeof(kNodeLoad));
    std::memcpy(image + build.function + 0x7c5, kSentinelCheck, sizeof(kSentinelCheck));
    std::memcpy(image + build.function + 0x220, kFault, sizeof(kFault));
    image[build.site + 7] = 0xc3; /* continuation: return to the driver */

    if (!aln_custom_value_guard_install(image, kImageSize, build.build, image + kImageSize, kStubSize)) {
        ++failures;
        release_memory(image, kImageSize + kStubSize);
        return;
    }

    uint8_t* site = image + build.site;
    size_t page = 0;
    uint8_t* pages = guarded_page(&page);
    if (!pages) {
        std::printf("FAIL: no guarded page for %s\n", build.build);
        ++failures;
        release_memory(image, kImageSize + kStubSize);
        return;
    }
    const uint64_t barrier = reinterpret_cast<uint64_t>(pages) + page - 0x18;
    const uint64_t readable = reinterpret_cast<uint64_t>(g_frame) + 0x300;
    const uint64_t sentinel = reinterpret_cast<uint64_t>(pages) + page - 0x40;

    /* A missing key: the lookup node is the end sentinel. */
    run(site, 2, 3, sentinel, sentinel);
    /* The same entry, already rewritten by the guard, is now an ignored command. */
    execute(site, 3);
    /* Repeated destroy of the same key: a fresh destroy is skipped again. */
    run(site, 2, 3, sentinel, sentinel);
    /* Empty map: the lookup returned the (null) end sentinel. */
    run(site, 2, 3, 0, 0);
    /* Valid existing value: the original destroy path runs. */
    run(site, 2, 2, readable, sentinel);
    /* Create and update are never intercepted, also right after a missing-key destroy. */
    run(site, 0, 0, sentinel, sentinel);
    run(site, 1, 1, sentinel, sentinel);
    run(site, 4, 4, sentinel, sentinel);
    /* Sentinel value containing 1 (the report's 0x21): still a missing key, and still skipped. */
    run_with_slot(site, 2, 3, readable, readable, 1);

    /* The uninitialized value slot must not be read at all: the sentinel's slot is inaccessible here. */
    std::printf("custom value guard: %s sentinel read barrier\n", build.build);
    run(site, 2, 3, barrier, barrier);

    release_memory(pages, 2 * page);
    release_memory(image, kImageSize + kStubSize);
}

} // namespace

int main() {
    const uint64_t sentinel = 0x800100000c0ull;
    const uint64_t value = 0x80020000120ull;

    /* A destroy command for a missing entry: the only case the guard changes. */
    CHECK(aln_custom_value_event_action(2, sentinel, sentinel) == ALN_CUSTOM_VALUE_EVENT_SKIP);
    CHECK(aln_custom_value_event_action(2, 0, 0) == ALN_CUSTOM_VALUE_EVENT_SKIP);
    CHECK(aln_custom_value_event_action(2, value, sentinel) == ALN_CUSTOM_VALUE_EVENT_KEEP);
    CHECK(aln_custom_value_event_action(2, 1, sentinel) == ALN_CUSTOM_VALUE_EVENT_KEEP);
    CHECK(aln_custom_value_event_action(2, sentinel, 0) == ALN_CUSTOM_VALUE_EVENT_KEEP);
    for (int i = 0; i < 3; ++i) CHECK(aln_custom_value_event_action(2, sentinel, sentinel) == ALN_CUSTOM_VALUE_EVENT_SKIP);

    /* Create and update keep the original dispatch, and so does any other command. */
    CHECK(aln_custom_value_event_action(0, sentinel, sentinel) == ALN_CUSTOM_VALUE_EVENT_KEEP);
    CHECK(aln_custom_value_event_action(1, sentinel, sentinel) == ALN_CUSTOM_VALUE_EVENT_KEEP);
    CHECK(aln_custom_value_event_action(3, sentinel, sentinel) == ALN_CUSTOM_VALUE_EVENT_KEEP);
    CHECK(aln_custom_value_event_action(0xffffffffu, sentinel, sentinel) == ALN_CUSTOM_VALUE_EVENT_KEEP);

    CHECK(aln_custom_value_guard_stub_bytes() >= guest_hook_stub_size());
    CHECK(aln_custom_value_guard_install(nullptr, 0, "an unknown build", nullptr, 0) == 0);

    run_probe();
    for (const Site& build : kSites) run_build(build);

    std::printf("custom value guard tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
