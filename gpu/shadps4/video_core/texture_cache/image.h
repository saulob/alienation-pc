// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/enum.h"
#include "common/incremental_id.h"
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/texture_cache/image_gc.h"
#include "video_core/texture_cache/image_info.h"
#include "video_core/texture_cache/image_view.h"
#include "video_core/texture_cache/uploaded_content.h"

#include <atomic>
#include <deque>
#include <functional>
#include <optional>
#include <boost/container/small_vector.hpp>
#include <boost/container/static_vector.hpp>

namespace Vulkan {
class Instance;
class Runtime;
} // namespace Vulkan

VK_DEFINE_HANDLE(VmaAllocation)
VK_DEFINE_HANDLE(VmaAllocator)

struct VmaAllocationCreateInfo;

namespace VideoCore {

enum ImageFlagBits : u32 {
    Empty = 0,
    MaybeCpuDirty = 1 << 0, ///< The page this image is in was touched before the image address
    CpuDirty = 1 << 1,      ///< Contents have been modified from the CPU
    GpuDirty = 1 << 2, ///< Contents have been modified from the GPU (valid data in buffer cache)
    Dirty = MaybeCpuDirty | CpuDirty | GpuDirty,
    GpuModified = 1 << 3, ///< Contents have been modified from the GPU
    Registered = 1 << 6,  ///< True when the image is registered
    Picked = 1 << 7,      ///< Temporary flag to mark the image as picked
    Aliased = 1 << 8,     ///< aln: another image has the same guest address (alias_states)
};
DECLARE_ENUM_FLAG_OPERATORS(ImageFlagBits)

constexpr GcImageState EvictionState(ImageFlagBits flags, bool tiled) {
    return {
        .gpu_modified = True(flags & ImageFlagBits::GpuModified),
        .cpu_dirty = True(flags & ImageFlagBits::CpuDirty),
        .maybe_cpu_dirty = True(flags & ImageFlagBits::MaybeCpuDirty),
        .gpu_dirty = True(flags & ImageFlagBits::GpuDirty),
        .tiled = tiled,
    };
}

/// Bytes held by live UniqueImages (VMA allocation sizes), whoever owns them.
inline std::atomic<u64> device_image_bytes{0};

/// Allocates through `attempt`: within the memory budget, then over it, then in system memory, so a
/// full card degrades performance instead of ending the game. Returns the last attempt's result.
VkResult AllocateImageWithFallback(const vk::ImageCreateInfo& image_ci,
                                   const std::function<VkResult(const VmaAllocationCreateInfo&)>& attempt);

struct UniqueImage {
    explicit UniqueImage() = default;
    explicit UniqueImage(vk::Device device, VmaAllocator allocator)
        : device{device}, allocator{allocator} {}
    ~UniqueImage();

    UniqueImage(const UniqueImage&) = delete;
    UniqueImage& operator=(const UniqueImage&) = delete;

    UniqueImage(UniqueImage&& other)
        : allocator{std::exchange(other.allocator, VK_NULL_HANDLE)},
          allocation{std::exchange(other.allocation, VK_NULL_HANDLE)},
          image{std::exchange(other.image, VK_NULL_HANDLE)}, image_ci{std::move(other.image_ci)},
          size_bytes{std::exchange(other.size_bytes, 0)} {}
    UniqueImage& operator=(UniqueImage&& other) {
        if (this == &other) return *this;
        Destroy();
        device = other.device;
        image = std::exchange(other.image, VK_NULL_HANDLE);
        allocator = std::exchange(other.allocator, VK_NULL_HANDLE);
        allocation = std::exchange(other.allocation, VK_NULL_HANDLE);
        image_ci = std::move(other.image_ci);
        size_bytes = std::exchange(other.size_bytes, 0);
        return *this;
    }

    void Create(const vk::ImageCreateInfo& image_ci);

    void Destroy();

    operator vk::Image() const {
        return image;
    }

