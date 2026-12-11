// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <tuple>
#include <xxhash.h>
#include "video_core/amdgpu/liverpool.h"

#include "aln_toggles.h"
#include "common/assert.h"
#include "common/debug.h"
#include "common/div_ceil.h"
#include "common/hash.h"
#include "common/scope_exit.h"
#include "core/emulator_settings.h"
#include "core/memory.h"
#include "aln_visual_diag.h"
#include "aln_gpu_time.h"
#include "aln_perf_counters.h"
#include "log_line.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/page_manager.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_wait_diagnostics.h"
#include "video_core/texture_cache/aliasing.h"
#include "video_core/texture_cache/host_compatibility.h"
#include "video_core/texture_cache/image_gc.h"
#include "video_core/texture_cache/image_reuse.h"
#include "video_core/texture_cache/recheck_range.h"
#include "video_core/texture_cache/texel_readback.h"
#include "video_core/texture_cache/texture_cache.h"
#include "video_core/texture_cache/tile_manager.h"

namespace VideoCore {

static constexpr u64 PageShift = 12;
static constexpr u64 NumFramesBeforeRemoval = 32;

static u64 DiagImage(const ImageInfo& info) {
    return AlnVisualDiag::PackImage(u32(info.pixel_format), info.size.width, info.size.height);
}

// A write next to the image, caught by a recheck before its use.
static AlnVisualDiag::Discrepancy RecheckFinding(const Image& image, bool unchanged) {
    if (True(image.flags & ImageFlagBits::GpuDirty)) return AlnVisualDiag::Discrepancy::PendingGpuUpdate;
    return unchanged ? AlnVisualDiag::Discrepancy::Unchanged : AlnVisualDiag::Discrepancy::MissedInvalidation;
}

// Fingerprints of small uploads, only while Visual Diagnostics runs: they tell normal changes from stale ones.
static void NoteUpload(Image& image, u64 hash, bool known) {
    ++image.upload_count;
    if (!known || !AlnVisualDiag::SessionActive() || image.info.guest_size > 16 * 1024) {
        image.uploaded_hash_valid = false;
        return;
    }
    const bool unchanged = image.uploaded_hash_valid && hash == image.uploaded_hash;
    image.uploaded_hash = hash;
    image.uploaded_hash_valid = true;
    if (unchanged) AlnVisualDiag::Add(AlnVisualDiag::Count::UnchangedReuploads);
    AlnVisualDiag::textures.NoteUpload(image.info.guest_address, image.image_uid, unchanged);
}

TextureCache::TextureCache(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_,
                           Vulkan::Runtime& runtime_, AmdGpu::Liverpool* liverpool_,
                           BufferCache& buffer_cache_, PageManager& tracker_)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_}, liverpool{liverpool_},
      buffer_cache{buffer_cache_}, tracker{tracker_}, blit_helper{instance, scheduler},
      tile_manager{instance, scheduler, runtime, buffer_cache.GetStreamBuffer()},
      readback_linear_images{EmulatorSettings.IsReadbackLinearImagesEnabled()} {

    std::printf("GPU: deferred image readback %s (64 copies, 64 MiB pending limit)%s\n",
                deferred_readbacks ? "enabled" : "disabled",
                stale_readbacks ? "; CPU reads use the previous frame's copy" : "");

    u32 max_samplers = instance.GetMaxSamplerAllocationCount();
    trigger_gc_samplers = max_samplers * 3 / 4;
    pressure_gc_samplers = max_samplers * 7 / 8;
    critical_gc_samplers = max_samplers * 15 / 16;

    // Set up garbage collection parameters.
    if (!instance.CanReportMemoryUsage()) {
        trigger_gc_memory = 0;
        pressure_gc_memory = GcDefaultPressure;
        critical_gc_memory = GcDefaultCritical;
        return;
    }

    const GcMemoryThresholds thresholds =
        ComputeGcThresholds(static_cast<s64>(instance.GetTotalMemoryBudget()));
    startup_gc_thresholds = thresholds;
    trigger_gc_memory = thresholds.trigger;
    pressure_gc_memory = thresholds.pressure;
    critical_gc_memory = thresholds.critical;
}

TextureCache::~TextureCache() {
    if (deferred_readbacks) {
        scheduler.Finish();
        std::scoped_lock lock{readback_mutex};
        RetireReadbacks();
    }
}

template <bool track>
void TextureCache::WatchReadback(VAddr address, u64 size) {
    if (stale_readbacks) {
        tracker.UpdatePageWatchers<track, false>(address, size);
    } else {
        tracker.UpdatePageWatchers<track, true>(address, size);
    }
}

void TextureCache::RetireReadbacks() {
    pending_readbacks.Retire([this](u64 tick) { return scheduler.IsFree(tick); },
        [this](auto& entry) {
            if (entry.valid) {
                entry.payload.Invalidate();
                Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(entry.address),
                    entry.payload.mapped, entry.size);
                if (entry.watched) WatchReadback<false>(entry.address, entry.size);
                ++readbacks_completed;
            }
            runtime.GetStagingPool().FreeDeferred(entry.payload);
        });
    has_pending_readbacks.store(pending_readbacks.Bytes() != 0, std::memory_order_release);
}

bool TextureCache::ResolveReadbacks(VAddr address, u64 size, bool assume_locks,
                                    ReadbackSource source) {
    if (!deferred_readbacks || !has_pending_readbacks.load(std::memory_order_acquire)) return false;
    {
        std::scoped_lock lock{readback_mutex};
        // Stale mode, byte rule: a CPU write to the page of a pending copy, but not to its
        // bytes, need not wait for the GPU: the copy only stops protecting its page and is
        // still published when the GPU is done.
        if (stale_readbacks && source == ReadbackSource::CpuWrite) {
            readbacks_released += pending_readbacks.ReleaseOutside(address, size, 64_KB,
                [this](auto& entry) { WatchReadback<false>(entry.address, entry.size); });
        }
        if (!pending_readbacks.RequiredTick(address, size)) return false;
    }
    const auto resolve = [this, address, size, source] {
        const bool diag = Vulkan::WaitDiagnostics::Enabled();
        std::scoped_lock lock{readback_mutex};
        bool waited = false;
        u64 wait_ns = 0;
        if (diag && (source == ReadbackSource::CpuRead || source == ReadbackSource::CpuWrite)) {
            // Which copied image the CPU touched while its copy was pending.
            for (auto& image : readback_images) {
                if (image.copies && address < image.address + image.Bytes() && image.address < address + size) {
                    ++image.cpu_accesses;
                }
            }
        }
        AlnStats::Timer readback_timer{AlnStats::t_readback_wait};
        if (const u64 tick = pending_readbacks.RequiredTick(address, size)) {
            ++readbacks_waited;
            waited = !scheduler.IsFree(tick);
            const auto start = diag ? std::chrono::steady_clock::now()
                                    : std::chrono::steady_clock::time_point{};
            scheduler.Wait(tick);
            if (diag) {
                wait_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                              std::chrono::steady_clock::now() - start).count();
            }
            RetireReadbacks();
        }
        if (diag) readback_sources.Record(source, waited, wait_ns, size);
    };
    if (assume_locks) resolve();
    else liverpool->SendCommand<true>(resolve);
    return true;
}

void TextureCache::CancelReadbacks(VAddr address, u64 size) {
    if (!deferred_readbacks) return;
    std::scoped_lock lock{readback_mutex};
    pending_readbacks.Cancel(address, size, [this](auto& entry) {
        if (entry.watched) WatchReadback<false>(entry.address, entry.size);
        ++readbacks_canceled;
    });
}

// aln: every copy is recorded first and the GPU is waited for once: a wait per image left the
// GPU mostly idle.
void TextureCache::ProcessDownloadImages() {
    if (deferred_readbacks) {
        // Upload workers must finish reading RAM before these pages become inaccessible.
        scheduler.WaitHostCopies();
        std::scoped_lock readback_lock{readback_mutex};
        RetireReadbacks();
        std::unique_lock lock{download_images_mutex};
        for (const ImageId image_id : download_images) {
            const auto& image = slot_images[image_id];
            if (False(image.flags & ImageFlagBits::GpuModified)) continue;
            const u64 size = u64{image.info.pitch} * image.info.size.height *
                image.info.size.depth * image.info.resources.layers * (image.info.num_bits / 8);
            if (!pending_readbacks.CanFit(size)) {
                ++readbacks_waited;
                scheduler.Finish();
                RetireReadbacks();
            }
            if (auto copy = RecordImageDownload(image_id)) {
                if (!pending_readbacks.CanFit(copy->size)) {
                    scheduler.Finish();
                    copy->staging.Invalidate();
                    Core::Memory::Instance()->TryWriteBacking(
                        std::bit_cast<u8*>(copy->guest_address), copy->staging.mapped, copy->size);
                    runtime.GetStagingPool().FreeDeferred(copy->staging);
                } else {
                    WatchReadback<true>(copy->guest_address, copy->size);
                    if (Vulkan::WaitDiagnostics::Enabled()) {
                        // Which images go back to RAM each frame (the report lists the busiest).
                        auto* slot = std::ranges::find(readback_images, image.info.guest_address,
                                                       &ReadbackImageStat::address);
                        if (slot == readback_images.end()) {
                            slot = std::ranges::find(readback_images, VAddr{0}, &ReadbackImageStat::address);
                        }
                        if (slot != readback_images.end()) {
                            *slot = {image.info.guest_address, image.info.size.width,
                                     image.info.size.height, image.info.num_bits, slot->copies + 1,
                                     slot->cpu_accesses, image.info.pixel_format};
                        }
                    }
                    pending_readbacks.Push(copy->guest_address, copy->size,
                        scheduler.CurrentTick(), copy->staging);
                    has_pending_readbacks.store(true, std::memory_order_release);
                    ++readbacks_queued;
                    readbacks_peak_bytes = std::max(readbacks_peak_bytes, pending_readbacks.Bytes());
                }
            }
        }
        download_images.clear();
        if (Vulkan::WaitDiagnostics::Enabled()) {
            const auto now = std::chrono::steady_clock::now();
            if (now - readback_report >= std::chrono::seconds(5)) {
                std::printf("Readback profile: queued %llu, completed %llu, demand/budget waits %llu, canceled %llu, pending %.2f MiB, peak %.2f MiB\n",
                    static_cast<unsigned long long>(readbacks_queued),
                    static_cast<unsigned long long>(readbacks_completed),
                    static_cast<unsigned long long>(readbacks_waited),
                    static_cast<unsigned long long>(readbacks_canceled),
                    pending_readbacks.Bytes() / 1048576.0, readbacks_peak_bytes / 1048576.0);
                readbacks_queued = readbacks_completed = readbacks_waited = readbacks_canceled = 0;
                readbacks_peak_bytes = pending_readbacks.Bytes();
                readback_sources.Report(stdout);
                if (stale_readbacks) {
                    std::printf("Readback byte rule: %llu CPU writes went on without waiting\n",
                                static_cast<unsigned long long>(readbacks_released));
                    readbacks_released = 0;
                }
                std::ranges::sort(readback_images, std::greater{}, &ReadbackImageStat::copies);
                for (u32 i = 0; i < 4 && readback_images[i].copies; ++i) {
                    const auto& r = readback_images[i];
                    std::printf("Readback image %#llx: %ux%u, %u bits, %s, %u copies, %u CPU accesses "
                                "while pending\n",
                                static_cast<unsigned long long>(r.address), r.width, r.height, r.bits,
                                vk::to_string(r.format).c_str(), r.copies, r.cpu_accesses);
                }
                readback_images = {};
                readback_report = now;
            }
        }
        return;
    }
    std::unique_lock lk{download_images_mutex};
    boost::container::small_vector<PendingDownload, 16> pending;
    for (const ImageId image_id : download_images) {
        if (auto download = RecordImageDownload(image_id)) {
            pending.push_back(*download);
        }
    }
    download_images.clear();
    if (pending.empty()) {
        return;
    }
    scheduler.Finish();
    for (const PendingDownload& download : pending) {
        download.staging.Invalidate();
        Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(download.guest_address),
                                                  download.staging.mapped, download.size);
        runtime.GetStagingPool().FreeDeferred(download.staging);
    }
}

