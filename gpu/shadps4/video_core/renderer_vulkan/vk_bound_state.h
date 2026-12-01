// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <span>
#include <boost/container/static_vector.hpp>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {

/// Tracks command-buffer bind state to avoid redundant Vulkan bind and push-constant commands.
class BoundState {
public:
    static constexpr size_t MaxVertexBuffers = 32;
    static constexpr size_t MaxPushDataBytes = 128;

    void Invalidate() noexcept {
        graphics_pipeline = VK_NULL_HANDLE;
        compute_pipeline = VK_NULL_HANDLE;
        vertex_input_valid = false;
        vertex_buffers_valid = false;
        index_valid = false;
        push_valid = false;
    }

    void InvalidateCompute() noexcept {
        compute_pipeline = VK_NULL_HANDLE;
    }

    void InvalidatePushConstants() noexcept {
        push_valid = false;
    }

    [[nodiscard]] bool BindGraphicsPipeline(vk::Pipeline handle) noexcept {
        if (graphics_pipeline == handle) {
            return false;
        }
        graphics_pipeline = handle;
        return true;
    }

    void NoteGraphicsPipeline(vk::Pipeline handle) noexcept {
        graphics_pipeline = handle;
    }

    [[nodiscard]] bool BindComputePipeline(vk::Pipeline handle) noexcept {
        if (compute_pipeline == handle) {
            return false;
        }
        compute_pipeline = handle;
        return true;
    }

    [[nodiscard]] bool SetVertexInput(
        std::span<const vk::VertexInputBindingDescription2EXT> bindings,
        std::span<const vk::VertexInputAttributeDescription2EXT> attributes) noexcept {
        if (bindings.size() > MaxVertexBuffers || attributes.size() > MaxVertexBuffers) {
            vertex_input_valid = false;
            return true;
        }
        if (vertex_input_valid && bindings.size() == vertex_bindings.size() &&
            attributes.size() == vertex_attributes.size() &&
            std::ranges::equal(bindings, vertex_bindings) &&
            std::ranges::equal(attributes, vertex_attributes)) {
            return false;
        }
        vertex_bindings.assign(bindings.begin(), bindings.end());
        vertex_attributes.assign(attributes.begin(), attributes.end());
        vertex_input_valid = true;
        return true;
    }

    [[nodiscard]] bool SetVertexBuffers(std::span<const vk::Buffer> buffers,
                                        std::span<const vk::DeviceSize> offsets) noexcept {
        const size_t count = buffers.size();
        if (count > MaxVertexBuffers) {
            vertex_buffers_valid = false;
            return true;
        }
        if (vertex_buffers_valid && vertex_buffers_dynamic && count == num_vertex_buffers &&
            std::equal(buffers.begin(), buffers.end(), vertex_buffers.begin()) &&
            std::equal(offsets.begin(), offsets.end(), vertex_offsets.begin())) {
            return false;
        }
        std::copy(buffers.begin(), buffers.end(), vertex_buffers.begin());
        std::copy(offsets.begin(), offsets.end(), vertex_offsets.begin());
        num_vertex_buffers = static_cast<u32>(count);
        vertex_buffers_dynamic = true;
        vertex_buffers_valid = true;
        return true;
    }

    [[nodiscard]] bool SetVertexBuffers2(std::span<const vk::Buffer> buffers,
                                         std::span<const vk::DeviceSize> offsets,
                                         std::span<const vk::DeviceSize> sizes,
                                         std::span<const vk::DeviceSize> strides) noexcept {
        const size_t count = buffers.size();
        if (count > MaxVertexBuffers) {
            vertex_buffers_valid = false;
            return true;
        }
        if (vertex_buffers_valid && !vertex_buffers_dynamic && count == num_vertex_buffers &&
            std::equal(buffers.begin(), buffers.end(), vertex_buffers.begin()) &&
            std::equal(offsets.begin(), offsets.end(), vertex_offsets.begin()) &&
            std::equal(sizes.begin(), sizes.end(), vertex_sizes.begin()) &&
            std::equal(strides.begin(), strides.end(), vertex_strides.begin())) {
            return false;
        }
        std::copy(buffers.begin(), buffers.end(), vertex_buffers.begin());
        std::copy(offsets.begin(), offsets.end(), vertex_offsets.begin());
        std::copy(sizes.begin(), sizes.end(), vertex_sizes.begin());
        std::copy(strides.begin(), strides.end(), vertex_strides.begin());
        num_vertex_buffers = static_cast<u32>(count);
        vertex_buffers_dynamic = false;
        vertex_buffers_valid = true;
        return true;
    }

    [[nodiscard]] bool SetIndexBuffer(vk::Buffer handle, u64 offset, u64 size, vk::IndexType type,
                                      bool sized) noexcept {
        if (index_valid && index_buffer == handle && index_offset == offset &&
            index_type == type && index_sized == sized && (!sized || index_size == size)) {
            return false;
        }
        index_buffer = handle;
        index_offset = offset;
        index_size = size;
        index_type = type;
        index_sized = sized;
        index_valid = true;
        return true;
    }

    [[nodiscard]] bool SetPushConstants(vk::PipelineLayout layout, vk::ShaderStageFlags stages,
                                        const void* data, u32 size) noexcept {
        if (size > MaxPushDataBytes) {
            push_valid = false;
            return true;
        }
        if (push_valid && push_layout == layout && push_stages == stages && push_size == size &&
            std::memcmp(push_data.data(), data, size) == 0) {
            return false;
        }
        push_layout = layout;
        push_stages = stages;
        push_size = size;
        if (size != 0) {
            std::memcpy(push_data.data(), data, size);
        }
        push_valid = true;
        return true;
    }

private:
    vk::Pipeline graphics_pipeline{};
    vk::Pipeline compute_pipeline{};

    bool vertex_input_valid = false;
    boost::container::static_vector<vk::VertexInputBindingDescription2EXT, MaxVertexBuffers>
        vertex_bindings;
    boost::container::static_vector<vk::VertexInputAttributeDescription2EXT, MaxVertexBuffers>
        vertex_attributes;

    bool vertex_buffers_valid = false;
    bool vertex_buffers_dynamic = false;
    u32 num_vertex_buffers = 0;
    std::array<vk::Buffer, MaxVertexBuffers> vertex_buffers{};
    std::array<vk::DeviceSize, MaxVertexBuffers> vertex_offsets{};
    std::array<vk::DeviceSize, MaxVertexBuffers> vertex_sizes{};
    std::array<vk::DeviceSize, MaxVertexBuffers> vertex_strides{};

    bool index_valid = false;
    vk::Buffer index_buffer{};
    u64 index_offset = 0;
    u64 index_size = 0;
    vk::IndexType index_type{};
    bool index_sized = false;

    bool push_valid = false;
    vk::PipelineLayout push_layout{};
    vk::ShaderStageFlags push_stages{};
    u32 push_size = 0;
    std::array<std::byte, MaxPushDataBytes> push_data{};
};

} // namespace Vulkan