    operator bool() const {
        return image;
    }

public:
    vk::Device device{};
    VmaAllocator allocator{};
    VmaAllocation allocation{};
    vk::Image image{};
    vk::ImageCreateInfo image_ci{};
    vk::DeviceSize size_bytes{};
};

struct Image {
    explicit Image(const Vulkan::Instance& instance, Vulkan::Runtime& runtime,
                   Common::SlotVector<ImageView>& slot_image_views, const ImageInfo& info);
    /// Subresource state and links only: no Vulkan image, view or runtime.
    explicit Image(const ImageInfo& info);
    ~Image();

    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;

    Image(Image&&) = default;
    Image& operator=(Image&&) = default;

    bool Overlaps(VAddr overlap_cpu_addr, size_t overlap_size) const noexcept {
        const VAddr overlap_end = overlap_cpu_addr + overlap_size;
        const auto image_addr = info.guest_address;
        const auto image_end = info.guest_address + info.guest_size;
        return image_addr < overlap_end && overlap_cpu_addr < image_end;
    }

    vk::Image GetImage() const {
        return backing->image.image;
    }

    vk::DeviceSize GetHostImageSize() const {
        return backing->image.size_bytes;
    }

    /// Device memory of every backing of this image.
    u64 HostBytes() const {
        return host_bytes;
    }

    bool IsTracked() {
        return track_addr != 0 && track_addr_end != 0;
    }

    bool SafeToDownload() const {
        return True(flags & ImageFlagBits::GpuModified) && False(flags & (ImageFlagBits::Dirty));
    }

    void AssociateDepth(ImageId depth_image_id, u64 depth_image_uid) {
        depth_id = depth_image_id;
        depth_uid = depth_image_uid;
    }

    void DisassociateDepth() {
        depth_id = {};
        depth_uid = {};
    }

    ImageView& FindView(const ImageViewInfo& view_info, bool ensure_guest_samples = true);

    using Barriers = boost::container::small_vector<vk::ImageMemoryBarrier2, 32>;
    void GetBarriers(Barriers& out_barriers, vk::ImageLayout dst_layout, vk::AccessFlags2 dst_mask,
                     vk::PipelineStageFlags2 dst_stage,
                     std::optional<SubresourceRange> subres_range = {});

public:
    struct BackingImage;
    // aln: fields every binding of the image reads, together ahead of the large ImageInfo
    // (they were spread over several cache lines: one miss each per texture per draw).
    ImageFlagBits flags = ImageFlagBits::Dirty;
    struct {
        u32 is_bound : 1;
        u32 is_target : 1;
        u32 needs_rebind : 1;
        u32 force_general : 1;
    } binding{};
    struct {
        u32 texture : 1;
        u32 storage : 1;
        u32 render_target : 1;
        u32 depth_target : 1;
        u32 vo_surface : 1;
    } usage{};
    bool scene_proxy = false; ///< aln: SceneTargets holds a reduced-size proxy of it
    VAddr track_addr = 0;
    VAddr track_addr_end = 0;
    VAddr guest_begin = 0; ///< info.guest_address
    VAddr guest_end = 0;   ///< info.guest_address + info.guest_size
    BackingImage* backing{};
    /// aln: gc tick of the last LRU touch; skips the LRU list (a cache miss) when current.
    mutable u64 lru_touched_tick = ~0ULL;
    u64 tick_accessed_last{};
    ImageId depth_id{};
    u64 depth_uid{};
    u64 image_uid{};
    /// aln: order of the last GPU write, to sync images sharing memory (texture_cache.h).
    u64 alias_generation{};
    /// aln: same order, of the last buffer write over it (texel_readback.h).
    u64 buffer_write_generation{};

    ImageInfo info;
    Vulkan::Runtime* runtime;
    Common::SlotVector<ImageView>* slot_image_views;
    vk::ImageAspectFlags aspect_mask = vk::ImageAspectFlagBits::eColor;
    vk::SampleCountFlags supported_samples = vk::SampleCountFlagBits::e1;

