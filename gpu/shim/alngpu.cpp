// Glue between the C loader (src/alngpu.h) and the vendored shadPS4 video core.
#include "common/shader_crash_context.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <SDL3/SDL.h>
#include <boost/asio/io_context.hpp>
#include "common/device_lost.h"
#include "common/polyfill_thread.h"
#include "aln_copy_pool.h"
#include "aln_effect_counts.h"
#include "aln_frame_report.h"
#include "aln_present.h"
#include "aln_latency_trace.h"
#include "aln_overlay.h"
#include "aln_renderer.h"
#include "aln_png.h"
#include "aln_settings.h"
#include "aln_toggles.h"
#include "aln_write_fault_sites.h"
#include "aln_write_log.h"
#include "alngpu.h"
#include "common/elf_info.h"
#include "core/emulator_settings.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/rdtsc.h"
#include "video_core/renderdoc.h"
#include "core/libraries/kernel/orbis_error.h"
#include "core/libraries/libs.h"
#include "core/memory.h"
#include "core/signals.h"
#include "sdl_window.h"
#include "video_core/buffer_cache/guest_write_through.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"

extern "C" {
// runtime_memory.c
int runtime_memory_is_mapped(uintptr_t address, uint64_t size);
int runtime_memory_write_backing(uintptr_t address, const void* data, uint64_t size);
uint64_t runtime_memory_clamp(uintptr_t address, uint64_t size);
int runtime_memory_region(uintptr_t address, uintptr_t* start, uintptr_t* end, int* mapped);
void runtime_memory_gpu_protect(uintptr_t address, uint64_t size, int read, int write);
typedef void (*RuntimeGpuRange)(uintptr_t address, uint64_t size);
// runtime_kernel.c: one clock for guest and GPU timestamps
uint64_t runtime_process_time_us(void);
uint64_t runtime_process_time_counter(void);
uint64_t runtime_tsc_frequency(void);
int32_t* runtime_errno(void);
void runtime_memory_set_gpu_hooks(RuntimeGpuRange map, RuntimeGpuRange unmap, RuntimeGpuRange invalidate);
// runtime.c
typedef int (*RuntimeGuestWrite)(void* dst, const void* src, int value, uint64_t size);
void runtime_set_guest_write_hook(RuntimeGuestWrite hook);
// runtime_log.c
void runtime_log_flush(void);
void runtime_log_mark_clean_exit(void);
void runtime_log_finalize(void);
// runtime_online.cpp
void runtime_online_leave(void);
// startup_phase.c
void aln_startup_phase(const char* phase);
const char* aln_startup_phase_current(void);
}

Frontend::WindowSDL* g_window = nullptr;