std::optional<TextureCache::PendingDownload> TextureCache::RecordImageDownload(ImageId image_id) {
    Image& image = slot_images[image_id];
    if (False(image.flags & ImageFlagBits::GpuModified)) {
        return std::nullopt;
    }
    const u32 download_size = image.info.pitch * image.info.size.height * image.info.size.depth *
                              image.info.resources.layers * (image.info.num_bits / 8);
    ASSERT(download_size <= image.info.guest_size);
    const auto download =
        runtime.GetStagingPool().Request(download_size, MemoryType::HostCached, 16, true);
    const vk::BufferImageCopy image_download = {
        .bufferOffset = download.offset,
        .bufferRowLength = image.info.pitch,
        .bufferImageHeight = image.info.size.height,
        .imageSubresource =
            {
                .aspectMask = image.info.props.is_depth ? vk::ImageAspectFlagBits::eDepth
                                                        : vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = 0,
                .layerCount = image.info.resources.layers,
            },
        .imageOffset = {0, 0, 0},
        .imageExtent = {image.info.size.width, image.info.size.height, image.info.size.depth},
    };
    runtime.DownloadImage(&image, download.buffer, std::span{&image_download, 1});
    return PendingDownload{image.info.guest_address, download_size, download};
}

// Guest memory of an image another thread may unmap meanwhile: unmapped holes read as zero, never fault.
static u64 HashGuestMemory(VAddr address, u32 size) {
    std::vector<u8> bytes(size);
    Core::Memory::Instance()->CopySparseMemory(address, bytes.data(), size);
    return XXH3_64bits(bytes.data(), size);
}

std::optional<TextureCache::PendingImageSample> TextureCache::SampleImage(u64 uid) {
    std::scoped_lock lock{mutex};
    Image* source = nullptr;
    for (Image& image : slot_images) {
        if (image.image_uid == uid) {
            source = &image;
            break;
        }
    }
    if (!source) {
        return std::nullopt;
    }
    Image& image = *source;
    auto out = std::make_shared<ImageDiagnostic>();
    out->found = true;
    out->tiled = image.info.props.is_tiled;
    out->gpu_modified = True(image.flags & ImageFlagBits::GpuModified);
    out->gpu_dirty = True(image.flags & ImageFlagBits::GpuDirty);
    out->uid = uid;
    out->address = image.info.guest_address;
    out->guest_bytes = image.info.guest_size;
    out->format = u32(image.info.pixel_format);
    out->width = image.info.size.width;
    out->height = image.info.size.height;
    out->uploads = image.upload_count;
    out->uploaded_known = image.uploaded_hash_valid;
    out->uploaded_hash = image.uploaded_hash;
    if (image.info.num_samples != 1) {
        return PendingImageSample{out, {}};
    }
    const u32 download_size = image.info.pitch * image.info.size.height * image.info.size.depth *
                              image.info.resources.layers * (image.info.num_bits / 8);
    // Capture-time sampling is bounded: the rewritten float4 tables are a few KiB, a large float target is not.
    constexpr u32 MaxDiagnosticImageBytes = 64 * 1024;
    if (download_size == 0 || download_size > image.info.guest_size) {
        return PendingImageSample{out, {}};
    }
    if (download_size > MaxDiagnosticImageBytes) {
        out->size_limited = true;
        return PendingImageSample{out, {}};
    }
    out->download_bytes = download_size;
    out->guest_hash = HashGuestMemory(image.info.guest_address, download_size);
    const auto staging = runtime.GetStagingPool().Request(download_size, MemoryType::HostCached, 16, true);
    const vk::BufferImageCopy region = {
        .bufferOffset = staging.offset,
        .bufferRowLength = image.info.pitch,
        .bufferImageHeight = image.info.size.height,
        .imageSubresource =
            {
                .aspectMask = image.info.props.is_depth ? vk::ImageAspectFlagBits::eDepth
                                                        : vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = 0,
                .layerCount = image.info.resources.layers,
            },
        .imageOffset = {0, 0, 0},
        .imageExtent = {image.info.size.width, image.info.size.height, image.info.size.depth},
    };
    runtime.DownloadImage(&image, staging.buffer, std::span{&region, 1});
    const VAddr guest_address = image.info.guest_address;
    return PendingImageSample{out, [this, out, staging, download_size, guest_address] {
                                  if (staging.mapped == nullptr) {
                                      runtime.GetStagingPool().FreeDeferred(staging);
                                      return;
                                  }
                                  staging.Invalidate();
                                  out->gpu_sampled = true;
                                  out->gpu_hash = XXH3_64bits(staging.mapped, download_size);
                                  std::memcpy(out->gpu_words.data(), staging.mapped,
                                              std::min<std::size_t>(download_size, sizeof(out->gpu_words)));
                                  out->guest_stable =
                                      HashGuestMemory(guest_address, download_size) == out->guest_hash;
                                  runtime.GetStagingPool().FreeDeferred(staging);
                              }};
}

void TextureCache::DownloadImageMemory(ImageId image_id, bool sync) {
    Image& image = slot_images[image_id];
    ResolveReadbacks(image.info.guest_address, image.info.guest_size, true,
                     ReadbackSource::ImageDownload);
    if (False(image.flags & ImageFlagBits::GpuModified)) {
        return;
    }
    const u32 download_size = image.info.pitch * image.info.size.height * image.info.size.depth *
                              image.info.resources.layers * (image.info.num_bits / 8);
    ASSERT(download_size <= image.info.guest_size);
    const auto download =
        runtime.GetStagingPool().Request(download_size, MemoryType::HostCached, 16, !sync);
    const vk::BufferImageCopy image_download = {
        .bufferOffset = download.offset,
        .bufferRowLength = image.info.pitch,
        .bufferImageHeight = image.info.size.height,
        .imageSubresource =
            {
                .aspectMask = image.info.props.is_depth ? vk::ImageAspectFlagBits::eDepth
                                                        : vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = 0,
                .layerCount = image.info.resources.layers,
            },
        .imageOffset = {0, 0, 0},
        .imageExtent = {image.info.size.width, image.info.size.height, image.info.size.depth},
    };
    runtime.DownloadImage(&image, download.buffer, std::span{&image_download, 1});
    if (sync) {
        scheduler.Finish();
        download.Invalidate();
        Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(image.info.guest_address),
                                                  download.mapped, download_size);
    } else {
        scheduler.DeferPriorityOperation(
            [this, device_addr = image.info.guest_address, download, download_size] {
                download.Invalidate();
                Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(device_addr),
                                                          download.mapped, download_size);
                runtime.GetStagingPool().FreeDeferred(download);
            });
    }
}

static TexelTarget DescribeTexelTarget(const Image& image) {
    return {
        .address = image.info.guest_address,
        .guest_bytes = image.info.guest_size,
        .bits = image.info.num_bits,
        .samples = image.info.num_samples,
        .levels = image.info.resources.levels,
        .layers = image.info.resources.layers,
        .depth = image.info.size.depth,
        .color = !image.info.props.is_depth,
        .block = image.info.props.is_block != 0,
        .render_target = image.usage.render_target != 0,
        .holds_gpu_data = image.SafeToDownload(),
    };
}

static TexelSurface DescribeTexelSurface(const ImageInfo& info) {
    return {
        .tiling = {info.tile_mode, info.array_mode, info.num_bits, info.num_samples, info.alt_tile,
                   info.bank_swizzle},
        .pitch = info.mips_layout[0].pitch,
        .rows = info.mips_layout[0].height,
        .tiled = info.props.is_tiled != 0,
    };
}

namespace {

struct TexelReport {
    u64 offset;
    u64 image_uid;
    u32 x, y, width, height, pitch;
    vk::Format format;
    AmdGpu::TileMode tile_mode;
};

TexelReport DescribeTexelRead(const Image& image, u64 offset, TexelPosition position) {
    return {offset,
            image.image_uid,
            position.x,
            position.y,
            image.info.size.width,
            image.info.size.height,
            image.info.mips_layout[0].pitch,
            image.info.pixel_format,
            image.info.tile_mode};
}

void ReportTargetTexel(const TexelReport& read, u32 texel) {
    static std::atomic<u32> last{~0u};
    static std::atomic<u32> lines{0};
    if (last.exchange(texel) != texel && lines.fetch_add(1) < 128) {
        std::printf("GPU: render target texel read %u,%u,%u,%u at %u,%u of %ux%u (pitch %u, %s, tile mode %u, "
                    "image %llu, offset 0x%llx)\n",
                    texel & 0xff, (texel >> 8) & 0xff, (texel >> 16) & 0xff, texel >> 24, read.x, read.y,
                    read.width, read.height, read.pitch, vk::to_string(read.format).c_str(),
                    static_cast<u32>(read.tile_mode), static_cast<unsigned long long>(read.image_uid),
                    static_cast<unsigned long long>(read.offset));
    }
}

void ReportRefusedTexel(const Image& image, u64 offset, TexelRefusal refusal) {
    static std::atomic<u64> last{~0ull};
    static std::atomic<u32> lines{0};
    const u64 key = image.image_uid << 8 | static_cast<u32>(refusal);
    if (last.exchange(key) != key && lines.fetch_add(1) < 32) {
        std::printf("GPU: 4-byte copy inside a render target not read from its image: %s (%ux%u, image %llu, "
                    "offset 0x%llx)\n",
                    TexelRefusalText(refusal), image.info.size.width, image.info.size.height,
                    static_cast<unsigned long long>(image.image_uid), static_cast<unsigned long long>(offset));
    }
}

} // namespace

