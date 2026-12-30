// Surfaces that registered metadata, and dispatches described as the recompiler describes a compute shader.
#pragma once

#include <map>
#include <optional>
#include <vector>

#include "common/types.h"
#include "issue26_check.h"
#include "shader_recompiler/resource.h"
#include "video_core/texture_cache/metadata_dispatch.h"

namespace Metadata {

struct Surfaces {
    std::map<VAddr, bool> cleared; // by the address of the metadata

    [[nodiscard]] std::optional<bool> IsMeta(VAddr address) const {
        const auto it = cleared.find(address);
        return it == cleared.end() ? std::nullopt : std::optional{it->second};
    }
    bool ClearMeta(VAddr address) {
        const auto it = cleared.find(address);
        if (it == cleared.end()) {
            return false;
        }
        it->second = true;
        return true;
    }
    void ForgetMeta(VAddr address) {
        cleared.erase(address);
    }
};

struct Bindings {
    std::vector<Shader::BufferResource> buffers;
    std::vector<Shader::ImageResource> images;
    bool has_bitwise_xor{};
    std::vector<VAddr> addresses; // of the buffers

    Bindings& Read(VAddr address) {
        return Bind(address, false, Shader::BufferType::Guest);
    }
    Bindings& Write(VAddr address) {
        return Bind(address, true, Shader::BufferType::Guest);
    }
    Bindings& Append() {
        return Bind(0, true, Shader::BufferType::GdsBuffer);
    }
    Bindings& Bind(VAddr address, bool written, Shader::BufferType type) {
        Shader::BufferResource buffer{};
        buffer.buffer_type = type;
        buffer.is_written = written;
        buffers.push_back(buffer);
        addresses.push_back(address);
        return *this;
    }
    Bindings& WriteImage() {
        Shader::ImageResource image{};
        image.is_written = true;
        images.push_back(image);
        return *this;
    }
    Bindings& Xor() {
        has_bitwise_xor = true;
        return *this;
    }
};

/// Whether the renderer runs the dispatch.
using RunsDispatch = bool (*)(const Bindings&, Surfaces&);

template <typename Classifier>
bool Dispatch(const Bindings& bindings, Surfaces& surfaces) {
    const auto address_of = [&](const Shader::BufferResource& buffer) {
        return bindings.addresses[size_t(&buffer - bindings.buffers.data())];
    };
    return Classifier::Runs(bindings, address_of, surfaces);
}

struct ProductionClassifier {
    static bool Runs(const auto& info, auto&& address_of, auto& surfaces) {
        return VideoCore::NoteMetadataDispatch(info, address_of, surfaces) != VideoCore::MetadataDispatch::Clear;
    }
};

struct Variant {
    const char* id;
    RunsDispatch runs;
};

} // namespace Metadata

extern const Metadata::Variant MetadataMutants[];
extern const u32 MetadataMutantCount;
