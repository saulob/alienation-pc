// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cstdio>
#include <limits>
#include <string>
#include "common/assert.h"
#include "common/device_lost.h"
#include "common/gpu_trace.h"
#include "common/logging/log.h"
#include "core/emulator_settings.h"
#include "aln_present.h"
#include "aln_pacing_stats.h"
#include "aln_perf_counters.h"
#include "aln_settings.h"
#include "imgui/renderer/imgui_core.h"
#include "sdl_window.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"

namespace Vulkan {

// aln: vkDeviceWaitIdle needs every queue of the device externally synchronized, and the GPU thread keeps
// submitting while the window changes size (F11, display mode, VSync).
static void WaitDeviceIdle(const Instance& instance, const char* why) {
    std::scoped_lock lock{Scheduler::submit_mutex};
    const s32 result = Common::DeviceLost::CallWhileHealthy(
        Common::DeviceLost::Global(), Common::DeviceLost::Operation::DeviceWaitIdle, "idle", 0,
        Common::GpuTrace::Timeline::Present, [&] { return instance.GetDevice().waitIdle(); });
    if (result != Common::DeviceLost::Success) {
        LOG_WARNING(Render_Vulkan, "Failed to wait for the device to become idle {}: {}", why,
                    vk::to_string(vk::Result(result)));
    }
}

static constexpr vk::SurfaceFormatKHR SURFACE_FORMAT_HDR = {
    .format = vk::Format::eA2B10G10R10UnormPack32,
    .colorSpace = vk::ColorSpaceKHR::eHdr10St2084EXT,
};

static_assert(vk::PresentModeKHR(AlnPresent::Mode::Immediate) == vk::PresentModeKHR::eImmediate &&
              vk::PresentModeKHR(AlnPresent::Mode::Mailbox) == vk::PresentModeKHR::eMailbox &&
              vk::PresentModeKHR(AlnPresent::Mode::Fifo) == vk::PresentModeKHR::eFifo);

static_assert(AlnPresent::kVkSuccess == int(vk::Result::eSuccess) &&
              AlnPresent::kVkSuboptimal == int(vk::Result::eSuboptimalKHR) &&
              AlnPresent::kVkErrorOutOfDate == int(vk::Result::eErrorOutOfDateKHR) &&
              AlnPresent::kVkErrorSurfaceLost == int(vk::Result::eErrorSurfaceLostKHR) &&
              AlnPresent::kVkErrorUnknown == int(vk::Result::eErrorUnknown));

Swapchain::Swapchain(const Instance& instance_, const Frontend::WindowSDL& window_)
    : instance{instance_}, window{window_}, surface{CreateSurface(instance.GetInstance(), window)},
      gamescope{AlnPresent::GamescopeSession()} {
    FindPresentFormat();
    FindPresentMode();

    Create(window.GetWidth(), window.GetHeight());
    std::printf("Swapchain: %s %s, %u images, %ux%u\n", vk::to_string(surface_format.format).c_str(),
                vk::to_string(surface_format.colorSpace).c_str(), image_count, extent.width, extent.height);
    ImGui::Core::Initialize(instance, window, image_count, surface_format.format);
}

Swapchain::~Swapchain() {
    Destroy();
    instance.GetInstance().destroySurfaceKHR(surface);
}

void Swapchain::Create(u32 width_, u32 height_) {
    width = width_;
    height = height_;
    health.Recreated();

    Destroy();

    SetSurfaceProperties();

    const std::array queue_family_indices = {
        instance.GetGraphicsQueueFamilyIndex(),
        instance.GetPresentQueueFamilyIndex(),
    };

    const bool exclusive = queue_family_indices[0] == queue_family_indices[1];
    const u32 queue_family_indices_count = exclusive ? 1u : 2u;
    const vk::SharingMode sharing_mode =
        exclusive ? vk::SharingMode::eExclusive : vk::SharingMode::eConcurrent;
    const auto format = needs_hdr ? SURFACE_FORMAT_HDR : surface_format;
    const vk::SwapchainCreateInfoKHR swapchain_info = {
        .surface = surface,
        .minImageCount = image_count,
        .imageFormat = format.format,
        .imageColorSpace = format.colorSpace,
        .imageExtent = extent,
        .imageArrayLayers = 1,
        .imageUsage = vk::ImageUsageFlagBits::eColorAttachment |
                      vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst,
        .imageSharingMode = sharing_mode,
        .queueFamilyIndexCount = queue_family_indices_count,
        .pQueueFamilyIndices = queue_family_indices.data(),
        .preTransform = transform,
        .compositeAlpha = composite_alpha,
        .presentMode = present_mode,
        .clipped = true,
        .oldSwapchain = nullptr,
    };

    vk::SwapchainKHR chain{};
    const s32 swapchain_result = Common::DeviceLost::CallWhileHealthy(
        Common::DeviceLost::Global(), Common::DeviceLost::Operation::CreateSwapchain, "swapchain", 0,
        Common::GpuTrace::Timeline::Present, [&] {
            auto [result, created] = instance.GetDevice().createSwapchainKHR(swapchain_info);
            chain = created;
            return result;
        });
    ASSERT_MSG(swapchain_result == Common::DeviceLost::Success,
               "Failed to create swapchain: {} ({}x{}, {} images, {} {}, {}, transform {}, alpha {})",
               vk::to_string(vk::Result(swapchain_result)), extent.width, extent.height, image_count,
               vk::to_string(format.format), vk::to_string(format.colorSpace), vk::to_string(present_mode),
               vk::to_string(transform), vk::to_string(composite_alpha));
    swapchain = chain;
    AlnPacingStats::present_mode.store(int(present_mode), std::memory_order_relaxed);

    SetupImages();
    RefreshSemaphores();
    frame_index = 0; // the semaphores are new and sized for the returned image count
    LogImages();
}

// Once per change of the image counts or the present mode: a window resize alone is not logged again.
void Swapchain::LogImages() {
    char counts[192];
    std::snprintf(counts, sizeof(counts), "requested %u, got %u (surface min %u, max %u), %s, %s", requested_images,
                  image_count, surface_min_images, surface_max_images, vk::to_string(present_mode).c_str(),
                  gamescope ? "Gamescope low-latency count" : "default count");
    if (logged_images == counts) {
        return;
    }
    logged_images = counts;
    std::printf("Swapchain: images %s, extent %ux%u\n", counts, extent.width, extent.height);
}

void Swapchain::Recreate(u32 width_, u32 height_) {
    LOG_DEBUG(Render_Vulkan, "Recreate the swapchain: width={} height={} HDR={}", width_, height_,
              needs_hdr);
    Create(width_, height_);
}

void Swapchain::SetHDR(bool hdr) {
    if (needs_hdr == hdr) {
        return;
    }

    WaitDeviceIdle(instance, "on an HDR change");
    needs_hdr = hdr;
    Recreate(width, height);
    ImGui::Core::OnSurfaceFormatChange(needs_hdr ? SURFACE_FORMAT_HDR.format
                                                 : surface_format.format);
}

bool AcquireHandsOutImage(vk::Result result) {
    return AlnPresent::AcquireHandsOutImage(AlnPresent::ClassifyAcquire(int(result)));
}

bool Swapchain::AcquireNextImage() {
    const AlnPerfCounters::Scoped timing{AlnPerfCounters::acquire};
    const AlnPacingStats::Scoped pacing{AlnPacingStats::Acquire};
    vk::Device device = instance.GetDevice();
    const s32 result = Common::DeviceLost::CallWhileHealthy(
        Common::DeviceLost::Global(), Common::DeviceLost::Operation::AcquireNextImage, "acquire", 0,
        Common::GpuTrace::Timeline::Present, [&] {
            return device.acquireNextImageKHR(swapchain, std::numeric_limits<u64>::max(),
                                              image_acquired[frame_index], VK_NULL_HANDLE,
                                              &image_index);
        });

    const AlnPresent::SwapResult kind = AlnPresent::ClassifyAcquire(int(result));
    if (kind == AlnPresent::SwapResult::Failure) {
        Common::GpuTrace::VulkanFailure("acquire", result, 0, Common::GpuTrace::Timeline::Present);
        ASSERT_MSG(false, "Swapchain image acquisition failed: {}", vk::to_string(vk::Result(result)));
    }
    const AlnPresent::SwapStep step = health.Acquire(kind);
    LogKeptSuboptimal(kind, step);
    return step.usable;
}

bool Swapchain::Present() {
    const AlnPerfCounters::Scoped timing{AlnPerfCounters::present};
    const AlnPacingStats::Scoped pacing{AlnPacingStats::Present};
    const vk::PresentInfoKHR present_info = {
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &present_ready[image_index],
        .swapchainCount = 1,
        .pSwapchains = &swapchain,
        .pImageIndices = &image_index,
    };

    const s32 result = Common::DeviceLost::CallWhileHealthy(
        Common::DeviceLost::Global(), Common::DeviceLost::Operation::QueuePresent, "present", 0,
        Common::GpuTrace::Timeline::Present,
        [&] { return instance.GetPresentQueue().presentKHR(present_info); });
    const AlnPresent::SwapResult kind = AlnPresent::ClassifyPresent(int(result));
    if (kind == AlnPresent::SwapResult::Failure) {
        Common::GpuTrace::VulkanFailure("present", result, 0, Common::GpuTrace::Timeline::Present);
        ASSERT_MSG(false, "Swapchain presentation failed: {}", vk::to_string(vk::Result(result)));
    }
    LogKeptSuboptimal(kind, health.Present(kind));

    frame_index = (frame_index + 1) % image_count;

    return !health.NeedsRecreation();
}

void Swapchain::LogKeptSuboptimal(AlnPresent::SwapResult kind, AlnPresent::SwapStep step) {
    if (kind != AlnPresent::SwapResult::Suboptimal || step.recreate || logged_kept_suboptimal) {
        return;
    }
    logged_kept_suboptimal = true;
    std::printf("Swapchain: the surface stays suboptimal after recreation; presenting with it (%ux%u)\n",
                extent.width, extent.height);
}

void Swapchain::FindPresentFormat() {
    const auto [formats_result, formats] =
        instance.GetPhysicalDevice().getSurfaceFormatsKHR(surface);
    ASSERT_MSG(formats_result == vk::Result::eSuccess, "Failed to query surface formats: {}",
               vk::to_string(formats_result));

    // Check if the device supports HDR formats. Here we care of Rec.2020 PQ only as it is expected
    // game output. Other variants as e.g. linear Rec.2020 will require additional color space
    // rotation
    supports_hdr =
        std::find_if(formats.begin(), formats.end(), [](const vk::SurfaceFormatKHR& format) {
            return format == SURFACE_FORMAT_HDR;
        }) != formats.end();
    // Also make sure that user allowed us to use HDR
    supports_hdr &= EmulatorSettings.IsHdrAllowed();

    // If there is a single undefined surface format, the device doesn't care, so we'll just use
    // RGBA sRGB.
    if (formats[0].format == vk::Format::eUndefined) {
        surface_format.format = vk::Format::eR8G8B8A8Unorm;
        surface_format.colorSpace = vk::ColorSpaceKHR::eSrgbNonlinear;
        return;
    }

    // Try to find a suitable format.
    for (const vk::SurfaceFormatKHR& sformat : formats) {
        vk::Format format = sformat.format;
        if (format != vk::Format::eR8G8B8A8Unorm && format != vk::Format::eB8G8R8A8Unorm) {
            continue;
        }

        surface_format.format = format;
        surface_format.colorSpace = sformat.colorSpace;
        return;
    }

    UNREACHABLE_MSG("Unable to find required swapchain format!");
}

void Swapchain::FindPresentMode() {
    const auto [modes_result, modes] =
        instance.GetPhysicalDevice().getSurfacePresentModesKHR(surface);
    if (modes_result != vk::Result::eSuccess) {
        LOG_ERROR(Render, "Failed to query available present modes, falling back to Fifo as "
                          "guaranteed supported option.");
        present_mode = vk::PresentModeKHR::eFifo;
        return;
    }

    if (!logged_modes) {
        logged_modes = true;
        std::string names;
        for (const vk::PresentModeKHR mode : modes) {
            names += (names.empty() ? "" : ", ") + vk::to_string(mode);
        }
        std::printf("Swapchain: surface present modes %s\n", names.c_str());
    }
    vsync = AlnSettings::Get().vsync;
    const auto has = [&](vk::PresentModeKHR mode) { return std::ranges::find(modes, mode) != modes.cend(); };
    present_mode = vk::PresentModeKHR(
        AlnPresent::ChooseMode(vsync, has(vk::PresentModeKHR::eMailbox), has(vk::PresentModeKHR::eImmediate)));
    std::printf("Swapchain: VSync %s (%s)\n", vsync ? "on" : "off", vk::to_string(present_mode).c_str());
}

void Swapchain::UpdateVsync() {
    if (AlnSettings::Get().vsync == vsync) {
        return;
    }
    WaitDeviceIdle(instance, "before a VSync change");
    FindPresentMode();
    Recreate(width, height);
}

void Swapchain::SetSurfaceProperties() {
    const auto [capabilities_result, capabilities] =
        instance.GetPhysicalDevice().getSurfaceCapabilitiesKHR(surface);
    ASSERT_MSG(capabilities_result == vk::Result::eSuccess,
               "Failed to query surface capabilities: {}", vk::to_string(capabilities_result));

    extent = capabilities.currentExtent;
    if (capabilities.currentExtent.width == std::numeric_limits<u32>::max()) {
        extent.width = std::max(capabilities.minImageExtent.width,
                                std::min(capabilities.maxImageExtent.width, width));
        extent.height = std::max(capabilities.minImageExtent.height,
                                 std::min(capabilities.maxImageExtent.height, height));
    }

    surface_min_images = capabilities.minImageCount;
    surface_max_images = capabilities.maxImageCount;
    requested_images = AlnPresent::ImageCount(surface_min_images, surface_max_images, gamescope);
    image_count = requested_images;

    // Prefer identity transform if possible
    transform = vk::SurfaceTransformFlagBitsKHR::eIdentity;
    if (!(capabilities.supportedTransforms & transform)) {
        transform = capabilities.currentTransform;
    }

    // Opaque is not supported everywhere.
    composite_alpha = vk::CompositeAlphaFlagBitsKHR::eOpaque;
    if (!(capabilities.supportedCompositeAlpha & vk::CompositeAlphaFlagBitsKHR::eOpaque)) {
        composite_alpha = vk::CompositeAlphaFlagBitsKHR::eInherit;
    }
}

void Swapchain::Destroy() {
    vk::Device device = instance.GetDevice();
    WaitDeviceIdle(instance, "before destroying the swapchain");

    for (auto& image_view : images_view) {
        device.destroyImageView(image_view);
    }
    images_view.clear();

    if (swapchain) {
        device.destroySwapchainKHR(swapchain);
    }

    for (const auto& sem : image_acquired) {
        device.destroySemaphore(sem);
    }
    for (const auto& sem : present_ready) {
        device.destroySemaphore(sem);
    }

    image_acquired.clear();
    present_ready.clear();
}

void Swapchain::RefreshSemaphores() {
    const vk::Device device = instance.GetDevice();
    image_acquired.resize(image_count);
    present_ready.resize(image_count);

    for (vk::Semaphore& semaphore : image_acquired) {
        auto [semaphore_result, sem] = device.createSemaphore({});
        ASSERT_MSG(semaphore_result == vk::Result::eSuccess,
                   "Failed to create image acquired semaphore: {}",
                   vk::to_string(semaphore_result));
        semaphore = sem;
    }
    for (vk::Semaphore& semaphore : present_ready) {
        auto [semaphore_result, sem] = device.createSemaphore({});
        ASSERT_MSG(semaphore_result == vk::Result::eSuccess,
                   "Failed to create present ready semaphore: {}", vk::to_string(semaphore_result));
        semaphore = sem;
    }

    for (u32 i = 0; i < image_count; ++i) {
        SetObjectName(device, image_acquired[i], "Swapchain Semaphore: image_acquired {}", i);
        SetObjectName(device, present_ready[i], "Swapchain Semaphore: present_ready {}", i);
    }
}

void Swapchain::SetupImages() {
    vk::Device device = instance.GetDevice();
    auto [images_result, imgs] = device.getSwapchainImagesKHR(swapchain);
    ASSERT_MSG(images_result == vk::Result::eSuccess, "Failed to create swapchain images: {}",
               vk::to_string(images_result));
    images = std::move(imgs);
    image_count = static_cast<u32>(images.size());
    images_view.resize(image_count);
    for (u32 i = 0; i < image_count; ++i) {
        if (images_view[i]) {
            device.destroyImageView(images_view[i]);
        }
        auto [im_view_result, im_view] = device.createImageView(vk::ImageViewCreateInfo{
            .image = images[i],
            .viewType = vk::ImageViewType::e2D,
            .format = needs_hdr ? SURFACE_FORMAT_HDR.format : surface_format.format,
            .subresourceRange =
                {
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .levelCount = 1,
                    .layerCount = 1,
                },
        });
        ASSERT_MSG(im_view_result == vk::Result::eSuccess, "Failed to create image view: {}",
                   vk::to_string(im_view_result));
        images_view[i] = im_view;
    }

    for (u32 i = 0; i < image_count; ++i) {
        SetObjectName(device, images[i], "Swapchain Image {}", i);
        SetObjectName(device, images_view[i], "Swapchain ImageView {}", i);
    }
}

} // namespace Vulkan