bool TextureCache::ReadTargetTexel(VAddr dst, VAddr src) {
    ImageId found{};
    TexelRefusal refusal = TexelRefusal::NotTarget;
    {
        std::scoped_lock lock{mutex};
        ForEachImageInRegion(src, TexelReadbackBytes, [&](ImageId image_id, Image& image) {
            const TexelRefusal why = CheckTexel(DescribeTexelTarget(image), src);
            if (why == TexelRefusal::NotTarget) {
                return;
            }
            if (!found ||
                PreferTexelTarget(image.alias_generation, why, slot_images[found].alias_generation, refusal)) {
                found = image_id;
                refusal = why;
            }
        });
    }
    if (!found) {
        return false;
    }
    runtime.BeforeImageAccess();
    Image& image = slot_images[found];
    const u64 offset = src - image.info.guest_address;
    if (refusal == TexelRefusal::None &&
        !TargetOwnsTexel(buffer_cache.IsRegionGpuModified(src, TexelReadbackBytes), image.alias_generation,
                         image.buffer_write_generation)) {
        refusal = TexelRefusal::BufferWritten;
    }
    std::optional<TexelPosition> position;
    if (refusal == TexelRefusal::None) {
        position = LocateTexel(DescribeTexelSurface(image.info), offset);
        if (!position || position->x >= image.info.size.width || position->y >= image.info.size.height) {
            refusal = TexelRefusal::Padding;
        }
    }
    if (refusal != TexelRefusal::None) {
        ReportRefusedTexel(image, offset, refusal);
        return false;
    }
    const auto texel =
        runtime.GetStagingPool().Request(TexelReadbackBytes, MemoryType::HostCached, 16, true);
    vk::BufferImageCopy copy{
        .bufferOffset = texel.offset,
        .imageSubresource{
            .aspectMask = image.aspect_mask & ~vk::ImageAspectFlagBits::eStencil,
            .layerCount = 1,
        },
        .imageOffset = {static_cast<s32>(position->x), static_cast<s32>(position->y), 0},
        .imageExtent = {1, 1, 1},
    };
    runtime.DownloadImage(&image, texel.buffer, std::span{&copy, 1});
    const TexelReport read = DescribeTexelRead(image, offset, *position);
    // A destination the buffer cache holds must receive the value there too, or a later download of its
    // old contents replaces what is written to guest memory below.
    if (buffer_cache.IsRegionGpuModified(dst, TexelReadbackBytes)) {
        InvalidateMemoryFromGPU(dst, TexelReadbackBytes);
        const auto [buffer, buffer_offset] = buffer_cache.ObtainBuffer(dst, TexelReadbackBytes, true, true);
        const vk::BufferCopy forward{
            .srcOffset = texel.offset,
            .dstOffset = buffer_offset,
            .size = TexelReadbackBytes,
        };
        runtime.CopyBuffer(texel.buffer, buffer, std::span{&forward, 1});
    }
    scheduler.DeferPriorityOperation([this, dst, texel, read] {
        texel.Invalidate();
        u32 value;
        std::memcpy(&value, texel.mapped, sizeof(value));
        Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(dst), &value, sizeof(value));
        ReportTargetTexel(read, value);
        runtime.GetStagingPool().FreeDeferred(texel);
    });
    return true;
}

// aln: images sharing guest memory (aliases), ported from cuesta4/shadPS4 (eltutz) commit
// 189ca3b6. A write to one is copied into the others before they are read, as on the PS4,
// where they are the same memory.
static bool Covers(const Extent3D& extent, const ImageInfo& info) {
    return extent.width == info.size.width && extent.height == info.size.height &&
           (extent.depth == info.size.depth ||
            (info.type == AmdGpu::ImageType::Color2D && extent.depth == info.resources.layers));
}

static bool CanAlias(const Image& lhs, const Image& rhs) {
    return GetAliasCopyExtent(lhs.info, rhs.info) || GetAliasCopyExtent(rhs.info, lhs.info);
}

template <typename Func>
void TextureCache::ForEachAlias(const Image& image, Func&& func) {
    const auto page = page_table.find(image.info.guest_address >> Traits::PageBits);
    if (page == nullptr) {
        return;
    }
    for (const ImageId candidate_id : *page) {
        Image& candidate = slot_images[candidate_id];
        if (&candidate != &image && candidate.info.guest_address == image.info.guest_address &&
            CanAlias(candidate, image)) {
            func(candidate_id, candidate);
        }
    }
}

void TextureCache::SynchronizeAlias(ImageId image_id) {
    Image& dst = slot_images[image_id];
    if (False(dst.flags & ImageFlagBits::Aliased)) {
        return;
    }
    const auto state_it = alias_states.find(dst.info.guest_address);
    if (state_it == alias_states.end()) {
        return;
    }
    AliasState& state = state_it.value();
    if (!IsLiveImage(state.backing, state.backing_uid)) {
        if (!IsLiveImage(state.writer, state.writer_uid)) {
            state.ResetAuthority();
            return;
        }
        state.backing = state.writer, state.backing_uid = state.writer_uid;
        state.writer = {}, state.writer_uid = 0;
    }
    if (state.writer == image_id && state.writer_uid == dst.image_uid) {
        return;
    }
    if (!CommitAliasWriter(state)) {
        state.ResetAuthority();
        return;
    }
    Image& current = slot_images[state.backing];
    const std::optional extent = GetAliasCopyExtent(current.info, dst.info);
    if (state.backing == image_id || current.alias_generation <= dst.alias_generation || !extent) {
        return;
    }
    CopyAlias(state.backing, image_id, *extent);
    dst.alias_generation = current.alias_generation;
    const std::optional reverse = GetAliasCopyExtent(dst.info, current.info);
    if (reverse && Covers(*reverse, current.info) && !Covers(*extent, dst.info)) {
        state.backing = image_id, state.backing_uid = dst.image_uid;
    }
}

bool TextureCache::CommitAliasWriter(AliasState& state) {
    if (!state.writer) {
        return true;
    }
    if (!IsLiveImage(state.writer, state.writer_uid) ||
        !IsLiveImage(state.backing, state.backing_uid)) {
        return false;
    }
    Image& writer = slot_images[state.writer];
    Image& backing = slot_images[state.backing];
    if (state.writer != state.backing && writer.alias_generation > backing.alias_generation) {
        const std::optional extent = GetAliasCopyExtent(writer.info, backing.info);
        if (!extent) {
            return false;
        }
        CopyAlias(state.writer, state.backing, *extent);
        backing.alias_generation = writer.alias_generation;
    }
    state.writer = {}, state.writer_uid = 0;
    return true;
}

void TextureCache::CopyAlias(ImageId src_id, ImageId dst_id, const Extent3D& extent) {
    Image& dst = slot_images[dst_id];
    runtime.CopyAliasImage(&slot_images[src_id], &dst, {extent.width, extent.height, extent.depth});
    dst.flags |= ImageFlagBits::GpuModified;
    dst.flags &= ~ImageFlagBits::Dirty;
}

void TextureCache::PublishAliasWrite(ImageId image_id) {
    Image& image = slot_images[image_id];
    image.alias_generation = ++alias_generation;
    if (False(image.flags & ImageFlagBits::Aliased)) {
        return;
    }
    std::scoped_lock lock{mutex};
    AliasState& state = alias_states[image.info.guest_address];
    if (IsLiveImage(state.backing, state.backing_uid) &&
        !CanAlias(image, slot_images[state.backing])) {
        state.ResetAuthority();
    }
    state.members = std::max(state.members, 2u);
    if (state.writer == image_id && state.writer_uid == image.image_uid) {
        return;
    }
    if (IsLiveImage(state.backing, state.backing_uid)) {
        const ImageInfo& backing = slot_images[state.backing].info;
        const std::optional extent = GetAliasCopyExtent(image.info, backing);
        if (extent && Covers(*extent, backing)) {
            state.backing = image_id, state.backing_uid = image.image_uid;
        } else {
            state.writer = image_id, state.writer_uid = image.image_uid;
        }
    } else {
        state.backing = image_id, state.backing_uid = image.image_uid;
    }
}

void TextureCache::InvalidateAlias(Image& image) {
    image.alias_generation = 0;
    if (True(image.flags & ImageFlagBits::Aliased)) {
        if (const auto it = alias_states.find(image.info.guest_address); it != alias_states.end()) {
            it.value().ResetAuthority();
        }
    }
}

void TextureCache::VerifyCpuRewritten(ImageId image_id, Image& image) {
    if (image.rewrite_tick == gc_tick) {
        return;
    }
    image.rewrite_tick = gc_tick;
    if (True(image.flags & ImageFlagBits::GpuModified) || image.info.num_samples > 1) {
        image.cpu_rewritten = false;
        return;
    }
    const u64 hash = XXH3_64bits(std::bit_cast<const u8*>(image.info.guest_address), image.info.guest_size);
    const bool lost = image.rewrite_hash_valid && hash != image.rewrite_hash && False(image.flags & ImageFlagBits::Dirty);
    image.rewrite_hash = hash;
    image.rewrite_hash_valid = true;
    const auto finding = AlnVisualDiag::ClassifyRewrite(lost, True(image.flags & ImageFlagBits::GpuDirty),
                                                        image.upload_count != image.checked_uploads,
                                                        image.uploaded_hash_valid, hash == image.uploaded_hash);
    image.checked_uploads = image.upload_count;
    AlnVisualDiag::NoteTextureCheck(AlnVisualDiag::Check::Rewritten, finding, image.info.guest_address,
                                    image.info.guest_size, image.image_uid, DiagImage(image.info));
    if (lost) {
        image.flags |= ImageFlagBits::CpuDirty;
        UntrackImage(image_id);
    }
}

void TextureCache::SnapshotUnprotected(Image& image, bool head) {
    if (AlnToggle::Disabled(AlnToggle::PartialPageRecheck) ||
        True(image.flags & ImageFlagBits::GpuModified)) {
        return;
    }
    const VAddr image_begin = image.info.guest_address;
    const VAddr image_end = image_begin + image.info.guest_size;
    const RecheckRange range =
        head ? HeadRecheckRange(image_begin, image_end, tracker.GetNextPageAddr(image_begin))
             : TailRecheckRange(image_begin, image_end, tracker.GetPageAddr(image_end));
    if (range.Empty()) {
        return;
    }
    (head ? image.head_hash : image.tail_hash) = XXH3_64bits(std::bit_cast<const u8*>(range.begin),
                                                             range.end - range.begin);
    image.unprotected_parts |= head ? 1 : 2;
    image.flags |= ImageFlagBits::MaybeCpuDirty;
}

bool TextureCache::UnprotectedPartsUnchanged(const Image& image) const {
    const VAddr image_begin = image.info.guest_address;
    const VAddr image_end = image_begin + image.info.guest_size;
    if (image.unprotected_parts & 1) {
        const RecheckRange range =
            HeadRecheckRange(image_begin, image_end, tracker.GetNextPageAddr(image_begin));
        if (!range.Empty() &&
            XXH3_64bits(std::bit_cast<const u8*>(range.begin), range.end - range.begin) !=
                image.head_hash) {
            return false;
        }
    }
    if (image.unprotected_parts & 2) {
        const RecheckRange range =
            TailRecheckRange(image_begin, image_end, tracker.GetPageAddr(image_end));
        if (!range.Empty() &&
            XXH3_64bits(std::bit_cast<const u8*>(range.begin), range.end - range.begin) !=
                image.tail_hash) {
            return false;
        }
    }
    return true;
}

