// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <boost/container/small_vector.hpp>

#include "shader_recompiler/info.h"
#include "video_core/cache_storage.h"
#include "video_core/renderer_vulkan/vk_compute_pipeline.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_serialization.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

namespace Vulkan {

ComputePipeline::ComputePipeline(const Instance& instance, Scheduler& scheduler,
                                 DescriptorHeap& desc_heap, const Shader::Profile& profile,
                                 vk::PipelineCache pipeline_cache, ComputePipelineKey compute_key_,
                                 const Shader::Info& info_, vk::ShaderModule module,
                                 SerializationSupport& sdata, bool preloading /*=false*/,
                                 PipelineCachePolicy::Digest128 spv_hash)
    : Pipeline{instance, scheduler, desc_heap, profile, pipeline_cache, true},
      compute_key{compute_key_} {
    auto& info = stages[int(Shader::SwStage::Compute)];
    info = &info_;
    const auto debug_str = GetDebugString();

    const vk::PipelineShaderStageRequiredSubgroupSizeCreateInfo subgroup_size_ci = {
        .requiredSubgroupSize = instance.RequiredComputeSubgroupSize(),
    };
    const vk::PipelineShaderStageCreateInfo shader_ci = {
        .pNext = subgroup_size_ci.requiredSubgroupSize ? &subgroup_size_ci : nullptr,
        .stage = vk::ShaderStageFlagBits::eCompute,
        .module = module,
        .pName = "main",
    };

    u32 binding{};
    boost::container::small_vector<vk::DescriptorSetLayoutBinding, 32> bindings;
    for (const auto& buffer : info->buffers) {
        // During deserialization, we don't have access to the UD to fetch sharp data. To address
        // this properly we need to track shaprs or portion of them in `sdata`, but since we're
        // interested only in "is storage" flag (which is not even effective atm), we can take a
        // shortcut there.
        const auto sharp = preloading ? AmdGpu::Buffer{} : buffer.GetSharp(*info);
        bindings.push_back({
            .binding = binding++,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
        });
    }
    for (const auto& image : info->images) {
        const u32 num_bindings = image.NumBindings(*info);
        bindings.push_back({
            .binding = binding,
            .descriptorType = image.is_written ? vk::DescriptorType::eStorageImage
                                               : vk::DescriptorType::eSampledImage,
            .descriptorCount = num_bindings,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
        });
        binding += num_bindings;
    }
    for (const auto& sampler : info->samplers) {
        bindings.push_back({
            .binding = binding++,
            .descriptorType = vk::DescriptorType::eSampler,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
        });
    }

    const vk::PushConstantRange push_constants = {
        .stageFlags = vk::ShaderStageFlagBits::eCompute,
        .offset = 0,
        .size = sizeof(Shader::PushData),
    };

    uses_push_descriptors = binding < instance.MaxPushDescriptors();
    const auto flags = uses_push_descriptors
                           ? vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR
                           : vk::DescriptorSetLayoutCreateFlagBits{};
    const vk::DescriptorSetLayoutCreateInfo desc_layout_ci = {
        .flags = flags,
        .bindingCount = static_cast<u32>(bindings.size()),
        .pBindings = bindings.data(),
    };
    const auto device = instance.GetDevice();
    auto [descriptor_set_result, descriptor_set] =
        device.createDescriptorSetLayoutUnique(desc_layout_ci);
    ASSERT_MSG(descriptor_set_result == vk::Result::eSuccess,
               "Failed to create compute descriptor set layout: {}",
               vk::to_string(descriptor_set_result));
    desc_layout = std::move(descriptor_set);

    const vk::DescriptorSetLayout set_layout = *desc_layout;
    const vk::PipelineLayoutCreateInfo layout_info = {
        .setLayoutCount = 1U,
        .pSetLayouts = &set_layout,
        .pushConstantRangeCount = 1U,
        .pPushConstantRanges = &push_constants,
    };
    auto [layout_result, layout] = instance.GetDevice().createPipelineLayoutUnique(layout_info);
    ASSERT_MSG(layout_result == vk::Result::eSuccess,
               "Failed to create compute pipeline layout: {}", vk::to_string(layout_result));
    pipeline_layout = std::move(layout);
    SetObjectName(device, *pipeline_layout, "Compute PipelineLayout {}", debug_str);

    const vk::ComputePipelineCreateInfo compute_pipeline_ci = {
        .stage = shader_ci,
        .layout = *pipeline_layout,
    };
    PipelineCachePolicy::Digest128 digest{};
    if (spv_hash.Valid()) {
        PipelineCachePolicy::DigestBuilder b;
        b.Write(u8{'C'});
        b.Write(static_cast<u32>(compute_pipeline_ci.flags));
        b.Write(u8(uses_push_descriptors));
        b.Write(u32(bindings.size()));
        for (const auto& entry : bindings) {
            b.Write(entry.binding);
            b.Write(static_cast<u32>(entry.descriptorType));
            b.Write(entry.descriptorCount);
            b.Write(static_cast<u32>(entry.stageFlags));
        }
        b.Write(u8(shader_ci.pNext != nullptr));
        b.Write(spv_hash.lo);
        b.Write(spv_hash.hi);
        digest = b.Finish();
    }
    auto [pipeline_result, pipe] = CreateCachedComputePipeline(
        device, pipeline_cache, compute_pipeline_ci, compute_key,
        instance.GetPipelineBinaryGlobalKey(), Storage::PipelineBinaryDirectory(), digest);
    if (pipeline_result != vk::Result::eSuccess) {
        const auto hash = std::hash<ComputePipelineKey>{}(compute_key);
        LOG_WARNING(Render_Vulkan,
                    "Compute pipeline {}: {:#x} failed with {}, retrying without the pipeline "
                    "cache ({})",
                    preloading ? "warm-up" : "creation", hash, vk::to_string(pipeline_result),
                    debug_str);
        auto [clean_result, clean] =
            instance.GetDevice().createComputePipelineUnique(nullptr, compute_pipeline_ci);
        if (clean_result != vk::Result::eSuccess) {
            throw PipelineCreationFailed{
                clean_result, fmt::format("compute pipeline {:#x} ({}): clean creation failed: {}",
                                          hash, debug_str, vk::to_string(clean_result))};
        }
        LOG_WARNING(Render_Vulkan, "Compute pipeline {:#x}: clean retry succeeded", hash);
        pipe = std::move(clean);
    }
    pipeline = std::move(pipe);
    SetObjectName(device, *pipeline, "Compute Pipeline {}", debug_str);
}

ComputePipeline::~ComputePipeline() = default;

} // namespace Vulkan