    vk::ImageUsageFlags usage_flags;
    vk::FormatFeatureFlags2 format_features;
    struct State {
        vk::PipelineStageFlags2 pl_stage = vk::PipelineStageFlagBits2::eAllCommands;
        vk::AccessFlags2 access_mask = vk::AccessFlagBits2::eNone;
        vk::ImageLayout layout = vk::ImageLayout::eUndefined;
    };

    /// The last barrier made the image visible only to its destination stages: an access in
    /// other stages needs its own barrier even with the same layout and access.
    static bool NeedsBarrier(const State& state, vk::ImageLayout dst_layout,
                             vk::AccessFlags2 dst_mask, vk::PipelineStageFlags2 dst_stage) {
        constexpr auto write_flags = vk::AccessFlagBits2::eTransferWrite |
                                     vk::AccessFlagBits2::eShaderWrite |
                                     vk::AccessFlagBits2::eMemoryWrite;
        const bool stages_covered =
            static_cast<bool>(state.pl_stage & vk::PipelineStageFlagBits2::eAllCommands) ||
            !(dst_stage & ~state.pl_stage);
        return state.layout != dst_layout || state.access_mask != dst_mask ||
               static_cast<bool>(state.access_mask & write_flags) || !stages_covered;
    }
    struct BackingImage {
        UniqueImage image;
        State state;
        std::vector<State> subresource_states;
        boost::container::small_vector<ImageViewInfo, 4> image_view_infos;
        boost::container::small_vector<ImageViewId, 4> image_view_ids;
        u32 last_view = 0; ///< aln: index of the view FindView returned last
        u32 num_samples;
    };
    std::deque<BackingImage> backing_images;
    u64 host_bytes = 0; ///< sum of the backings' allocation sizes; read without the recording lock
    boost::container::static_vector<u64, 16> mip_hashes{};
    u64 lru_id{};
    UploadedContent uploaded_content{};
    /// Hashes of the head/tail bytes left unprotected by a write next to the image (bits 1/2).
    u64 head_hash{}, tail_hash{};
    u8 unprotected_parts{};
    /// Small images the guest CPU rewrote repeatedly (parameter tables): verified by content.
    u8 cpu_invalidations{};
    bool cpu_rewritten{}, rewrite_hash_valid{};
    /// Uploads from guest memory, and the count the last rewritten-table check saw.
    u32 upload_count{}, checked_uploads{};
    /// Guest bytes of the last upload; only kept for small images while Visual Diagnostics runs.
    u64 uploaded_hash{};
    bool uploaded_hash_valid{};
    u64 rewrite_hash{}, rewrite_tick{};

private:
    static Common::IncrementalIdProvider<u64> global_image_uid;
};

enum class DepthLink : u8 {
    None,
    Stale,
    Redirect,
    OwnImage, ///< the link stays, but this view is not of the stencil plane
};

/// `depth`: the image in the linked slot, when that slot is allocated. The view must be of a type
/// Vulkan allows on the depth image as well as inside its levels and layers.
DepthLink ResolveDepthLink(const Image& image, const Image* depth, const SubresourceRange& view_range,
                           AmdGpu::ImageType view_type = AmdGpu::ImageType::Color2D);

/// Whether a texture binding may use the image as it is: clean, not aliased, tracked over all its bytes, touched
/// in this GC period and, when the guest rewrites it without faults, verified by content in this period.
inline bool IsImageCurrent(const Image& image, u64 gc_tick) {
    const u32 flags = std::atomic_ref<u32>(const_cast<u32&>(reinterpret_cast<const u32&>(image.flags)))
                          .load(std::memory_order_acquire);
    constexpr u32 Mask = ImageFlagBits::Dirty | ImageFlagBits::Registered | ImageFlagBits::Aliased;
    return (flags & Mask) == ImageFlagBits::Registered && image.track_addr == image.guest_begin &&
           image.track_addr_end == image.guest_end && image.lru_touched_tick == gc_tick &&
           (!image.cpu_rewritten || image.rewrite_tick == gc_tick);
}

} // namespace VideoCore