void TextureCache::MarkAsMaybeDirty(ImageId image_id, Image& image) {
    image.flags |= ImageFlagBits::MaybeCpuDirty;
    UntrackImage(image_id);
}

void TextureCache::InvalidateMemory(VAddr addr, size_t size) {
    AlnPerfCounters::invalidations.fetch_add(1, std::memory_order_relaxed);
    std::scoped_lock lock{mutex};
    const auto pages_start = PageManager::GetPageAddr(addr);
    const auto pages_end = PageManager::GetNextPageAddr(addr + size - 1);
    ForEachImageInRegion(pages_start, pages_end - pages_start, [&](ImageId image_id, Image& image) {
        const auto image_begin = image.info.guest_address;
        const auto image_end = image.info.guest_address + image.info.guest_size;
        if (image.Overlaps(addr, size)) {
            // Modified region overlaps image, so the image was definitely accessed by this fault.
            // Untrack the image, so that the range is unprotected and the guest can write freely.
            InvalidateAlias(image);
            if (image.cpu_invalidations < 2) {
                ++image.cpu_invalidations;
            }
            if (image.cpu_invalidations >= 2 && !image.cpu_rewritten && image.info.guest_size <= RewrittenMaxBytes &&
                False(image.flags & ImageFlagBits::GpuModified) &&
                !AlnToggle::Disabled(AlnToggle::CpuRewrittenRecheck)) {
                image.cpu_rewritten = true;
            }
            image.flags |= ImageFlagBits::CpuDirty;
            UntrackImage(image_id);
            if (AlnVisualDiag::SessionActive()) {
                AlnVisualDiag::textures.NoteCpuWrite(image.info.guest_address, image.image_uid);
            }
        } else if (pages_end < image_end) {
            // This page access may or may not modify the image.
            // We should not mark it as dirty now. If it really was modified
            // it will receive more invalidations on its other pages.
            // Remove tracking from this page only.
            UntrackImageHead(image_id);
        } else if (image_begin < pages_start) {
            // This page access does not modify the image but the page should be untracked.
            // We should not mark this image as dirty now. If it really was modified
            // it will receive more invalidations on its other pages.
            UntrackImageTail(image_id);
        } else {
            // Image begins and ends on this page so it can not receive any more invalidations.
            // We will check it's hash later to see if it really was modified.
            if (image.IsTracked()) {
                SnapshotUnprotected(image, true);
            }
            MarkAsMaybeDirty(image_id, image);
        }
    });
}

void TextureCache::StampBufferWrite(Image& image, VAddr address, size_t size) {
    if (image.usage.render_target && image.Overlaps(address, size)) {
        image.buffer_write_generation = ++alias_generation;
    }
}

void TextureCache::NoteBufferWrite(VAddr address, size_t size) {
    std::scoped_lock lock{mutex};
    ForEachImageInRegion(address, size,
                         [&](ImageId, Image& image) { StampBufferWrite(image, address, size); });
}

void TextureCache::InvalidateMemoryFromGPU(VAddr address, size_t max_size) {
    // Partial buffer writes still need the image's untouched bytes in guest memory.
    ResolveReadbacks(address, max_size, true, ReadbackSource::GpuPartialWrite);
    std::scoped_lock lock{mutex};
    ForEachImageInRegion(address, max_size, [&](ImageId, Image& image) {
        StampBufferWrite(image, address, max_size);
        // Only consider images that match base address.
        // TODO: Maybe also consider subresources
        if (image.info.guest_address != address) {
            return;
        }
        // Ensure image is reuploaded when accessed again.
        InvalidateAlias(image);
        image.flags |= ImageFlagBits::GpuDirty;
    });
}

void TextureCache::UnmapMemory(VAddr cpu_addr, size_t size) {
    CancelReadbacks(cpu_addr, size);
    std::scoped_lock lk{mutex};

    ImageIds deleted_images;
    ForEachImageInRegion(cpu_addr, size, [&](ImageId id, Image&) { deleted_images.push_back(id); });
    for (const ImageId id : deleted_images) {
        // TODO: Download image data back to host.
        FreeImage(id);
    }
}

ImageId TextureCache::ResolveDepthOverlap(const ImageInfo& requested_info, BindingType binding,
                                          ImageId cache_image_id) {
    auto& cache_image = slot_images[cache_image_id];

    if (!cache_image.info.props.is_depth && !requested_info.props.is_depth) {
        return {};
    }

    const bool stencil_match =
        requested_info.props.has_stencil == cache_image.info.props.has_stencil;
    const bool bpp_match = requested_info.num_bits == cache_image.info.num_bits;

    // If an image in the cache has less slices we need to expand it
    bool recreate = cache_image.info.resources < requested_info.resources;

    switch (binding) {
    case BindingType::Texture:
        // The guest requires a depth sampled texture, but cache can offer only Rxf. Need to
        // recreate the image.
        recreate |= requested_info.props.is_depth && !cache_image.info.props.is_depth;
        break;
    case BindingType::Storage:
        // If the guest is going to use previously created depth as storage, the image needs to be
        // recreated. (TODO: Probably a case with linear rgba8 aliasing is legit)
        recreate |= cache_image.info.props.is_depth;
        break;
    case BindingType::RenderTarget:
        // Render target can have only Rxf format. If the cache contains only Dx[S8] we need to
        // re-create the image.
        ASSERT(!requested_info.props.is_depth);
        recreate |= cache_image.info.props.is_depth;
        break;
    case BindingType::DepthTarget:
        // The guest has requested previously allocated texture to be bound as a depth target.
        // In this case we need to convert Rx float to a Dx[S8] as requested
        recreate |= !cache_image.info.props.is_depth;

        // The guest is trying to bind a depth target and cache has it. Need to be sure that aspects
        // and bpp match
        recreate |= cache_image.info.props.is_depth && !(stencil_match && bpp_match);
        break;
    default:
        break;
    }

    if (recreate) {
        auto new_info = requested_info;
        new_info.resources = std::max(requested_info.resources, cache_image.info.resources);
        new_info.UpdateSize();
        const auto new_image_id = slot_images.insert(instance, runtime, slot_image_views, new_info);
        RegisterImage(new_image_id);

        // The insert can move every image: take both references again.
        auto& old_image = slot_images[cache_image_id];
        auto& new_image = slot_images[new_image_id];
        new_image.usage = old_image.usage;
        if (new_info.num_samples == 1 &&
            (new_info.resources.layers > old_image.info.resources.layers ||
             new_info.resources.levels > old_image.info.resources.levels)) {
            RefreshImage(new_image);
        }
        new_image.flags &= ~ImageFlagBits::Dirty;
        // When creating a depth buffer through overlap resolution don't clear it on first use.
        new_image.info.meta_info.htile_clear_mask = 0;
        runtime.CopyColorAndDepth(&old_image, &new_image);

        // Free the cache image.
        FreeImage(cache_image_id);
        return new_image_id;
    }

    // Will be handled by view
    return cache_image_id;
}