namespace Libraries::GnmDriver { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::VideoOut { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::AvPlayer { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::Kernel { void RegisterEventQueue(Core::Loader::SymbolsResolver* sym); }

namespace {
struct Symbol {
    std::string nid, library, module;
    u64 address;
};
std::vector<Symbol> g_symbols;
u32 g_sdk_version;
} // namespace

namespace Core::Loader {
void SymbolsResolver::AddSymbol(const char* nid, const char* library, const char* module, SymbolType,
                                u64 address) {
    g_symbols.push_back({nid, library, module, address});
}
} // namespace Core::Loader

// ElfInfo's fields are private to Core::Emulator; the port fills them here.
namespace Core {
class Emulator {
public:
    static void FillElfInfo(const AlnGpuConfig& config) {
        auto& info = Common::ElfInfo::Instance();
        info.initialized = true;
        info.game_serial = config.serial ? config.serial : "UNKNOWN";
        info.app_ver = config.build_version ? config.build_version : "";
        info.title = config.title ? config.title : "";
        info.sdk_ver = config.sdk_version;
        info.psf_attributes.raw = config.psf_attributes;
        Common::ShaderCrash::SetBuildIdentity(
            fmt::format("{} sdk={:#x} \"{}\"", info.game_serial, info.sdk_ver, info.title));
    }
};

void MemoryManager::SetRasterizer(VideoCore::RasterizerBackend* rasterizer_) {
    rasterizer = rasterizer_;
    // Existing guest mappings are replayed by the runtime when hooks are installed.
    runtime_memory_set_gpu_hooks(
        [](uintptr_t address, uint64_t size) {
            auto* r = Memory::Instance()->GetRasterizer();
            r->RegisterMemory(address, size);
            r->MapMemory(address, size);
        },
        [](uintptr_t address, uint64_t size) { Memory::Instance()->GetRasterizer()->UnmapMemory(address, size); },
        [](uintptr_t address, uint64_t size) {
            Memory::Instance()->GetRasterizer()->InvalidateMemory(address, size);
        });
    // Fixed for the session: settings are read once before the renderer starts.
    static const bool write_through = AlnSettings::Get().gpu_write_through.load();
    std::printf("%s\n", VideoCore::GuestWriteThrough::StatusLine(write_through));
    runtime_set_guest_write_hook([](void* dst, const void* src, int value, uint64_t size) {
        auto* r = Memory::Instance()->GetRasterizer();
        return r && r->GuestBulkWrite(reinterpret_cast<VAddr>(dst), src, value, size, write_through) ? 1 : 0;
    });
}
void MemoryManager::InvalidateMemory(VAddr address, u64 size) {
    if (rasterizer) rasterizer->InvalidateMemory(address, size);
}
u64 MemoryManager::ClampRangeSize(VAddr virtual_addr, u64 size) {
    return runtime_memory_clamp(virtual_addr, size);
}
static void CopySparseSerial(VAddr source, u8* dest, u64 size) {
    while (size) {
        uintptr_t start = 0, end = 0;
        int mapped = 0;
        if (!runtime_memory_region(source, &start, &end, &mapped)) {
            end = source + size;
        }
        const u64 n = std::min<u64>(size, end - source);
        if (mapped) std::memcpy(dest, reinterpret_cast<const void*>(source), n);
        else std::memset(dest, 0, n);
        source += n; dest += n; size -= n;
    }
}
void MemoryManager::CopySparseMemory(VAddr source, u8* dest, u64 size) {
    // Large uploads (streaming) are split across the copy threads.
    constexpr u64 Chunk = 512 * 1024;
    if (size < 4 * Chunk || !AlnCopyPool::Enabled()) {
        return CopySparseSerial(source, dest, size);
    }
    AlnCopyPool::ParallelFor((size + Chunk - 1) / Chunk, [&](std::size_t i) {
        const u64 offset = i * Chunk;
        CopySparseSerial(source + offset, dest + offset, std::min(Chunk, size - offset));
    });
}
bool MemoryManager::TryWriteBacking(void* address, const void* data, u64 size) {
    AlnWriteLog::Note(reinterpret_cast<uintptr_t>(address), data, size, AlnWriteLog::Backing);
    return runtime_memory_write_backing(reinterpret_cast<uintptr_t>(address), data, size) != 0;
}
void AddressSpace::Protect(VAddr virtual_addr, u64 size, MemoryPermission perms) {
    AlnStats::Timer timer{AlnStats::t_protect};
    const u64 pages = (size + 4095) / 4096;
    AlnStats::protect_calls.fetch_add(1, std::memory_order_relaxed);
    AlnStats::protect_pages.fetch_add(pages, std::memory_order_relaxed);
    if (!True(perms & MemoryPermission::Write)) {
        AlnStats::protect_revoke_calls.fetch_add(1, std::memory_order_relaxed);
        AlnStats::protect_revoke_pages.fetch_add(pages, std::memory_order_relaxed);
    }
    runtime_memory_gpu_protect(virtual_addr, size, True(perms & MemoryPermission::Read),
                               True(perms & MemoryPermission::Write));
}
boost::icl::interval_set<VAddr> AddressSpace::GetUsableRegions() {
    boost::icl::interval_set<VAddr> set;
    set += boost::icl::interval<VAddr>::right_open(0x10'0000'0000ULL, 0xfc'0000'0000ULL);
    return set;
}
} // namespace Core

// Kernel services the vendored libraries call directly.
namespace Libraries::Kernel {
u64 PS4_SYSV_ABI sceKernelGetTscFrequency() { return runtime_tsc_frequency(); }
u64 PS4_SYSV_ABI sceKernelReadTsc() { return Common::FencedRDTSC(); }
u64 PS4_SYSV_ABI sceKernelGetProcessTime() { return runtime_process_time_us(); }
u64 PS4_SYSV_ABI sceKernelGetProcessTimeCounter() { return runtime_process_time_counter(); }
u64 PS4_SYSV_ABI sceKernelGetProcessTimeCounterFrequency() { return 1'000'000'000; }
// The video core's own GnmDriver packets stay base PS4; the game's answer comes from runtime_aln.c.
s32 PS4_SYSV_ABI sceKernelIsNeoMode() { return 0; }
s32 PS4_SYSV_ABI sceKernelGetCompiledSdkVersion(s32* ver) {
    if (!ver) return ORBIS_KERNEL_ERROR_EINVAL;
    *ver = s32(g_sdk_version);
    return ORBIS_OK;
}
s32 PS4_SYSV_ABI sceKernelUsleep(u32 microseconds) {
    std::this_thread::sleep_for(std::chrono::microseconds(microseconds));
    return ORBIS_OK;
}
} // namespace Libraries::Kernel

namespace {
// SDL video must be driven from one thread: the window lives on its own host thread.
std::thread g_window_thread;
std::mutex g_window_mutex;
std::condition_variable g_window_cv;
bool g_window_ready;
} // namespace

extern "C" int alngpu_available(void) {
    return 1;
}

static void SelectRenderer() {
    const char* request = std::getenv("ALN_DEV_RENDERER");
    const auto backend = AlnRenderer::Select(request ? request : "");
    AlnRenderer::SetActive(backend);
    std::printf("Renderer: %s\n", AlnRenderer::BackendName(backend));
}

static_assert(ALN_GPU_FEATURE_RENDER_RESOLUTION == AlnSettings::RenderResolution);

extern "C" int alngpu_init(const AlnGpuConfig* config) {
    AlnSettings::Load(config->settings_file);
    AlnSettings::Get().features = config->features;
    SelectRenderer();
    const std::string user_dir = config->user_dir;
    Common::FS::SetUserDir(std::filesystem::path(std::u8string(user_dir.begin(), user_dir.end())));
    g_sdk_version = config->sdk_version;
    Core::Emulator::FillElfInfo(*config);
    const std::string title = config->title ? config->title : "Alienation";
    const s32 width = config->width, height = config->height;
    g_window_thread = std::thread([title, width, height] {
        Common::SetCurrentThreadName("aln:window");
        auto* window = new Frontend::WindowSDL(width, height, title.c_str(),
                                               Frontend::GraphicsApiFor(AlnRenderer::Active()));
        {
            std::scoped_lock lock{g_window_mutex};
            g_window = window;
            g_window_ready = true;
        }
        g_window_cv.notify_all();
        while (window->PollEvents()) {
            SDL_Delay(2);
        }
        // A clean exit here would drop the log and cut short the device-lost crash report being written.
        if (Common::DeviceLost::IsLost()) {
            Common::DeviceLost::Global().Observe("closing the window");
        } else {
            AlnFrameReport::WindowCloseSummary().RequestAndWait(std::chrono::milliseconds(250));
        }
        aln_startup_phase("runtime window closed");
        std::printf("Window: closed, ending the process with exit code 0 in phase '%s'\n",
                    aln_startup_phase_current());
        runtime_online_leave();
        runtime_log_mark_clean_exit();
        runtime_log_finalize();
        runtime_log_flush();
        aln_startup_phase("process exit");
        std::_Exit(0);
    });
    g_window_thread.detach();
    {
        std::unique_lock lock{g_window_mutex};
        g_window_cv.wait(lock, [] { return g_window_ready; });
    }
    Core::Loader::SymbolsResolver resolver;
    // GnmDriver creates the presenter that the VideoOut present thread uses.
    Libraries::GnmDriver::RegisterLib(&resolver);
    // The engine derives its screen aspect from the display size VideoOut reports.
    EmulatorSettings.SetInternalScreenSize(u32(config->render_width), u32(config->render_height));
    Libraries::VideoOut::RegisterLib(&resolver);
    Libraries::AvPlayer::RegisterLib(&resolver);
    return 0;
}

namespace Libraries::Kernel { void StartKernelService(); }
extern "C" void alngpu_register_kernel(void) {
    Libraries::Kernel::StartKernelService();
    Core::Loader::SymbolsResolver resolver;
    Libraries::Kernel::RegisterEventQueue(&resolver);
}

extern "C" uintptr_t alngpu_resolve(const char* scoped_nid) {
    const char* hash = std::strchr(scoped_nid, '#');
    const size_t length = hash ? size_t(hash - scoped_nid) : std::strlen(scoped_nid);
    for (const auto& symbol : g_symbols) {
        if (symbol.nid.size() == length && !std::memcmp(symbol.nid.data(), scoped_nid, length)) {
            return uintptr_t(symbol.address);
        }
    }
    return 0;
}

extern "C" int alngpu_handle_fault(void* ucontext, void* address) {
    return Core::Signals::Instance()->DispatchAccessViolation(ucontext, address) ? 1 : 0;
}

extern "C" unsigned alngpu_symbol_count(void) {
    return unsigned(g_symbols.size());
}

// Kernel service thread: runs boost::asio timers for equeue timer events.
namespace Libraries::Kernel {
boost::asio::io_context io_context;
static std::mutex m_asio_req;
static std::condition_variable_any cv_asio_req;
static std::atomic<u32> asio_requests;
static std::jthread service_thread;

void KernelSignalRequest() {
    std::unique_lock lock{m_asio_req};
    ++asio_requests;
    cv_asio_req.notify_one();
}

static void KernelServiceThread(std::stop_token stoken) {
    Common::SetCurrentThreadName("aln:kernel_service");
    while (!stoken.stop_requested()) {
        {
            std::unique_lock lock{m_asio_req};
            cv_asio_req.wait(lock, stoken, [] { return asio_requests != 0; });
        }
        if (stoken.stop_requested()) break;
        io_context.run();
        io_context.restart();
        asio_requests = 0;
    }
}

void StartKernelService() {
    service_thread = std::jthread{KernelServiceThread};
}

int* PS4_SYSV_ABI __Error() {
    return runtime_errno();
}
} // namespace Libraries::Kernel

// RenderDoc capture hooks: not used by the port.
namespace VideoCore {
void LoadRenderDoc() {}
void StartCapture() {}
void EndCapture() {}
void TriggerCapture() {}
void SetOutputDir(const std::filesystem::path&, const std::string&) {}
bool IsRenderDocLoaded() { return false; }
void RequestScreenshot(ScreenshotRequest) {}
u32 ConsumeGameOnlyScreenshotRequests() { return 0; }
u32 ConsumeWithOverlaysScreenshotRequests() { return 0; }
ScreenshotRequests ConsumeScreenshotRequests() { return {}; }
} // namespace VideoCore

extern "C" int alngpu_overlay_captures_input(void) {
    return AlnOverlay::CapturesInput() ? 1 : 0;
}

extern "C" int alngpu_window_unfocused(void) {
    return AlnOverlay::WindowUnfocused() ? 1 : 0;
}

extern "C" int alngpu_session_always_focused(void) {
    return AlnPresent::SessionAlwaysFocused() ? 1 : 0;
}

extern "C" uint32_t alngpu_options_shortcut_buttons(void) {
    return aln_options_shortcut(AlnSettings::Get().options_shortcut)->buttons;
}

extern "C" int alngpu_visual_diag_key(void) {
    return AlnSettings::Get().visual_diag_key;
}

extern "C" int alngpu_effect_count(uint64_t address, int32_t* countdown, uint32_t guest_value, uint32_t* count) {
    const bool fix = AlnSettings::Get().effect_counts && AlnEffectCounts::mirror.Copied();
    const auto answer = AlnEffectCounts::mirror.Read(address, *countdown, guest_value,
                                                     AlnEffectCounts::frames_submitted.load(std::memory_order_acquire), fix);
    if (!fix) {
        return 0;
    }
    *count = answer.count;
    if (answer.countdown != 0) {
        *countdown = answer.countdown;
    }
    return 1;
}

// The bytes go into guest memory and the GPU's copy of it, in order with the GPU's work and without waiting for it.
static int WriteNewBuffer(void* dst, const void* src, uint64_t size) {
    auto* r = Core::Memory::Instance()->GetRasterizer();
    return r && r->GuestBulkWrite(reinterpret_cast<VAddr>(dst), src, 0, size, true) ? 1 : 0;
}

extern "C" AlngpuNewBufferWrite alngpu_new_buffer_write(void) {
    const bool on = AlnSettings::Get().effect_counts && AlnRenderer::Active() == AlnRenderer::Backend::Vulkan;
    return on ? WriteNewBuffer : nullptr;
}

extern "C" void alngpu_set_guest_image(const void* image, uint64_t size) {
    AlnWriteFaultSites::image_size.store(size, std::memory_order_relaxed);
    AlnWriteFaultSites::image.store(reinterpret_cast<std::uintptr_t>(image), std::memory_order_relaxed);
}

extern "C" int alngpu_mouse_enabled(void) {
    return AlnSettings::Get().mouse_enabled ? 1 : 0;
}

extern "C" int alngpu_mouse_aim_stick(const AlnAimWorld* world, uint8_t* x, uint8_t* y) {
    return g_window && g_window->MouseAimStick(world, *x, *y) ? 1 : 0;
}

extern "C" uint32_t alngpu_mouse_buttons(void) {
    return g_window ? g_window->MouseButtons() : 0;
}

extern "C" int alngpu_latency_trace_enabled(void) {
    return AlnLatencyTrace::enabled ? 1 : 0;
}

extern "C" uint64_t alngpu_latency_press_ns(void) {
    return AlnLatencyTrace::press_ns.load(std::memory_order_relaxed);
}

extern "C" int alngpu_request_close(void) {
    if (!g_window || !g_window->RequestClose()) return 0;
    std::printf("Exit Game: host exit scheduled\n");
    return 1;
}

extern "C" int alngpu_text_input_begin(const char* initial, const char* prompt) {
    if (!g_window) return 0;
    g_window->BeginTextInput(initial ? initial : "", prompt ? prompt : "Text");
    return 1;
}

extern "C" int alngpu_choice_begin(const char* title, const char* const* items, const char* const* images,
                                    int count, int focus) {
    if (!g_window || count <= 0) return 0;
    // Pictures are decoded here, on the game's thread, before the list is shown.
    std::vector<AlnPng::Image> pictures(count);
    for (int i = 0; images && i < count; ++i) {
        if (images[i] && !AlnPng::LoadRgba(images[i], pictures[i])) {
            LOG_WARNING(Lib_SaveDataDialog, "save list: no picture from {}", images[i]);
        }
    }
    AlnOverlay::BeginChoice(title ? title : "", std::vector<std::string>(items, items + count),
                             std::move(pictures), focus);
    return 1;
}

extern "C" int alngpu_notice_begin(const char* message) {
    if (!g_window) return 0;
    AlnOverlay::BeginChoice(message ? message : "", {"OK"}, {}, 0, true);
    return 1;
}

extern "C" int alngpu_choice_poll(void) {
    AlnOverlay::PollChoiceInput(); // the game polls the dialog; the list reads the pad here too
    return AlnOverlay::PollChoice();
}

extern "C" void alngpu_choice_set_input(uint32_t (*buttons)(void)) {
    AlnOverlay::SetChoiceInput(buttons);
}

extern "C" int alngpu_text_input_poll(char* out, uint64_t size) {
    if (!g_window) return 2;
    std::string text;
    const int state = g_window->PollTextInput(text);
    if (size) {
        const size_t n = std::min<size_t>(text.size(), size - 1);
        std::memcpy(out, text.data(), n);
        out[n] = 0;
    }
    return state;
}
