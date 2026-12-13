// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "common/types.h"
#include "video_core/amdgpu/resource.h"
#include "video_core/texture_cache/types.h"

namespace VideoCore {

/// Vulkan's rules for the type of a view of an image of `image_type`.
constexpr bool IsViewTypeCompatible(AmdGpu::ImageType view_type, AmdGpu::ImageType image_type) {
    switch (view_type) {
    case AmdGpu::ImageType::Color1D:
    case AmdGpu::ImageType::Color1DArray:
        return image_type == AmdGpu::ImageType::Color1D;
    case AmdGpu::ImageType::Color2D:
    case AmdGpu::ImageType::Color2DArray:
    case AmdGpu::ImageType::Color2DMsaa:
    case AmdGpu::ImageType::Color2DMsaaArray:
        return image_type == AmdGpu::ImageType::Color2D || image_type == AmdGpu::ImageType::Color3D;
    case AmdGpu::ImageType::Color3D:
        return image_type == AmdGpu::ImageType::Color3D;
    default:
        return false;
    }
}

constexpr bool IsArrayViewType(AmdGpu::ImageType type) {
    return type == AmdGpu::ImageType::Color1DArray || type == AmdGpu::ImageType::Color2DArray ||
           type == AmdGpu::ImageType::Color2DMsaaArray;
}

struct ViewTarget {
    AmdGpu::ImageType dimension = AmdGpu::ImageType::Color2D;
    u32 levels = 1;
    u32 layers = 1;
    u32 depth = 1;
    bool create_2d_array_compatible = false;
    bool create_2d_view_compatible = false;
};

struct ViewRequest {
    AmdGpu::ImageType type = AmdGpu::ImageType::Color2D;
    u32 base_level = 0;
    u32 levels = 1;
    u32 base_layer = 0;
    u32 layers = 1;
};

/// A view bound to a shader as a sampled or storage image has stricter rules than the same view
/// used as a render target or depth target.
enum class ViewUse : u8 {
    Shader,
    Attachment,
};

enum class ViewVerdict : u8 {
    Valid,
    WrongDimension,
    ArrayViewOfVolume,
    MissingCreateFlag,
    MissingDeviceFeature,
    LevelRange,
    LayerRange,
};

/// VkImageViewCreateInfo's rules, plus the descriptor rules for a shader view of a volume. A
/// 2D or 2D-array view of a volume (a render target slice range) needs the matching create flag,
/// one mip level and slices inside the volume; a shader samples or stores to only the 2D view,
/// and only with image2DViewOf3D and sampler2DViewOf3D.
constexpr ViewVerdict ValidateView(const ViewRequest& view, const ViewTarget& image,
                                   bool device_2d_view_of_3d, ViewUse use = ViewUse::Shader) {
    if (!IsViewTypeCompatible(view.type, image.dimension)) {
        return ViewVerdict::WrongDimension;
    }
    if (view.levels == 0 || view.base_level >= image.levels ||
        view.levels > image.levels - view.base_level) {
        return ViewVerdict::LevelRange;
    }
    u32 layer_limit = image.layers;
    if (image.dimension == AmdGpu::ImageType::Color3D && view.type != AmdGpu::ImageType::Color3D) {
        const bool array = IsArrayViewType(view.type);
        if (array ? !image.create_2d_array_compatible
                  : !(image.create_2d_array_compatible || image.create_2d_view_compatible)) {
            return ViewVerdict::MissingCreateFlag;
        }
        if (view.levels != 1) {
            return ViewVerdict::LevelRange;
        }
        const u32 slices = image.depth >> view.base_level;
        layer_limit = slices ? slices : 1;
        if (use == ViewUse::Shader) {
            if (array) {
                return ViewVerdict::ArrayViewOfVolume;
            }
            if (!image.create_2d_view_compatible || !device_2d_view_of_3d) {
                return ViewVerdict::MissingDeviceFeature;
            }
        }
    }
    if (view.layers == 0 || view.base_layer >= layer_limit ||
        view.layers > layer_limit - view.base_layer) {
        return ViewVerdict::LayerRange;
    }
    return ViewVerdict::Valid;
}

constexpr const char* ViewVerdictName(ViewVerdict verdict) {
    switch (verdict) {
    case ViewVerdict::Valid:
        return "valid";
    case ViewVerdict::WrongDimension:
        return "the view type does not match the image dimension";
    case ViewVerdict::ArrayViewOfVolume:
        return "a shader cannot sample or store to a 2D array view of a 3D image";
    case ViewVerdict::MissingCreateFlag:
        return "the 3D image was not created compatible with this 2D view";
    case ViewVerdict::MissingDeviceFeature:
        return "a shader needs a 2D-view-compatible 3D image and image2DViewOf3D and sampler2DViewOf3D";
    case ViewVerdict::LevelRange:
        return "the mip range is outside the image";
    case ViewVerdict::LayerRange:
        return "the layer range is outside the image";
    }
    return "unknown";
}

/// A single texel has no dimensionality, so an image of another type may hold it, but only
/// where Vulkan allows the requested view of that image.
inline bool IsExactTypeMatch(AmdGpu::ImageType requested, AmdGpu::ImageType cached,
                             const Extent3D& size) {
    return requested == cached ||
           (size == Extent3D{1, 1, 1} && IsViewTypeCompatible(requested, cached));
}

/// A remembered image is named by slot and uid: the slot may have been freed and handed to
/// another image since.
template <typename Slots, typename Id>
bool IsLiveImage(const Slots& slots, Id id, u64 image_uid) {
    return id && slots.is_allocated(id) && slots[id].image_uid == image_uid;
}

} // namespace VideoCore