std::tuple<ImageId, int, int> TextureCache::ResolveOverlap(const ImageInfo& image_info,
                                                           BindingType binding,
                                                           ImageId cache_image_id,
                                                           ImageId merged_image_id) {
    auto& cache_image = slot_images[cache_image_id];
    const bool safe_to_delete =
        scheduler.CurrentTick() - cache_image.tick_accessed_last > NumFramesBeforeRemoval;

    // Equal address
    if (image_info.guest_address == cache_image.info.guest_address) {
        const u32 lhs_block_size = image_info.num_bits * image_info.num_samples;
        const u32 rhs_block_size = cache_image.info.num_bits * cache_image.info.num_samples;
        if (image_info.BlockDim() != cache_image.info.BlockDim() ||
            lhs_block_size != rhs_block_size) {
            // Very likely this kind of overlap is caused by allocation from a pool.
            if (safe_to_delete) {
                FreeImage(cache_image_id);
            }
            return {merged_image_id, -1, -1};
        }

        if (const auto depth_image_id = ResolveDepthOverlap(image_info, binding, cache_image_id)) {
            return {depth_image_id, -1, -1};
        }

        // Compressed view of uncompressed image with same block size.
        if (image_info.props.is_block && !cache_image.info.props.is_block) {
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        if (image_info.guest_size == cache_image.info.guest_size &&
            (image_info.type == AmdGpu::ImageType::Color3D ||
             cache_image.info.type == AmdGpu::ImageType::Color3D)) {
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        // The address now holds a resource of another dimensionality: no view of the cached image
        // can stand for the requested one. The cached image stays for the collector, which writes
        // back or drops what only the GPU holds.
        if (!IsViewTypeCompatible(image_info.type, cache_image.info.type)) {
            return {merged_image_id, -1, -1};
        }

        const bool pow2_padding_only =
            image_info.props.is_pow2 != cache_image.info.props.is_pow2 &&
            image_info.tile_mode == cache_image.info.tile_mode &&
            image_info.size == cache_image.info.size &&
            image_info.pitch == cache_image.info.pitch && image_info.resources.levels == 1 &&
            cache_image.info.resources.levels == 1 && image_info.resources.layers == 1 &&
            cache_image.info.resources.layers == 1;

        // Size and resources are less than or equal, use image view.
        if (image_info.pixel_format != cache_image.info.pixel_format ||
            image_info.guest_size <= cache_image.info.guest_size || pow2_padding_only) {
            auto result_id = merged_image_id ? merged_image_id : cache_image_id;
            const auto& result_image = slot_images[result_id];
            const bool is_compatible =
                IsVulkanFormatCompatible(result_image.info.pixel_format, image_info.pixel_format);
            return {is_compatible ? result_id : ImageId{}, -1, -1};
        }

        // Size and resources are greater, expand the image.
        if (image_info.type == cache_image.info.type &&
            image_info.resources > cache_image.info.resources) {
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        // Size is greater but resources are not, because the tiling mode is different.
        // Likely the address is reused for a image with a different tiling mode.
        if (image_info.tile_mode != cache_image.info.tile_mode) {
            if (safe_to_delete) {
                FreeImage(cache_image_id);
            }
            return {merged_image_id, -1, -1};
        }

        // Enhanced debug logging for unreachable case
        // Calculate expected size based on format and dimensions
        u64 expected_size =
            (static_cast<u64>(image_info.size.width) * static_cast<u64>(image_info.size.height) *
             static_cast<u64>(image_info.size.depth) * static_cast<u64>(image_info.num_bits) / 8);
        LOG_ERROR(Render_Vulkan,
                  "Unresolvable image overlap with equal memory address:\n"
                  "=== OLD IMAGE (cached) ===\n"
                  "  Address:        {:#x}\n"
                  "  Size:           {:#x} bytes\n"
                  "  Format:         {}\n"
                  "  Type:           {}\n"
                  "  Width:          {}\n"
                  "  Height:         {}\n"
                  "  Depth:          {}\n"
                  "  Pitch:          {}\n"
                  "  Mip levels:     {}\n"
                  "  Array layers:   {}\n"
                  "  Samples:        {}\n"
                  "  Tile mode:      {:#x}\n"
                  "  Block size:     {} bits\n"
                  "  Is block-comp:  {}\n"
                  "  Guest size:     {:#x}\n"
                  "  Last accessed:  tick {}\n"
                  "  Safe to delete: {}\n"
                  "  isPow2:         {}\n"
                  "  Alt tile:       {}\n"
                  "\n"
                  "=== NEW IMAGE (requested) ===\n"
                  "  Address:        {:#x}\n"
                  "  Size:           {:#x} bytes\n"
                  "  Format:         {}\n"
                  "  Type:           {}\n"
                  "  Width:          {}\n"
                  "  Height:         {}\n"
                  "  Depth:          {}\n"
                  "  Pitch:          {}\n"
                  "  Mip levels:     {}\n"
                  "  Array layers:   {}\n"
                  "  Samples:        {}\n"
                  "  Tile mode:      {:#x}\n"
                  "  Block size:     {} bits\n"
                  "  Is block-comp:  {}\n"
                  "  Guest size:     {:#x}\n"
                  "  isPow2:         {}\n"
                  "  Alt tile:       {}\n"
                  "\n"
                  "=== COMPARISON ===\n"
                  "  Same format:           {}\n"
                  "  Same type:             {}\n"
                  "  Same tile mode:        {}\n"
                  "  Same block size:       {}\n"
                  "  Same BlockDim:         {}\n"
                  "  Same pitch:            {}\n"
                  "  Same pow2:             {}\n"
                  "  Same alt tile:         {}\n"
                  "  Old resources <= new:  {} (old: {}, new: {})\n"
                  "  Old size <= new size:  {}\n"
                  "  Expected size (calc):  {} bytes\n"
                  "  Size ratio (new/expected): {:.2f}x\n"
                  "  Size ratio (new/old):  {:.2f}x\n"
                  "  Old vs expected diff:  {} bytes ({:+.2f}%)\n"
                  "  New vs expected diff:  {} bytes ({:+.2f}%)\n"
                  "  Merged image ID:       {}\n"
                  "  Binding type:          {}\n"
                  "  Current tick:          {}\n"
                  "  Age (ticks since last access): {}",

                  // Old image details
                  cache_image.info.guest_address, cache_image.info.guest_size,
                  vk::to_string(cache_image.info.pixel_format),
                  static_cast<int>(cache_image.info.type), cache_image.info.size.width,
                  cache_image.info.size.height, cache_image.info.size.depth, cache_image.info.pitch,
                  cache_image.info.resources.levels, cache_image.info.resources.layers,
                  cache_image.info.num_samples, static_cast<u32>(cache_image.info.tile_mode),
                  cache_image.info.num_bits, +cache_image.info.props.is_block,
                  cache_image.info.guest_size, cache_image.tick_accessed_last, safe_to_delete,
                  bool(cache_image.info.props.is_pow2), cache_image.info.alt_tile,

                  // New image details
                  image_info.guest_address, image_info.guest_size,
                  vk::to_string(image_info.pixel_format), static_cast<int>(image_info.type),
                  image_info.size.width, image_info.size.height, image_info.size.depth,
                  image_info.pitch, image_info.resources.levels, image_info.resources.layers,
                  image_info.num_samples, static_cast<u32>(image_info.tile_mode),
                  image_info.num_bits, image_info.props.is_block, image_info.guest_size,
                  bool(image_info.props.is_pow2), image_info.alt_tile,

                  // Comparison
                  (image_info.pixel_format == cache_image.info.pixel_format),
                  (image_info.type == cache_image.info.type),
                  (image_info.tile_mode == cache_image.info.tile_mode),
                  (image_info.num_bits == cache_image.info.num_bits),
                  (image_info.BlockDim() == cache_image.info.BlockDim()),
                  (image_info.pitch == cache_image.info.pitch),
                  (image_info.props.is_pow2 == cache_image.info.props.is_pow2),
                  (image_info.alt_tile == cache_image.info.alt_tile),
                  (cache_image.info.resources <= image_info.resources),
                  cache_image.info.resources.levels, image_info.resources.levels,
                  (cache_image.info.guest_size <= image_info.guest_size), expected_size,

                  // Size ratios
                  static_cast<double>(image_info.guest_size) / expected_size,
                  static_cast<double>(image_info.guest_size) / cache_image.info.guest_size,

                  // Difference between actual and expected sizes with percentages
                  static_cast<s64>(cache_image.info.guest_size) - static_cast<s64>(expected_size),
                  (static_cast<double>(cache_image.info.guest_size) / expected_size - 1.0) * 100.0,

                  static_cast<s64>(image_info.guest_size) - static_cast<s64>(expected_size),
                  (static_cast<double>(image_info.guest_size) / expected_size - 1.0) * 100.0,

                  merged_image_id.index, static_cast<int>(binding), scheduler.CurrentTick(),
                  scheduler.CurrentTick() - cache_image.tick_accessed_last);

        UNREACHABLE_MSG("Encountered unresolvable image overlap with equal memory address.");
    }

    // Right overlap, the image requested is a possible subresource of the image from cache.
    if (image_info.guest_address > cache_image.info.guest_address) {
        if (auto mip = image_info.MipOf(cache_image.info); mip >= 0) {
            if (auto slice = image_info.SliceOf(cache_image.info, mip); slice >= 0) {
                return {cache_image_id, mip, slice};
            }
        }

        // Image isn't a subresource but a chance overlap.
        if (safe_to_delete) {
            FreeImage(cache_image_id);
        }

        return {{}, -1, -1};
    } else {
        // Left overlap, the image from cache is a possible subresource of the image requested
        if (auto mip = cache_image.info.MipOf(image_info); mip >= 0) {
            if (auto slice = cache_image.info.SliceOf(image_info, mip); slice >= 0) {
                // We have a larger image created and a separate one, representing a subres of it
                // bound as render target. In this case we need to rebind render target.
                if (cache_image.binding.is_target) {
                    cache_image.binding.needs_rebind = 1u;
                    if (merged_image_id) {
                        GetImage(merged_image_id).binding.is_target = 1u;
                    }

                    FreeImage(cache_image_id);
                    return {merged_image_id, -1, -1};
                }

                // Without a larger image now, the requested one would later be created from guest
                // memory and lose this subresource's GPU data.
                if (!merged_image_id) {
                    merged_image_id =
                        slot_images.insert(instance, runtime, slot_image_views, image_info);
                    RegisterImage(merged_image_id);
                    RefreshImage(slot_images[merged_image_id]);
                    TrackImage(merged_image_id);
                }
                // The insert can move every image: take both references again.
                auto& subresource_image = slot_images[cache_image_id];
                auto& merged_image = slot_images[merged_image_id];
                runtime.CopyMip(&subresource_image, &merged_image, mip, slice);
                FreeImage(cache_image_id);
            }
        }
    }

    return {merged_image_id, -1, -1};
}

ImageId TextureCache::ExpandImage(const ImageInfo& info, ImageId image_id) {
    AlnPerfCounters::expansions.fetch_add(1, std::memory_order_relaxed);
    const auto new_image_id = slot_images.insert(instance, runtime, slot_image_views, info);
    RegisterImage(new_image_id);

    auto& src_image = slot_images[image_id];
    auto& new_image = slot_images[new_image_id];

    RefreshImage(new_image);
    runtime.CopyImage(&src_image, &new_image);
    gc_report.Expanded(src_image.HostBytes());

    if (src_image.binding.is_bound || src_image.binding.is_target) {
        src_image.binding.needs_rebind = 1u;
    }

    FreeImage(image_id);
    TrackImage(new_image_id);
    return new_image_id;
}

static ViewUse UseOfDesc(const TextureCache::ImageDesc& desc) {
    return desc.type == TextureCache::BindingType::Texture ||
                   desc.type == TextureCache::BindingType::Storage
               ? ViewUse::Shader
               : ViewUse::Attachment;
}

static ImageViewInfo ViewOfSubresource(ImageViewInfo view, int mip, int slice) {
    if (mip > 0) {
        view.range.base.level = mip;
    }
    if (slice > 0) {
        view.range.base.layer = slice;
    }
    return view;
}

ImageId TextureCache::FindImage(ImageDesc& desc, bool exact_fmt) {
    const auto& info = desc.info;
    ASSERT(info.guest_address != 0);

    std::scoped_lock lock{mutex};

    u64 key_hash = info.guest_address ^ info.guest_size << 17 ^ u64(info.pixel_format) << 40 ^
                   u64(info.size.width) << 24 ^ info.size.height ^ u64(desc.type) << 58 ^
                   u64(exact_fmt) << 63;
    key_hash = (key_hash ^ key_hash >> 33) * 0xFF51AFD7ED558CCDull;
    key_hash = (key_hash ^ key_hash >> 33) * 0xC4CEB9FE1A85EC53ull;
    key_hash ^= key_hash >> 33;
    auto& cached = find_image_cache[key_hash % find_image_cache.size()];
    // An exact match stays valid while that image is registered with the same description;
    // resolved overlaps (views into other images) only until any image registration changes.
    const auto still_exact = [&] {
        if (cached.view_mip >= 0 || cached.view_slice >= 0 || !cached.image_id) {
            return false;
        }
        if (!IsLiveImage(cached.image_id, cached.image_uid)) {
            return false;
        }
        const Image& image = slot_images[cached.image_id];
        return True(image.flags & ImageFlagBits::Registered) &&
               image.info.guest_address == info.guest_address &&
               image.info.guest_size == info.guest_size && image.info.size == info.size &&
               image.info.pixel_format == info.pixel_format;
    };
    if ((cached.generation == registry_generation.load(std::memory_order_relaxed) || still_exact()) &&
        cached.address == info.guest_address &&
        cached.size == info.guest_size && cached.extent == info.size &&
        cached.format == info.pixel_format && cached.type == info.type &&
        cached.exact_fmt == exact_fmt && cached.binding == desc.type &&
        cached.levels == info.resources.levels && cached.layers == info.resources.layers &&
        !AlnToggle::Disabled(AlnToggle::FindImageCache)) {
        Image& image = slot_images[cached.image_id];
        image.tick_accessed_last = scheduler.CurrentTick();
        TouchImage(image);
        if (cached.view_mip > 0) {
            desc.view_info.range.base.level = cached.view_mip;
        }
        if (cached.view_slice > 0) {
            desc.view_info.range.base.layer = cached.view_slice;
        }
        return cached.image_id;
    }

    ImageIds image_ids;
    ForEachImageInRegion(info.guest_address, info.guest_size,
                         [&](ImageId image_id, Image& image) { image_ids.push_back(image_id); });

    ImageId image_id{};

    // Check for a perfect match first
    for (const auto& cache_id : image_ids) {
        auto& cache_image = slot_images[cache_id];
        if (cache_image.info.guest_address != info.guest_address) {
            continue;
        }
        if (cache_image.info.guest_size != info.guest_size) {
            continue;
        }
        if (cache_image.info.size != info.size) {
            continue;
        }
        if (!IsVulkanFormatCompatible(cache_image.info.pixel_format, info.pixel_format) ||
            !IsExactTypeMatch(info.type, cache_image.info.type, info.size)) {
            continue;
        }
        if (exact_fmt && info.pixel_format != cache_image.info.pixel_format) {
            continue;
        }
        image_id = cache_id;
    }

    // Try to resolve overlaps (if any)
    int view_mip{-1};
    int view_slice{-1};
    if (!image_id) {
        for (const auto& cache_id : image_ids) {
            view_mip = -1;
            view_slice = -1;

            const auto& merged_info = image_id ? slot_images[image_id].info : info;
            auto [overlap_image_id, overlap_view_mip, overlap_view_slice] =
                ResolveOverlap(merged_info, desc.type, cache_id, image_id);
            if (overlap_image_id) {
                image_id = overlap_image_id;
                view_mip = overlap_view_mip;
                view_slice = overlap_view_slice;
            }
        }
    }

    if (image_id) {
        Image& image_resolved = slot_images[image_id];
        if (exact_fmt && info.pixel_format != image_resolved.info.pixel_format) {
            // Cannot reuse this image as we need the exact requested format.
            image_id = {};
            view_mip = view_slice = -1;
        } else if (ValidateImageView(instance, ViewOfSubresource(desc.view_info, view_mip, view_slice),
                                     image_resolved, UseOfDesc(desc)) != ViewVerdict::Valid) {
            // Vulkan has no such view of this image: a new one is created beside it.
            image_id = {};
            view_mip = view_slice = -1;
        } else if (!CoversResources(image_resolved.info.resources, info.resources)) {
            // The image was clearly picked up wrong.
            FreeImage(image_id);
            image_id = {};
            view_mip = view_slice = -1;
            LOG_WARNING(Render_Vulkan, "Image overlap resolve failed");
        }
    }
    // Create and register a new image
    if (!image_id) {
        image_id = slot_images.insert(instance, runtime, slot_image_views, info);
        RegisterImage(image_id);
        const EvictedImage evicted{info.guest_address, info.guest_size,
                                   static_cast<u32>(info.pixel_format)};
        if (eviction_history.Recreated(evicted)) {
            gc_session.Recreated(evicted);
            gc_report.Recreated(info.guest_size);
            AlnPerfCounters::recreations.fetch_add(1, std::memory_order_relaxed);
        }
    }

    Image& image = slot_images[image_id];
    image.tick_accessed_last = scheduler.CurrentTick();
    TouchImage(image);

    // If the image requested is a subresource of the image from cache record its location.
    if (view_mip > 0) {
        desc.view_info.range.base.level = view_mip;
    }
    if (view_slice > 0) {
        desc.view_info.range.base.layer = view_slice;
    }

    cached = FindImageCacheEntry{
        .address = info.guest_address,
        .size = info.guest_size,
        .extent = info.size,
        .format = info.pixel_format,
        .type = info.type,
        .exact_fmt = exact_fmt,
        .binding = desc.type,
        .levels = info.resources.levels,
        .layers = info.resources.layers,
        .generation = registry_generation.load(std::memory_order_relaxed),
        .image_id = image_id,
        .image_uid = image.image_uid,
        .view_mip = view_mip,
        .view_slice = view_slice,
    };
    return image_id;
}

ImageId TextureCache::FindImageFromRange(VAddr address, size_t size, bool ensure_valid) {
    ImageIds image_ids;
    ForEachImageInRegion(address, size, [&](ImageId image_id, Image& image) {
        if (image.info.guest_address != address) {
            return;
        }
        if (ensure_valid && !image.SafeToDownload()) {
            return;
        }
        image_ids.push_back(image_id);
    });
    if (image_ids.size() == 1) {
        // Sometimes image size might not exactly match with requested buffer size
        // If we only found 1 candidate image use it without too many questions.
        return image_ids.back();
    }
    if (!image_ids.empty()) {
        for (s32 i = 0; i < image_ids.size(); ++i) {
            Image& image = slot_images[image_ids[i]];
            if (image.info.guest_size == size) {
                return image_ids[i];
            }
        }
        LOG_WARNING(Render_Vulkan,
                    "Failed to find exact image match for copy addr={:#x}, size={:#x}", address,
                    size);
    }
    return {};
}

ImageView& TextureCache::FindTexture(ImageId image_id, const ImageDesc& desc, ViewMemo* memo,
                                     bool refresh) {
    Image& image = slot_images[image_id];
    if (desc.type == BindingType::Storage) {
        image.flags |= ImageFlagBits::GpuModified;
        if (readback_linear_images && (!image.info.props.is_tiled || image.info.size.width <= 8) &&
            image.info.guest_address != 0) {
            std::unique_lock lk{download_images_mutex};
            download_images.emplace(image_id);
        }
    }
    if (refresh) {
        UpdateImage(image_id);
    }
    if (desc.type == BindingType::Storage) {
        PublishAliasWrite(image_id);
    }
    if (memo && !AlnToggle::Disabled(AlnToggle::TextureViewMemo)) {
        if (memo->image_id == image_id && memo->backing == image.backing && memo->view_id) {
            return slot_image_views[memo->view_id];
        }
        ImageView& view = image.FindView(desc.view_info);
        const auto& ids = image.backing->image_view_ids;
        const u32 last = image.backing->last_view;
        memo->image_id = image_id;
        memo->backing = image.backing;
        memo->view_id = last < ids.size() && &slot_image_views[ids[last]] == &view ? ids[last]
                                                                                    : ids.back();
        return view;
    }
    return image.FindView(desc.view_info);
}

ImageView& TextureCache::FindRenderTarget(ImageId image_id, const ImageDesc& desc) {
    Image& image = slot_images[image_id];
    image.flags |= ImageFlagBits::GpuModified;
    if (readback_linear_images && (!image.info.props.is_tiled || image.info.size.width <= 8)) {
        std::unique_lock lk{download_images_mutex};
        download_images.emplace(image_id);
    }
    image.usage.render_target = 1u;
    UpdateImage(image_id);
    PublishAliasWrite(image_id);

    // Register meta data for this color buffer
    if (desc.info.meta_info.cmask_addr) {
        surface_metas.emplace(desc.info.meta_info.cmask_addr,
                              MetaDataInfo{.type = MetaType::CMask});
        image.info.meta_info.cmask_addr = desc.info.meta_info.cmask_addr;
    }

    if (desc.info.meta_info.fmask_addr) {
        surface_metas.emplace(desc.info.meta_info.fmask_addr,
                              MetaDataInfo{.type = MetaType::FMask});
        image.info.meta_info.fmask_addr = desc.info.meta_info.fmask_addr;
    }

    return image.FindView(desc.view_info, false);
}

ImageView& TextureCache::FindDepthTarget(ImageId image_id, const ImageDesc& desc) {
    Image& image = slot_images[image_id];
    image.flags |= ImageFlagBits::GpuModified;
    image.usage.depth_target = 1u;
    UpdateImage(image_id);

    // Register meta data for this depth buffer
    if (desc.info.meta_info.htile_addr) {
        surface_metas.emplace(desc.info.meta_info.htile_addr,
                              MetaDataInfo{.type = MetaType::HTile,
                                           .clear_mask = image.info.meta_info.htile_clear_mask});
        image.info.meta_info.htile_addr = desc.info.meta_info.htile_addr;
    }

    AssociateStencil(image_id, desc.info);

    return slot_images[image_id].FindView(desc.view_info, false);
}

void TextureCache::AssociateStencil(ImageId depth_id, const ImageInfo& depth_info) {
    if (depth_info.stencil_addr == 0 || depth_info.stencil_addr == depth_info.guest_address ||
        !depth_info.props.has_stencil || depth_info.stencil_size == 0) {
        return;
    }
    ImageId stencil_id{};
    ForEachImageInRegion(
        depth_info.stencil_addr, depth_info.stencil_size, [&](ImageId image_id, Image& image) {
            if (image.info.guest_address != depth_info.stencil_addr) {
                return;
            }
            if (image.info.pixel_format == vk::Format::eUndefined ||
                Vulkan::LiverpoolToVK::IsFormatStencilCompatible(image.info.pixel_format)) {
                stencil_id = image_id;
            }
        });
    if (!stencil_id) {
        ImageInfo info{};
        info.guest_address = depth_info.stencil_addr;
        info.guest_size = depth_info.stencil_size;
        info.size = depth_info.size;
        stencil_id = slot_images.insert(instance, runtime, slot_image_views, info);
        RegisterImage(stencil_id);
    }
    Image& stencil_image = slot_images[stencil_id];
    TouchImage(stencil_image);
    const u64 depth_uid = slot_images[depth_id].image_uid;
    if (stencil_image.depth_id != depth_id || stencil_image.depth_uid != depth_uid) {
        stencil_image.AssociateDepth(depth_id, depth_uid);
        ++registry_generation;
    }
}

void TextureCache::RefreshImage(Image& image) {
    if (False(image.flags & ImageFlagBits::Dirty) || image.info.num_samples > 1) {
        return;
    }
    ResolveReadbacks(image.info.guest_address, image.info.guest_size, true,
                     ReadbackSource::ImageRefresh);
    AlnStats::Timer timer{AlnStats::t_refresh};

    RENDERER_TRACE;
    TRACE_HINT(fmt::format("{:x}:{:x}", image.info.guest_address, image.info.guest_size));

    const bool is_gpu_modified = True(image.flags & ImageFlagBits::GpuModified);
    const bool is_gpu_dirty = True(image.flags & ImageFlagBits::GpuDirty);
    const u8* const guest_bytes = std::bit_cast<const u8*>(image.info.guest_address);
    const bool small_image = image.info.guest_size <= RewrittenMaxBytes;

    if (True(image.flags & ImageFlagBits::MaybeCpuDirty) &&
        False(image.flags & ImageFlagBits::CpuDirty) && image.unprotected_parts != 0) {
        const bool unchanged = UnprotectedPartsUnchanged(image);
        image.unprotected_parts = 0;
        AlnVisualDiag::NoteTextureCheck(AlnVisualDiag::Check::PartialPage, RecheckFinding(image, unchanged),
                                        image.info.guest_address, image.info.guest_size, image.image_uid,
                                        DiagImage(image.info));
        if (unchanged && False(image.flags & ImageFlagBits::GpuDirty)) {
            image.flags &= ~ImageFlagBits::MaybeCpuDirty;
            return;
        }
    } else if (True(image.flags & ImageFlagBits::MaybeCpuDirty) &&
               False(image.flags & ImageFlagBits::CpuDirty)) {
        const bool unchanged = image.uploaded_content.Unchanged(
            std::bit_cast<const u8*>(image.info.guest_address), image.info.guest_size);
        AlnVisualDiag::NoteTextureCheck(AlnVisualDiag::Check::OnePage, RecheckFinding(image, unchanged),
                                        image.info.guest_address, image.info.guest_size, image.image_uid,
                                        DiagImage(image.info));
        if (unchanged && False(image.flags & ImageFlagBits::GpuDirty)) {
            image.flags &= ~ImageFlagBits::MaybeCpuDirty;
            return;
        }
    }
    // Rewritten tables change and change back between uses: an upload of the same bytes would only cost CPU and GPU
    // time, and the image already holds exactly them.
    const bool gpu_source =
        is_gpu_modified || is_gpu_dirty ||
        buffer_cache.IsRegionGpuModified(image.info.guest_address, image.info.guest_size);
    if (!gpu_source && !image.usage.storage && small_image &&
        image.uploaded_content.Unchanged(guest_bytes, image.info.guest_size)) {
        image.unprotected_parts = 0;
        image.flags &= ~ImageFlagBits::Dirty;
        return;
    }
    image.unprotected_parts = 0;
    const AlnPerfCounters::Scoped upload_timing{AlnPerfCounters::image_upload};

    const u32 num_layers = image.info.resources.layers;
    const u32 num_mips = image.info.resources.levels;
    const bool keep_upload_hash =
        !gpu_source && small_image && !AlnToggle::Disabled(AlnToggle::SmallImageSnapshot);

    AlnStats::image_upload_bytes.fetch_add(image.info.guest_size, std::memory_order_relaxed);
    boost::container::small_vector<vk::BufferImageCopy, 14> image_copies;
    for (u32 m = 0; m < num_mips; m++) {
        const u32 width = std::max(image.info.size.width >> m, 1u);
        const u32 height = std::max(image.info.size.height >> m, 1u);
        const u32 depth =
            image.info.props.is_volume ? std::max(image.info.size.depth >> m, 1u) : 1u;
        const auto [mip_size, mip_pitch, mip_height, mip_offset] = image.info.mips_layout[m];

        // Protect GPU modified resources from accidental CPU reuploads.
        if (is_gpu_modified && !is_gpu_dirty) {
            const u8* addr = std::bit_cast<u8*>(image.info.guest_address);
            const u64 hash = XXH3_64bits(addr + mip_offset, mip_size);
            if (image.mip_hashes[m] == hash) {
                continue;
            }
            image.mip_hashes[m] = hash;
        }

        const u32 extent_width = mip_pitch ? std::min(mip_pitch, width) : width;
        const u32 extent_height = mip_height ? std::min(mip_height, height) : height;
        image_copies.push_back({
            .bufferOffset = mip_offset,
            .bufferRowLength = mip_pitch,
            .bufferImageHeight = mip_height,
            .imageSubresource{
                .aspectMask = image.aspect_mask & ~vk::ImageAspectFlagBits::eStencil,
                .mipLevel = m,
                .baseArrayLayer = 0,
                .layerCount = num_layers,
            },
            .imageOffset = {0, 0, 0},
            .imageExtent = {extent_width, extent_height, depth},
        });
    }

    if (image_copies.empty()) {
        if (gpu_source) {
            image.uploaded_content.Invalidate();
        }
        image.flags &= ~ImageFlagBits::Dirty;
        return;
    }

    scheduler.EndRendering();

    const Buffer* in_buffer{};
    u64 in_offset{};
    u64 upload_hash = 0;
    bool have_upload_hash = false;
    std::tie(in_buffer, in_offset) =
        buffer_cache.ObtainBufferForImage(image.info.guest_address, image.info.guest_size);
    if (!in_buffer) {
        NoteUpload(image, 0, false);
        image.uploaded_content.Invalidate();
        return;
    }
    // One snapshot per draw, taken where the command is recorded: the guest may not write this
    // range again until a fence this recording precedes. A second read would only move the draw
    // to a later generation, and the previous upload is a different one.
    if (keep_upload_hash &&
        in_offset + image.info.guest_size <= in_buffer->mapped_data.size()) {
        upload_hash =
            UploadedContent::Hash(in_buffer->mapped_data.data() + in_offset, image.info.guest_size);
        have_upload_hash = true;
    }
    const auto [buffer, offset] =
        tile_manager.DetileImage(buffer_cache, in_buffer, in_offset, image.info);
    for (auto& copy : image_copies) {
        copy.bufferOffset += offset;
    }

    NoteUpload(image, upload_hash, have_upload_hash);
    runtime.UploadImage(&image, buffer, image_copies);
    if (have_upload_hash) {
        image.uploaded_content.Uploaded(upload_hash);
    } else {
        image.uploaded_content.Invalidate();
    }
}

vk::Sampler TextureCache::GetSampler(const AmdGpu::Sampler& sampler,
                                     AmdGpu::BorderColorBuffer border_color_base,
                                     const bool is_depth, float extra_lod_bias) {
    // Compare and plain uses of one S# need separate samplers; so do extra LOD biases.
    const u64 hash = HashCombine(HashCombine(XXH3_64bits(&sampler, sizeof(sampler)), is_depth),
                                 u64(std::bit_cast<u32>(extra_lod_bias)));

    std::scoped_lock lock{samplers_mutex};
    const auto [it, new_sampler] = samplers.try_emplace(hash, instance, sampler, border_color_base,
                                                        is_depth, extra_lod_bias);
    if (new_sampler) {
        it.value().lru_id = sampler_lru_cache.Insert(hash, gc_tick);
    } else {
        sampler_lru_cache.Touch(it->second.lru_id, gc_tick);
    }
    it.value().last_use_tick = scheduler.CurrentTick();

    return it->second.Handle();
}

void TextureCache::RegisterImage(ImageId image_id) {
    AlnStats::images_registered.fetch_add(1, std::memory_order_relaxed);
    Image& image = slot_images[image_id];
    ASSERT_MSG(False(image.flags & ImageFlagBits::Registered),
               "Trying to register an already registered image");
    image.flags |= ImageFlagBits::Registered;
    ++registry_generation;
    total_used_memory += Common::AlignUp(image.info.guest_size, 1024);
    image.lru_id = lru_cache.Insert(image_id, gc_tick);
    image.lru_touched_tick = gc_tick;

    AliasState* state{};
    u32 aliases{};
    bool inserted{};
    ForEachAlias(image, [&](ImageId candidate_id, Image& candidate) {
        if (!state) {
            auto result = alias_states.try_emplace(image.info.guest_address);
            state = std::addressof(result.first.value());
            inserted = result.second;
        }
        ++aliases;
        candidate.flags |= ImageFlagBits::Aliased;
        if (!IsLiveImage(state->backing, state->backing_uid) ||
            slot_images[state->backing].alias_generation < candidate.alias_generation) {
            state->backing = candidate_id, state->backing_uid = candidate.image_uid;
        }
    });
    if (state) {
        image.flags |= ImageFlagBits::Aliased;
        state->members = inserted ? aliases + 1 : state->members + 1;
    }

    ForEachPage(image.info.guest_address, image.info.guest_size,
                [this, image_id](u64 page) { page_table[page].push_back(image_id); });
}

void TextureCache::UnregisterImage(ImageId image_id) {
    Image& image = slot_images[image_id];
    ASSERT_MSG(True(image.flags & ImageFlagBits::Registered),
               "Trying to unregister an already unregistered image");
    image.flags &= ~ImageFlagBits::Registered;
    ++registry_generation;
    lru_cache.Free(image.lru_id);
    total_used_memory -= Common::AlignUp(image.info.guest_size, 1024);
    ForEachPage(image.info.guest_address, image.info.guest_size, [this, image_id](u64 page) {
        const auto page_it = page_table.find(page);
        if (page_it == nullptr) {
            UNREACHABLE_MSG("Unregistering unregistered page=0x{:x}", page << PageShift);
            return;
        }
        auto& image_ids = *page_it;
        const auto vector_it = std::ranges::find(image_ids, image_id);
        if (vector_it == image_ids.end()) {
            ASSERT_MSG(false, "Unregistering unregistered image in page=0x{:x}", page << PageShift);
            return;
        }
        image_ids.erase(vector_it);
    });
}

void TextureCache::TrackImage(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_begin = image.info.guest_address;
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (image_begin == image.track_addr && image_end == image.track_addr_end) {
        return;
    }

    if (!image.IsTracked()) {
        // Re-track the whole image
        image.track_addr = image_begin;
        image.track_addr_end = image_end;
        tracker.UpdatePageWatchers<1>(image_begin, image.info.guest_size);
    } else {
        if (image_begin < image.track_addr) {
            TrackImageHead(image_id);
        }
        if (image.track_addr_end < image_end) {
            TrackImageTail(image_id);
        }
    }
}

void TextureCache::TrackImageHead(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_begin = image.info.guest_address;
    if (image_begin == image.track_addr) {
        return;
    }
    ASSERT(image.track_addr != 0 && image_begin < image.track_addr);
    const auto size = image.track_addr - image_begin;
    image.track_addr = image_begin;
    tracker.UpdatePageWatchers<1>(image_begin, size);
}

void TextureCache::TrackImageTail(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (image_end == image.track_addr_end) {
        return;
    }
    ASSERT(image.track_addr_end != 0 && image.track_addr_end < image_end);
    const auto addr = image.track_addr_end;
    const auto size = image_end - image.track_addr_end;
    image.track_addr_end = image_end;
    tracker.UpdatePageWatchers<1>(addr, size);
}

void TextureCache::UntrackImage(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!image.IsTracked()) {
        return;
    }
    const auto addr = image.track_addr;
    const auto size = image.track_addr_end - image.track_addr;
    image.track_addr = 0;
    image.track_addr_end = 0;
    if (size != 0) {
        tracker.UpdatePageWatchers<false>(addr, size);
    }
}

void TextureCache::UntrackImageHead(ImageId image_id) {
    auto& image = slot_images[image_id];
    const auto image_begin = image.info.guest_address;
    if (!image.IsTracked() || image_begin < image.track_addr) {
        return;
    }
    SnapshotUnprotected(image, true);
    const auto addr = tracker.GetNextPageAddr(image_begin);
    const auto size = addr - image_begin;
    image.track_addr = addr;
    if (image.track_addr == image.track_addr_end) {
        // This image spans only 2 pages and both are modified,
        // but the image itself was not directly affected.
        // Cehck its hash later.
        MarkAsMaybeDirty(image_id, image);
    }
    tracker.UpdatePageWatchers<false>(image_begin, size);
}

void TextureCache::UntrackImageTail(ImageId image_id) {
    auto& image = slot_images[image_id];
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (!image.IsTracked() || image.track_addr_end < image_end) {
        return;
    }
    SnapshotUnprotected(image, false);
    ASSERT(image.track_addr_end != 0);
    const auto addr = tracker.GetPageAddr(image_end);
    const auto size = image_end - addr;
    image.track_addr_end = addr;
    if (image.track_addr == image.track_addr_end) {
        // This image spans only 2 pages and both are modified,
        // but the image itself was not directly affected.
        // Cehck its hash later.
        MarkAsMaybeDirty(image_id, image);
    }
    tracker.UpdatePageWatchers<false>(addr, size);
}

void TextureCache::GarbageCollectImages() {
    AlnStats::Timer gc_timer{AlnStats::t_gc};
    u64 budget_now = 0;
    const bool reports_usage = instance.CanReportMemoryUsage();
    if (reports_usage) {
        const Vulkan::DeviceMemoryState state = instance.GetDeviceMemoryState();
        total_used_memory = state.usage;
        budget_now = state.budget;
        // aln: on integrated GPUs the usage covers system-memory heaps holding much more than
        // images (buffers backing guest memory), so it is compared with the driver's current budget
        // rather than the startup budget.
        if (instance.IsIntegrated() && budget_now != 0) {
            trigger_gc_memory = budget_now / 10 * 7;
            pressure_gc_memory = budget_now / 100 * 85;
            critical_gc_memory = budget_now / 100 * 95;
        }
    }
    GcLimits limits{pressure_gc_memory, critical_gc_memory, trigger_gc_memory};
    if (reports_usage && !instance.IsIntegrated()) {
        const GcPassMarks marks =
            DiscreteGcMarks(startup_gc_thresholds, budget_now, total_used_memory,
                            device_image_bytes.load(std::memory_order_relaxed));
        limits = marks.limits;
        trigger_gc_memory = marks.trigger;
        pressure_gc_memory = limits.pressure;
        critical_gc_memory = limits.critical;
    }
    PublishMemorySnapshot(budget_now, limits);
    const bool recovery = memory_recovery_requested.exchange(false, std::memory_order_acq_rel);
    if (total_used_memory < trigger_gc_memory && !recovery) {
        return;
    }
    const u64 usage_before = total_used_memory;
    const u64 pending_release =
        reports_usage ? pending_release_bytes.load(std::memory_order_relaxed) : 0;
    const u64 effective_usage = GcEffectiveUsage(usage_before, pending_release);
    if (recovery) {
        limits = GcRecoveryLimits();
    } else {
        limits.stop_below = GcIdleFloor(trigger_gc_memory, limits.pressure);
    }
    if (!gc_schedule.Due(recovery, effective_usage, limits, gc_tick)) {
        return;
    }
    if (recovery) {
        gc_report.Recovery();
    }
    std::scoped_lock lock{mutex};
    u64 pass_usage = effective_usage;
    const auto verdict = [](const Image& image) {
        return ClassifyForEviction(EvictionState(image.flags, image.info.IsTiled()));
    };
    const auto classify = [this, &verdict](ImageId image_id) {
        auto& image = slot_images[image_id];
        ResolveReadbacks(image.info.guest_address, image.info.guest_size, true,
                         ReadbackSource::CacheCleanup);
        return verdict(image).candidate;
    };
    size_t written_back = 0;
    const auto evict = [this, reports_usage, &pass_usage, &verdict, &written_back](ImageId image_id,
                                                                                   bool write_back) {
        const Image& image = slot_images[image_id];
        const u64 freed_bytes =
            reports_usage ? image.HostBytes() : Common::AlignUp(image.info.guest_size, 1024);
        const EvictedContent content = verdict(image).content;
        gc_report.Evicted(content);
        gc_session.Evicted(content);
        if (content == EvictedContent::GpuOnlyDropped) {
            gc_report.Dropped({image.info.guest_address, image.info.size.width,
                               image.info.size.height, static_cast<u32>(image.info.pixel_format),
                               bool(image.usage.render_target), bool(image.usage.storage),
                               bool(image.usage.depth_target), image.info.IsTiled()});
        }
        eviction_history.Evicted({image.info.guest_address, image.info.guest_size,
                                  static_cast<u32>(image.info.pixel_format)});
        if (write_back) {
            // aln: synchronously, while the image still protects its pages. A deferred
            // write-back landed after FreeImage had unprotected them, over whatever the game
            // had meanwhile stored there (e.g. its heap after unloading an area).
            DownloadImageMemory(image_id, true);
            ++written_back;
        }
        FreeImage(image_id);
        pass_usage = pass_usage > freed_bytes ? pass_usage - freed_bytes : 0;
    };
    const GcRun run = CollectUnused(lru_cache, gc_tick, limits,
                                    [&pass_usage] { return pass_usage; }, classify, evict);
    gc_schedule.RecordPass(gc_tick, pass_usage, run);
    if (run.pressured || run.evicted != 0 || written_back != 0) {
        gc_report.Pass(effective_usage, run.evicted, written_back);
        AlnPerfCounters::gc_passes.fetch_add(1, std::memory_order_relaxed);
        AlnPerfCounters::evictions.fetch_add(run.evicted, std::memory_order_relaxed);
    }
    const auto now = GcReport::Clock::now();
    if (gc_report.Due(now)) {
        const BufferCache::BackingBytes backing = buffer_cache.ArenaBackingBytes();
        GcCacheSize cache{.device_image_bytes = device_image_bytes.load(),
                          .awaiting_release_bytes = pending_release_bytes.load(),
                          .budget_bytes = budget_now,
                          .backing_device_local_bytes = backing.device_local,
                          .backing_system_bytes = backing.system};
        for (const Image& image : slot_images) {
            ++cache.images;
            cache.image_bytes += image.HostBytes();
        }
        const auto format_name = [](u32 format) { return vk::to_string(vk::Format(format)); };
        aln_log_line(stdout, gc_report.Take(now, limits, cache, format_name).c_str());
    }
}

// At most every few seconds: the line a performance incident quotes. Summing the cache walks every image.
void TextureCache::PublishMemorySnapshot(u64 budget_now, const GcLimits& limits) {
    constexpr auto Period = std::chrono::seconds(5);
    const auto now = std::chrono::steady_clock::now();
    if (memory_snapshot_at.time_since_epoch().count() != 0 && now - memory_snapshot_at < Period) {
        return;
    }
    memory_snapshot_at = now;
    const BufferCache::BackingBytes backing = buffer_cache.ArenaBackingBytes();
    GcMemorySnapshot snapshot{
        .heap_bytes = instance.GetCountedHeapBytes(),
        .budget_bytes = budget_now,
        .usage_bytes = instance.CanReportMemoryUsage() ? total_used_memory : 0,
        .device_image_bytes = device_image_bytes.load(std::memory_order_relaxed),
        .awaiting_release_bytes = pending_release_bytes.load(std::memory_order_relaxed),
        .backing_device_local_bytes = backing.device_local,
        .backing_system_bytes = backing.system,
        .marks = {limits, trigger_gc_memory},
    };
    std::string text;
    {
        std::scoped_lock lock{mutex};
        for (const Image& image : slot_images) {
            ++snapshot.cache_images;
            snapshot.cache_image_bytes += image.HostBytes();
        }
        const auto format_name = [](u32 format) { return vk::to_string(vk::Format(format)); };
        text = GcMemoryText(snapshot, gc_session, format_name);
    }
    std::scoped_lock lock{AlnGpuTime::shared.mutex};
    AlnGpuTime::shared.memory = std::move(text);
}

void TextureCache::GarbageCollectSamplers() {
    total_used_samplers = samplers.size();
    if (total_used_samplers < trigger_gc_samplers) {
        return;
    }
    std::scoped_lock lock{samplers_mutex};
    // A sampler a recorded draw still uses lives until the GPU has finished that draw.
    const auto classify = [this](u64 hash) {
        return scheduler.IsFree(samplers.at(hash).last_use_tick) ? GcCandidate::Free
                                                                 : GcCandidate::Pinned;
    };
    // A draw stamped before a submit is recorded into a later tick, so the handle is retired like an image.
    const auto evict = [this](u64 hash, bool) {
        const auto it = samplers.find(hash);
        sampler_lru_cache.Free(it->second.lru_id);
        scheduler.DeferOperation([retired = std::move(it.value())] {});
        samplers.erase(it);
        --total_used_samplers;
    };
    CollectUnused(sampler_lru_cache, gc_tick, {pressure_gc_samplers, critical_gc_samplers},
                  [this] { return total_used_samplers; }, classify, evict);
}

void TextureCache::RunGarbageCollector() {
    SCOPE_EXIT {
        ++gc_tick;
    };

    GarbageCollectImages();
    GarbageCollectSamplers();
}

void TextureCache::TouchImage(const Image& image) {
    if (image.lru_touched_tick == gc_tick) {
        return;
    }
    image.lru_touched_tick = gc_tick;
    lru_cache.Touch(image.lru_id, gc_tick);
}

void TextureCache::DeleteImage(ImageId image_id) {
    Image& image = slot_images[image_id];
    CancelReadbacks(image.info.guest_address, image.info.guest_size);
    ASSERT_MSG(!image.IsTracked(), "Image was not untracked");
    ASSERT_MSG(False(image.flags & ImageFlagBits::Registered), "Image was not unregistered");

    const auto alias_it = True(image.flags & ImageFlagBits::Aliased)
                              ? alias_states.find(image.info.guest_address)
                              : alias_states.end();
    if (alias_it != alias_states.end()) {
        AliasState& state = alias_it.value();
        // ponytail: no copy here (DeleteImage also runs on guest threads through UnmapMemory,
        // which must not record commands); the aliases then re-read guest memory.
        if ((state.writer == image_id && state.writer_uid == image.image_uid) ||
            (state.backing == image_id && state.backing_uid == image.image_uid)) {
            state.ResetAuthority();
        }
        if (state.members <= 2) {
            ForEachAlias(image, [](ImageId, Image& candidate) {
                candidate.flags &= ~ImageFlagBits::Aliased;
            });
            alias_states.erase(alias_it);
        } else {
            --state.members;
        }
    }

    // Remove any registered meta areas.
    const auto& meta_info = image.info.meta_info;
    if (meta_info.cmask_addr) {
        surface_metas.erase(meta_info.cmask_addr);
    }
    if (meta_info.fmask_addr) {
        surface_metas.erase(meta_info.fmask_addr);
    }
    if (meta_info.htile_addr) {
        surface_metas.erase(meta_info.htile_addr);
    }

    {
        std::unique_lock lk{download_images_mutex};
        if (download_images.contains(image_id)) {
            download_images.erase(image_id);
        }
    }

    // Reclaim image and any image views it references.
    const u64 release_bytes = image.HostBytes();
    pending_release_bytes.fetch_add(release_bytes, std::memory_order_relaxed);
    scheduler.DeferOperation([this, image_id, release_bytes] {
        Image& image = slot_images[image_id];
        for (auto& backing : image.backing_images) {
            for (const ImageViewId image_view_id : backing.image_view_ids) {
                slot_image_views.erase(image_view_id);
            }
        }
        slot_images.erase(image_id);
        pending_release_bytes.fetch_sub(release_bytes, std::memory_order_relaxed);
    });
}

} // namespace VideoCore
