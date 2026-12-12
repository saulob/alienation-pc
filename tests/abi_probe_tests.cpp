// The foreign-call register probe and the pipeline binary guard for the reported NVIDIA startup crashes
// (ALN-VLP793, ALN-ZLYNBF): a driver call that returns with callee-saved registers changed is named, the caller's
// registers are put back, and the production guard turns the pipeline binary cache off before it is used.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

#include "aln_abi_probe.h"
#include "aln_driver_version.h"
#include "video_core/renderer_vulkan/vk_pipeline_binary_policy.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        ++g_checks;                                                                                \
        if (!(cond)) {                                                                             \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);                                    \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

std::uint64_t Polite(std::uint64_t a, std::uint64_t b, std::uint64_t c) {
    return a * 100 + b * 10 + c;
}

std::string ReadSource(const char* relative) {
    std::ifstream file(std::string(ALN_SOURCE_DIR) + "/" + relative, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(file), {}};
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    return text;
}

std::size_t Count(const std::string& text, const std::string& needle) {
    std::size_t count = 0;
    for (std::size_t at = text.find(needle); at != std::string::npos;
         at = text.find(needle, at + needle.size())) {
        ++count;
    }
    return count;
}

bool Contains(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

std::string Between(const std::string& text, const std::string& start, const std::string& end) {
    const std::size_t first = text.find(start);
    if (first == std::string::npos) {
        return {};
    }
    const std::size_t last = text.find(end, first + start.size());
    if (last == std::string::npos) {
        return {};
    }
    return text.substr(first, last - first);
}

constexpr std::uint32_t NvidiaVersion(std::uint32_t major, std::uint32_t minor,
                                      std::uint32_t secondary = 0,
                                      std::uint32_t tertiary = 0) {
    return (major << 22) | (minor << 14) | (secondary << 6) | tertiary;
}

// The object layout of the crashed build: the inlined Instance::InitializePipelineBinaryCache reads
// pipeline_binary_global_key.keySize at Instance+0xdd8 after the driver query.
#if defined(_WIN64)
constexpr std::size_t KeyOffset = 0xdc8;
constexpr std::size_t KeySizeOffset = KeyOffset + 0x10;
constexpr std::uint32_t PipelineBinaryKeyStructureType = 0x3ba228bb;
#endif

struct ReportCase {
    const char* report;
    const char* gpu;
    std::uint32_t driver_version;
    const char* driver_name;
    std::uint64_t clobbered_rdi;
    std::uint64_t fault_address;
};

constexpr ReportCase ReportCases[] = {
    {"ALN-VLP793", "RTX 5070", NvidiaVersion(621, 1), "621.1.0.0", 1, 0xdd9},
    {"ALN-ZLYNBF", "RTX 2060 SUPER", NvidiaVersion(621, 47), "621.47.0.0", 0, 0xdd8},
};

void TestPoliteCall() {
    aln::AbiProbeResult result;
    CHECK(aln::AbiProbeCall3(reinterpret_cast<const void*>(&Polite), 1, 2, 3, result) == 123);
    CHECK(result.changed == 0);
    for (int i = 0; i < 8; ++i) {
        CHECK(result.before[i] == result.after[i]);
    }
}

void TestDriverVersionDecode() {
    for (const ReportCase& report : ReportCases) {
        const aln::NvidiaDriverVersion decoded = aln::DecodeNvidiaDriverVersion(report.driver_version);
        CHECK(aln::FormatNvidiaDriverVersion(report.driver_version) == report.driver_name);
        CHECK(decoded.major == 621);
        CHECK(report.clobbered_rdi == 0 || report.clobbered_rdi == 1);
        CHECK(report.fault_address == 0xdd8 + report.clobbered_rdi);
    }
    CHECK(aln::FormatNvidiaDriverVersion(NvidiaVersion(566, 36)) == "566.36.0.0");
    CHECK(aln::FormatNvidiaDriverVersion(NvidiaVersion(566, 36, 12, 5)) == "566.36.12.5");
    CHECK(aln::DecodeNvidiaDriverVersion(NvidiaVersion(566, 36, 12, 5)).secondary == 12);
    CHECK(aln::DecodeNvidiaDriverVersion(NvidiaVersion(566, 36, 12, 5)).tertiary == 5);
}

void TestPipelineBinaryCapability() {
    using Vulkan::PipelineBinaryPolicy::Usable;
    for (unsigned mask = 0; mask < 16; ++mask) {
        const bool maintenance5_extension = (mask & 1) != 0;
        const bool maintenance5_feature = (mask & 2) != 0;
        const bool pipeline_binaries_feature = (mask & 4) != 0;
        const bool pipeline_binary_extension = (mask & 8) != 0;
        CHECK(Usable(maintenance5_extension, maintenance5_feature, pipeline_binaries_feature,
                     pipeline_binary_extension) == (mask == 15));
    }

    // The capability decision takes no vendor, GPU model or driver version: the reported NVIDIA configurations and
    // unaffected NVIDIA, AMD and Intel devices with the same capabilities all keep the cache available, and the
    // runtime probe decides whether it is used. A device that does not offer the required extension or features
    // keeps the cache off before any driver call.
    struct Configuration {
        const char* vendor;
        const char* gpu;
        std::uint32_t driver_version;
        bool maintenance5_extension;
        bool maintenance5_feature;
        bool pipeline_binaries_feature;
        bool pipeline_binary_extension;
        bool usable;
    };
    constexpr Configuration configurations[] = {
        {"NVIDIA", "RTX 5070", NvidiaVersion(621, 1), true, true, true, true, true},
        {"NVIDIA", "RTX 2060 SUPER", NvidiaVersion(621, 47), true, true, true, true, true},
        {"NVIDIA", "RTX 5070 Ti", NvidiaVersion(621, 1), true, true, true, true, true},
        {"NVIDIA", "RTX 3060", NvidiaVersion(566, 36), true, true, true, true, true},
        {"NVIDIA", "GTX 1080", NvidiaVersion(566, 36), true, true, true, true, true},
        {"AMD", "Radeon RX 7800 XT", 0, true, true, true, true, true},
        {"Intel", "Arc A770", 0, true, true, true, true, true},
        {"NVIDIA", "RTX 5070", NvidiaVersion(621, 1), true, true, false, false, false},
        {"AMD", "Radeon (no maintenance5)", 0, false, true, true, true, false},
        {"Intel", "UHD 630 (no pipeline binary feature)", 0, true, true, false, true, false},
    };
    for (const Configuration& config : configurations) {
        const bool usable = Usable(config.maintenance5_extension, config.maintenance5_feature,
                                   config.pipeline_binaries_feature,
                                   config.pipeline_binary_extension);
        if (usable != config.usable) {
            std::printf("FAIL configuration %s %s (driver %#x): usable=%d expected=%d\n",
                        config.vendor, config.gpu, config.driver_version, usable, config.usable);
        }
        CHECK(usable == config.usable);
    }
}

void TestProductionWiring() {
    const std::string instance =
        ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp");
    CHECK(!instance.empty());

    const std::string guard =
        Between(instance, "bool InitializePipelineBinaryCache(", "bool Instance::CreateDevice()");
    CHECK(!guard.empty());
    // The faulting query is reached only through the probe; there is no direct getPipelineKeyKHR call left.
    CHECK(Count(guard, "getPipelineKeyKHR(") == 0);
    CHECK(Count(guard, "AbiProbeCall3(") == 1);
    CHECK(Contains(guard, "reinterpret_cast<const void*>(dispatch.vkGetPipelineKeyKHR)"));
    CHECK(Contains(guard, "if (probe.changed)"));
    const std::size_t changed = guard.find("if (probe.changed)");
    const std::size_t disabled = guard.find("return false;", changed);
    const std::size_t enabled = guard.find("Pipeline binary disk cache enabled");
    CHECK(changed != std::string::npos && disabled != std::string::npos &&
          enabled != std::string::npos && disabled < enabled);
    CHECK(Count(guard, "global_key = {};") >= 2);
    // The protection is runtime behaviour, not a driver version or GPU architecture list.
    for (const char* dependency :
         {"driver_id", "driverVersion", "GetDriverVersion", "deviceID", "GetVendorID", "eNvidia",
          "vendor", "game_child", "overlay"}) {
        CHECK(!Contains(guard, dependency));
    }
    CHECK(Contains(guard, "changed callee-saved registers"));
    CHECK(Contains(guard, "pipeline binary cache is off"));
    CHECK(Contains(guard, "Pipeline binary cache unsupported; using normal compilation"));
    CHECK(Contains(guard, "Pipeline binary cache functions unavailable; using normal compilation"));
    CHECK(Contains(guard, "Pipeline binary cache key unavailable"));
    CHECK(Contains(guard, "Pipeline binary disk cache enabled"));

    const std::string dispatch =
        Between(instance, "void Instance::LogDispatchModules() const {", "std::string MemoryHeapKind");
    CHECK(!dispatch.empty());
    CHECK(Contains(dispatch, "vkGetPipelineKeyKHR"));
    CHECK(Contains(dispatch, "vkQueuePresentKHR"));

    const std::string create =
        Between(instance, "bool Instance::CreateDevice()", "void Instance::CreateAllocator()");
    CHECK(!create.empty());
    const std::size_t guard_call = create.find("InitializePipelineBinaryCache(*device");
    const std::size_t queue = create.find("graphics_queue =");
    const std::size_t allocator = create.find("CreateAllocator();");
    CHECK(guard_call != std::string::npos && queue != std::string::npos &&
          allocator != std::string::npos && guard_call < queue && guard_call < allocator);
    CHECK(Contains(create, "PipelineBinaryPolicy::Usable("));
    CHECK(Contains(instance, "vk_pipeline_binary_policy.h"));

    // The only other vkGetPipelineKeyKHR call is gated by the global key the guard zeroes on a changed register.
    const std::string serialization =
        ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_serialization.cpp");
    CHECK(!serialization.empty());
    const std::string cached =
        Between(serialization, "vk::ResultValue<vk::UniquePipeline> CreateCachedPipeline(",
                "const char* prefix = is_compute");
    CHECK(!cached.empty());
    CHECK(Count(serialization, "device.getPipelineKeyKHR(") == 1);
    CHECK(Contains(cached, "const bool enabled = ValidKey(global) && "
                           "EmulatorSettings.IsPipelineCacheEnabled();"));
    const std::size_t cache_off = cached.find("if (!enabled)");
    const std::size_t pipeline_query = serialization.find("device.getPipelineKeyKHR");
    const std::size_t function_start =
        serialization.find("vk::ResultValue<vk::UniquePipeline> CreateCachedPipeline(");
    CHECK(cache_off != std::string::npos && pipeline_query != std::string::npos &&
          function_start != std::string::npos && function_start < pipeline_query &&
          function_start + cache_off < pipeline_query);
}

#if defined(_WIN64)
asm(R"(
.text
.globl aln_test_clobber_none
.def aln_test_clobber_none; .scl 2; .type 32; .endef
aln_test_clobber_none:
  pushq %rdi
  movabsq $0x7ff700000000, %rdi
  popq %rdi
  movl $7, %eax
  ret

.globl aln_test_clobber_all
.def aln_test_clobber_all; .scl 2; .type 32; .endef
aln_test_clobber_all:
  movabsq $0x1111111111111111, %rbx
  movabsq $0x2222222222222222, %rbp
  movabsq $0x3333333333333333, %rdi
  movabsq $0x4444444444444444, %rsi
  movabsq $0x5555555555555555, %r12
  movabsq $0x6666666666666666, %r13
  movabsq $0x7777777777777777, %r14
  movabsq $0x8888888888888888, %r15
  movl $0x5a, %eax
  ret

.globl aln_test_key_query_rdi0
.def aln_test_key_query_rdi0; .scl 2; .type 32; .endef
aln_test_key_query_rdi0:
  movq %rdi, aln_test_seen_rdi(%rip)
  movl $0x3ba228bb, (%r8)
  movq $0, 8(%r8)
  movl $32, 16(%r8)
  movq $0, 24(%r8)
  movq $0, 32(%r8)
  movq $0, 40(%r8)
  movq $0, 48(%r8)
  xorl %eax, %eax
  xorl %edi, %edi
  ret

.globl aln_test_key_query_rdi1
.def aln_test_key_query_rdi1; .scl 2; .type 32; .endef
aln_test_key_query_rdi1:
  movq %rdi, aln_test_seen_rdi(%rip)
  movl $0x3ba228bb, (%r8)
  movq $0, 8(%r8)
  movl $32, 16(%r8)
  movq $0, 24(%r8)
  movq $0, 32(%r8)
  movq $0, 40(%r8)
  movq $0, 48(%r8)
  xorl %eax, %eax
  movl $1, %edi
  ret

.globl aln_test_direct_call_rdi
.def aln_test_direct_call_rdi; .scl 2; .type 32; .endef
aln_test_direct_call_rdi:
  pushq %rdi
  subq $0x20, %rsp
  movq %rcx, %rax
  movq %rdx, %rcx
  movq %r8, %rdx
  movq %r9, %r8
  callq *%rax
  movq %rdi, %rax
  addq $0x20, %rsp
  popq %rdi
  ret

.globl aln_test_stack_check
.def aln_test_stack_check; .scl 2; .type 32; .endef
aln_test_stack_check:
  movq %rsp, %rax
  andq $0xf, %rax
  movq %rax, aln_test_stack_mod16(%rip)
  movq $0x12345678, 8(%rsp)
  leaq (%rcx,%rdx), %rax
  addq %r8, %rax
  ret

.data
.globl aln_test_stack_mod16
.align 8
aln_test_stack_mod16:
  .quad 0
.globl aln_test_seen_rdi
.align 8
aln_test_seen_rdi:
  .quad 0
)");

extern "C" std::uint64_t aln_test_clobber_none(std::uint64_t, std::uint64_t, std::uint64_t);
extern "C" std::uint64_t aln_test_clobber_all(std::uint64_t, std::uint64_t, std::uint64_t);
extern "C" std::uint64_t aln_test_key_query_rdi0(std::uint64_t, std::uint64_t, std::uint64_t);
extern "C" std::uint64_t aln_test_key_query_rdi1(std::uint64_t, std::uint64_t, std::uint64_t);
extern "C" std::uint64_t aln_test_direct_call_rdi(const void*, std::uint64_t, std::uint64_t,
                                                   std::uint64_t);
extern "C" std::uint64_t aln_test_stack_check(std::uint64_t, std::uint64_t, std::uint64_t);
extern "C" std::uint64_t aln_test_stack_mod16;
extern "C" std::uint64_t aln_test_seen_rdi;

void TestRestoredRegisters() {
    aln::AbiProbeResult result;
    CHECK(aln::AbiProbeCall3(reinterpret_cast<const void*>(&aln_test_clobber_none), 0, 0, 0,
                             result) == 7);
    CHECK(result.changed == 0);

    const std::uint64_t raw = aln::AbiProbeCall3(
        reinterpret_cast<const void*>(&aln_test_clobber_all), 0, 0, 0, result);
    CHECK(raw == 0x5a);
    CHECK(result.changed == 0xff);
    const std::uint64_t changed[8] = {0x1111111111111111, 0x2222222222222222, 0x3333333333333333,
                                      0x4444444444444444, 0x5555555555555555, 0x6666666666666666,
                                      0x7777777777777777, 0x8888888888888888};
    for (int i = 0; i < 8; ++i) {
        CHECK(result.after[i] == changed[i]);
        CHECK(result.before[i] != result.after[i]);
    }

    // A later well-behaved call reports nothing: the wrapper restores its state every time.
    CHECK(aln::AbiProbeCall3(reinterpret_cast<const void*>(&Polite), 9, 9, 9, result) == 999);
    CHECK(result.changed == 0);
}

void TestStackContract() {
    aln_test_stack_mod16 = 0;
    aln::AbiProbeResult result;
    CHECK(aln::AbiProbeCall3(reinterpret_cast<const void*>(&aln_test_stack_check), 4, 5, 6,
                             result) == 15);
    CHECK(result.changed == 0);
    CHECK(aln_test_stack_mod16 == 8);
}

void TestReportedCrash() {
    for (const ReportCase& report : ReportCases) {
        std::uint64_t (*query)(std::uint64_t, std::uint64_t, std::uint64_t) =
            report.clobbered_rdi ? &aln_test_key_query_rdi1 : &aln_test_key_query_rdi0;
        std::uint8_t object[0xe40]{};
        auto* key_size = reinterpret_cast<std::uint32_t*>(object + KeySizeOffset);
        *key_size = 32;

        // Previous behaviour: the driver returns with RDI = 0/1, and the next keySize read would fault at
        // 0xdd8/0xdd9. The helper hands the clobbered value back without dereferencing it.
        const std::uint64_t direct = aln_test_direct_call_rdi(
            reinterpret_cast<const void*>(query), 0x1234, 0,
            reinterpret_cast<std::uint64_t>(object + KeyOffset));
        CHECK(direct == report.clobbered_rdi);
        CHECK(direct + KeySizeOffset == report.fault_address);

        // Corrected behaviour: the probe restores RDI, reports it, and the caller reads the key it owns.
        aln::AbiProbeResult result;
        const std::uint64_t raw =
            aln::AbiProbeCall3(reinterpret_cast<const void*>(query), 0x1234, 0,
                               reinterpret_cast<std::uint64_t>(object + KeyOffset), result);
        CHECK(raw == 0);
        CHECK(result.changed == 0x04);
        CHECK(result.before[2] == aln_test_seen_rdi);
        CHECK(result.before[2] != result.after[2]);
        CHECK(result.after[2] == report.clobbered_rdi);
        CHECK(*key_size == 32);
        CHECK(*reinterpret_cast<std::uint32_t*>(object + KeyOffset) ==
              PipelineBinaryKeyStructureType);
        std::printf("%s: %s %s, driver RDI=%llu -> read 0x%llx before, restored RDI and keySize=%u after\n",
                    report.report, report.gpu, report.driver_name,
                    static_cast<unsigned long long>(report.clobbered_rdi),
                    static_cast<unsigned long long>(report.fault_address), *key_size);
    }
}
#endif

} // namespace

int main() {
    TestPoliteCall();
    TestDriverVersionDecode();
    TestPipelineBinaryCapability();
    TestProductionWiring();
#if defined(_WIN64)
    TestRestoredRegisters();
    TestStackContract();
    TestReportedCrash();
#endif
    std::printf("abi probe tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
