// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <unordered_map>
#include <fstream>
#include <map>
#include "common/elf_info.h"
#include "common/gpu_trace.h"
#include "common/hash.h"
#include "common/serdes.h"
#include "common/scope_exit.h"
#include "video_core/renderer_vulkan/vk_pipeline_serialization.h"
#include "common/thread.h"
#include "aln_overlay.h"
#include "aln_toggles.h"
#include "aln_perf_counters.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/passes/spawn_loop_bound.h"
#include "shader_recompiler/ir/passes/wave64_revision.h"
#include "video_core/cache_files.h"
#include "video_core/cache_storage.h"
#include "video_core/pipeline_cache_policy.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/renderer_vulkan/vk_warmup_inbox.h"

namespace Serialization {
/* You should increment versions below once corresponding serialization scheme is changed. */
static constexpr u32 ShaderBinaryVersion = 10u; // aln: GCN NaN rules, LDS barriers, RuntimeInfo layout
static constexpr u32 ShaderMetaVersion = 7u; // aln: ImageResource::needs_native
static constexpr u32 PipelineKeyVersion = 5u; // aln: Info layout (ImageResource::needs_native)
static constexpr size_t MaxStoredPermutations = 32;
static constexpr u32 Wave64MetaTag = 0x34365657; // WV64
} // namespace Serialization

namespace Vulkan {

namespace PipelineBinaryCache {
bool ValidKey(const Key& key) {
    return !key.empty() && key.size() <= VK_MAX_PIPELINE_BINARY_KEY_SIZE_KHR;
}
std::vector<u8> Encode(const Key& global, const Key& pipeline, u64 graphics_hash,
                       const std::vector<Binary>& binaries) {
    if (!ValidKey(global) || !ValidKey(pipeline) || binaries.empty() ||
        binaries.size() > MaxBinaries) {
        return {};
    }
    std::vector<u8> bytes;
    const auto append = [&](const auto& value) {
        const auto* p = reinterpret_cast<const u8*>(&value);
        bytes.insert(bytes.end(), p, p + sizeof(value));
    };
    const auto blob = [&](const auto& data) {
        append(u32(data.size()));
        bytes.insert(bytes.end(), data.begin(), data.end());
    };
    append(u32{0x31425047}); // GPB1, little-endian Windows/Linux cache format.
    append(u32{1});
    append(graphics_hash);
    blob(global);
    blob(pipeline);
    append(u32(binaries.size()));
    for (const auto& binary : binaries) {
        if (!ValidKey(binary.key) || binary.data.empty() || binary.data.size() > MaxFileSize ||
            bytes.size() + binary.key.size() + binary.data.size() + 16 > MaxFileSize) {
            return {};
        }
        blob(binary.key);
        blob(binary.data);
    }
    append(u64{XXH3_64bits(bytes.data(), bytes.size())});
    return bytes;
}
std::optional<std::vector<Binary>> Decode(std::span<const u8> bytes, const Key& global,
                                          const Key& pipeline, u64 graphics_hash) {
    if (bytes.size() < 8 || bytes.size() > MaxFileSize || !ValidKey(global) ||
        !ValidKey(pipeline)) {
        return std::nullopt;
    }
    u64 checksum;
    std::memcpy(&checksum, bytes.data() + bytes.size() - 8, 8);
    bytes = bytes.first(bytes.size() - 8);
    if (checksum != XXH3_64bits(bytes.data(), bytes.size())) {
        return std::nullopt;
    }
    size_t offset = 0;
    const auto read = [&](auto& value) {
        if (sizeof(value) > bytes.size() - offset) {
            return false;
        }
        std::memcpy(&value, bytes.data() + offset, sizeof(value));
        offset += sizeof(value);
        return true;
    };
    const auto blob = [&](auto& data, size_t limit) {
        u32 size;
        if (!read(size) || !size || size > limit || size > bytes.size() - offset) {
            return false;
        }
        data.assign(bytes.begin() + offset, bytes.begin() + offset + size);
        offset += size;
        return true;
    };
    u32 magic, version, count;
    u64 stored_hash;
    Key stored_global, stored_pipeline;
    if (!read(magic) || magic != 0x31425047 || !read(version) || version != 1 ||
        !read(stored_hash) || stored_hash != graphics_hash || !blob(stored_global, 32) ||
        stored_global != global || !blob(stored_pipeline, 32) || stored_pipeline != pipeline ||
        !read(count) || !count || count > MaxBinaries) {
        return std::nullopt;
    }
    std::vector<Binary> binaries(count);
    for (auto& binary : binaries) {
        if (!blob(binary.key, 32) || !blob(binary.data, MaxFileSize)) {
            return std::nullopt;
        }
    }
    return offset == bytes.size() ? std::optional{std::move(binaries)} : std::nullopt;
}
bool Save(const std::filesystem::path& file, std::span<const u8> bytes) {
    if (bytes.empty() || bytes.size() > MaxFileSize) {
        return false;
    }
    std::error_code error;
    std::filesystem::create_directories(file.parent_path(), error);
    if (error) {
        return false;
    }
    return PipelineCacheFiles::WriteFileAtomically(file, bytes);
}
std::optional<std::vector<Binary>> Load(const std::filesystem::path& file, const Key& global,
                                        const Key& pipeline, u64 graphics_hash) {
    std::ifstream stream(file, std::ios::binary | std::ios::ate);
    if (!stream) {
        return std::nullopt;
    }
    const auto size = stream.tellg();
    if (size <= 0 || size > std::streamoff(MaxFileSize)) {
        return std::nullopt;
    }
    std::vector<u8> bytes(static_cast<size_t>(size));
    stream.seekg(0);
    if (!stream.read(reinterpret_cast<char*>(bytes.data()), bytes.size())) {
        return std::nullopt;
    }
    return Decode(bytes, global, pipeline, graphics_hash);
}
} // namespace PipelineBinaryCache

extern std::atomic<u64> g_aln_pipeline_driver_ns;

namespace {
std::atomic<u64> binary_hits{}, binary_misses{}, binary_rejected{}, binary_saved{}, binary_errors{};
std::atomic<u64> binary_index_hits{}, binary_compute_hits{}, binary_compute_misses{};
std::atomic<u64> binary_restore_ns{}, binary_compile_ns{};
std::atomic<u64> binary_restore_calls{}, binary_compile_calls{};
std::atomic<u64> binary_key_ns{}, binary_load_ns{}, binary_handles_ns{};
PipelineCachePolicy::BinaryKeyIndex g_binary_index;
u64 ElapsedNs(std::chrono::steady_clock::time_point started) {
    return u64(std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::steady_clock::now() - started).count());
}
std::string SpirvBlobName(const Shader::Info& info, size_t perm_idx) {
    const u32 spawn = Shader::Optimization::SpawnLoopBoundRevision(info);
    const u32 wave64 = info.cached_wave64_revision.value_or(
        Shader::Optimization::Wave64BinaryRevision(info));
    const u32 revision = wave64 ? spawn + wave64 : spawn;
    return PipelineCachePolicy::ShaderBinaryName(info.pgm_hash, perm_idx, revision);
}
PipelineBinaryCache::Key BinaryKey(const vk::PipelineBinaryKeyKHR& key) {
    if (!key.keySize || key.keySize > VK_MAX_PIPELINE_BINARY_KEY_SIZE_KHR) {
        return {};
    }
    return {key.key.begin(), key.key.begin() + key.keySize};
}
std::string HexKey(const PipelineBinaryCache::Key& key) {
    std::string name;
    name.reserve(key.size() * 2);
    for (const auto byte : key) {
        name += fmt::format("{:02x}", byte);
    }
    return name;
}

std::optional<std::vector<PipelineBinaryCache::Binary>> LoadLegacyBinary(
    const std::filesystem::path& directory, const std::string& name,
    const PipelineBinaryCache::Key& global, const PipelineBinaryCache::Key& pipeline) {
    using Index = std::unordered_multimap<std::string, std::pair<std::filesystem::path, u64>>;
    static std::mutex mutex;
    static std::map<std::filesystem::path, Index> indexes;
    std::vector<std::pair<std::filesystem::path, u64>> candidates;
    {
        std::scoped_lock lock{mutex};
        auto [it, inserted] = indexes.try_emplace(directory);
        if (inserted) {
            std::error_code error;
            for (std::filesystem::directory_iterator files(directory, error), end;
                 !error && files != end; files.increment(error)) {
                const auto stem = files->path().stem().string();
                if (files->path().extension() != ".bin" || stem.size() < 18 || stem[16] != '_') {
                    continue;
                }
                try {
                    size_t used = 0;
                    const auto hash = std::stoull(stem.substr(0, 16), &used, 16);
                    if (used == 16) {
                        it->second.emplace(stem.substr(17), std::pair{files->path(), hash});
                    }
                } catch (const std::exception&) {
                }
            }
        }
        const auto [first, last] = it->second.equal_range(name);
        for (auto entry = first; entry != last; ++entry) {
            candidates.push_back(entry->second);
        }
    }
    for (const auto& [file, hash] : candidates) {
        if (auto binaries = PipelineBinaryCache::Load(file, global, pipeline, hash)) {
            return binaries;
        }
    }
    return std::nullopt;
}

template <typename CreateInfo, typename CreateFn>
vk::ResultValue<vk::UniquePipeline> CreateCachedPipeline(
    vk::Device device, vk::PipelineCache cache, const CreateInfo& info,
    const vk::PipelineBinaryKeyKHR& global_key, const std::filesystem::path& directory,
    PipelineCachePolicy::Digest128 digest, bool is_compute, CreateFn&& create_raw) {
    using namespace PipelineBinaryCache;
    const auto& dispatch = VULKAN_HPP_DEFAULT_DISPATCHER;
    const auto global = BinaryKey(global_key);
    const bool enabled = ValidKey(global) && EmulatorSettings.IsPipelineCacheEnabled();
    const auto create = [&](vk::PipelineCache used_cache, const CreateInfo& used_info,
                            bool restored) {
        const auto started = std::chrono::steady_clock::now();
        auto result = [&] {
            const AlnStats::PipelineBuild build;
            return create_raw(used_cache, used_info);
        }();
        const auto ns = u64(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now() - started)
                                .count());
        if (!is_compute) {
            Vulkan::g_aln_pipeline_driver_ns += ns;
        }
        AlnPerfCounters::Add(restored ? AlnPerfCounters::pipeline_restored : AlnPerfCounters::PipelineCompile(), ns);
        if (enabled) {
            (restored ? binary_restore_ns : binary_compile_ns) += ns;
            ++(restored ? binary_restore_calls : binary_compile_calls);
        }
        return result;
    };
    if (!enabled) {
        return create(cache, info, false);
    }
    SCOPE_EXIT {
        const auto count = binary_hits.load() + binary_misses.load();
        if (count && count % 256 == 0) {
            ReportPipelineBinaryCache();
        }
    };
    const char* prefix = is_compute ? "c_" : "";
    vk::PipelineCreateFlags2CreateInfoKHR flags{
        .pNext = info.pNext,
        .flags = vk::PipelineCreateFlags2{static_cast<VkPipelineCreateFlags>(info.flags)} |
                 vk::PipelineCreateFlagBits2::eCaptureDataKHR,
    };
    auto captured_info = info;
    captured_info.pNext = &flags;
    std::vector<VkPipelineBinaryKHR> handles;
    const auto destroy = [&] {
        for (auto handle : handles) {
            if (handle) {
                dispatch.vkDestroyPipelineBinaryKHR(device, handle, nullptr);
            }
        }
        handles.clear();
    };
    SCOPE_EXIT { destroy(); };

    const auto try_restore = [&](const Key& pipeline_id, bool allow_legacy,
                                 bool& had_binaries) -> std::optional<vk::ResultValue<vk::UniquePipeline>> {
        had_binaries = false;
        const auto name = HexKey(pipeline_id);
        const auto file = directory / (std::string{prefix} + name + ".bin");
        const auto load_started = std::chrono::steady_clock::now();
        auto binaries = Load(file, global, pipeline_id, 0);
        if (!binaries && allow_legacy) {
            binaries = LoadLegacyBinary(directory, name, global, pipeline_id);
            if (binaries) {
                Save(file, Encode(global, pipeline_id, 0, *binaries));
            }
        }
        binary_load_ns += ElapsedNs(load_started);
        if (!binaries) {
            return std::nullopt;
        }
        had_binaries = true;
        std::vector<VkPipelineBinaryKeyKHR> keys(binaries->size());
        std::vector<VkPipelineBinaryDataKHR> data(binaries->size());
        for (size_t i = 0; i < binaries->size(); ++i) {
            keys[i].sType = VK_STRUCTURE_TYPE_PIPELINE_BINARY_KEY_KHR;
            keys[i].keySize = u32((*binaries)[i].key.size());
            std::ranges::copy((*binaries)[i].key, keys[i].key);
            data[i] = {(*binaries)[i].data.size(), (*binaries)[i].data.data()};
        }
        VkPipelineBinaryKeysAndDataKHR stored{u32(keys.size()), keys.data(), data.data()};
        VkPipelineBinaryCreateInfoKHR binary_info{VK_STRUCTURE_TYPE_PIPELINE_BINARY_CREATE_INFO_KHR};
        binary_info.pKeysAndDataInfo = &stored;
        handles.resize(keys.size());
        VkPipelineBinaryHandlesInfoKHR output{VK_STRUCTURE_TYPE_PIPELINE_BINARY_HANDLES_INFO_KHR};
        output.pipelineBinaryCount = u32(handles.size());
        output.pPipelineBinaries = handles.data();
        const auto handles_started = std::chrono::steady_clock::now();
        const auto handles_result =
            dispatch.vkCreatePipelineBinariesKHR(device, &binary_info, nullptr, &output);
        binary_handles_ns += ElapsedNs(handles_started);
        if (handles_result == VK_SUCCESS) {
            VkPipelineBinaryInfoKHR restored{VK_STRUCTURE_TYPE_PIPELINE_BINARY_INFO_KHR};
            restored.pNext = &flags;
            restored.binaryCount = u32(handles.size());
            restored.pPipelineBinaries = handles.data();
            // CAPTURE_DATA is only for compilation, never for binary-backed creation.
            flags.flags = vk::PipelineCreateFlags2{static_cast<VkPipelineCreateFlags>(info.flags)};
            auto restored_info = info;
            restored_info.pNext = &restored;
            auto result = create(nullptr, restored_info, true);
            if (result.result == vk::Result::eSuccess) {
                return result;
            }
        }
        destroy();
        return std::nullopt;
    };

    if (const auto indexed = g_binary_index.Find(digest); indexed && ValidKey(*indexed)) {
        try {
            bool had_binaries = false;
            if (auto restored = try_restore(*indexed, false, had_binaries)) {
                ++binary_hits;
                ++binary_index_hits;
                if (is_compute) {
                    ++binary_compute_hits;
                }
                return std::move(*restored);
            }
            g_binary_index.Erase(digest);
        } catch (const std::exception&) {
            g_binary_index.Erase(digest);
            destroy();
        }
    }

    vk::PipelineCreateInfoKHR key_info{.pNext = &captured_info};
    vk::PipelineBinaryKeyKHR pipeline_key;
    const auto key_started = std::chrono::steady_clock::now();
    const auto key_result = device.getPipelineKeyKHR(&key_info, &pipeline_key);
    binary_key_ns += ElapsedNs(key_started);
    const auto pipeline_id = BinaryKey(pipeline_key);
    if (key_result != vk::Result::eSuccess || !ValidKey(pipeline_id)) {
        ++binary_errors;
        ++binary_misses;
        if (is_compute) {
            ++binary_compute_misses;
        }
        return create(cache, info, false);
    }
    const auto file = directory / (std::string{prefix} + HexKey(pipeline_id) + ".bin");
    try {
        bool had_binaries = false;
        if (auto restored = try_restore(pipeline_id, !is_compute, had_binaries)) {
            if (digest.Valid()) {
                g_binary_index.Put(digest, pipeline_id);
            }
            ++binary_hits;
            if (is_compute) {
                ++binary_compute_hits;
            }
            return std::move(*restored);
        }
        if (had_binaries) {
            ++binary_rejected;
            destroy();
        }
    } catch (const std::exception&) {
        ++binary_errors;
        destroy();
    }
    ++binary_misses;
    if (is_compute) {
        ++binary_compute_misses;
    }
    flags.flags = vk::PipelineCreateFlags2{static_cast<VkPipelineCreateFlags>(info.flags)} |
                  vk::PipelineCreateFlagBits2::eCaptureDataKHR;
    auto result = create(nullptr, captured_info, false);
    if (result.result != vk::Result::eSuccess) {
        ++binary_errors;
        return create(cache, info, false);
    }
    VkReleaseCapturedPipelineDataInfoKHR release{
        VK_STRUCTURE_TYPE_RELEASE_CAPTURED_PIPELINE_DATA_INFO_KHR};
    release.pipeline = *result.value;
    SCOPE_EXIT {
        if (dispatch.vkReleaseCapturedPipelineDataKHR(device, &release, nullptr) != VK_SUCCESS) {
            ++binary_errors;
        }
    };
    try {
        VkPipelineBinaryCreateInfoKHR binary_info{VK_STRUCTURE_TYPE_PIPELINE_BINARY_CREATE_INFO_KHR};
        binary_info.pipeline = *result.value;
        VkPipelineBinaryHandlesInfoKHR output{VK_STRUCTURE_TYPE_PIPELINE_BINARY_HANDLES_INFO_KHR};
        if (dispatch.vkCreatePipelineBinariesKHR(device, &binary_info, nullptr, &output) !=
                VK_SUCCESS ||
            !output.pipelineBinaryCount || output.pipelineBinaryCount > MaxBinaries) {
            ++binary_errors;
            return result;
        }
        handles.resize(output.pipelineBinaryCount);
        output.pPipelineBinaries = handles.data();
        if (dispatch.vkCreatePipelineBinariesKHR(device, &binary_info, nullptr, &output) !=
            VK_SUCCESS) {
            ++binary_errors;
            return result;
        }
        std::vector<Binary> binaries;
        size_t total_size = 0;
        for (const auto handle : handles) {
            VkPipelineBinaryDataInfoKHR data_info{VK_STRUCTURE_TYPE_PIPELINE_BINARY_DATA_INFO_KHR};
            data_info.pipelineBinary = handle;
            vk::PipelineBinaryKeyKHR binary_key;
            size_t size = 0;
            auto* raw_key = reinterpret_cast<VkPipelineBinaryKeyKHR*>(&binary_key);
            if (dispatch.vkGetPipelineBinaryDataKHR(device, &data_info, raw_key, &size, nullptr) !=
                    VK_SUCCESS ||
                !size || size > MaxFileSize || total_size + size > MaxFileSize ||
                !ValidKey(BinaryKey(binary_key))) {
                ++binary_errors;
                return result;
            }
            total_size += size;
            Binary binary{BinaryKey(binary_key), std::vector<u8>(size)};
            if (dispatch.vkGetPipelineBinaryDataKHR(device, &data_info, raw_key, &size,
                                                    binary.data.data()) != VK_SUCCESS ||
                size > binary.data.size()) {
                ++binary_errors;
                return result;
            }
            binary.key = BinaryKey(binary_key);
            binary.data.resize(size);
            binaries.push_back(std::move(binary));
        }
        const auto encoded = Encode(global, pipeline_id, 0, binaries);
        if (Save(file, encoded)) {
            ++binary_saved;
            if (digest.Valid()) {
                g_binary_index.Put(digest, pipeline_id);
            }
        } else {
            ++binary_errors;
        }
    } catch (const std::exception&) {
        ++binary_errors;
    }
    return result;
}
} // namespace

PipelineCachePolicy::Digest128 HashSpirv(std::span<const u32> spv) {
    if (spv.empty()) {
        return {};
    }
    const size_t size = spv.size() * sizeof(u32);
    return {
        XXH3_64bits(spv.data(), size),
        XXH3_64bits_withSeed(spv.data(), size, 0x9e3779b97f4a7c15ull),
    };
}

void ReportPipelineBinaryCache() {
    const auto hits = binary_hits.load();
    const auto misses = binary_misses.load();
    std::printf("Pipeline binary cache: %llu hits (%llu index, %llu compute), %llu compiled "
                "(%llu compute), %llu rejected, %llu saved, %llu cache errors "
                "(restore %.3f ms, compile %.3f ms each)\n",
                static_cast<unsigned long long>(hits),
                static_cast<unsigned long long>(binary_index_hits.load()),
                static_cast<unsigned long long>(binary_compute_hits.load()),
                static_cast<unsigned long long>(misses),
                static_cast<unsigned long long>(binary_compute_misses.load()),
                static_cast<unsigned long long>(binary_rejected.load()),
                static_cast<unsigned long long>(binary_saved.load()),
                static_cast<unsigned long long>(binary_errors.load()),
                binary_restore_ns.load() / 1e6 / std::max(u64{1}, binary_restore_calls.load()),
                binary_compile_ns.load() / 1e6 / std::max(u64{1}, binary_compile_calls.load()));
    char summary[160];
    std::snprintf(summary, sizeof(summary),
                  "pipeline binaries at startup: %llu hits, %llu compiled, %llu rejected, %llu cache errors",
                  static_cast<unsigned long long>(hits), static_cast<unsigned long long>(misses),
                  static_cast<unsigned long long>(binary_rejected.load()),
                  static_cast<unsigned long long>(binary_errors.load()));
    Common::GpuTrace::SetCacheSummary(summary);
}

vk::ResultValue<vk::UniquePipeline> CreateCachedGraphicsPipeline(
    vk::Device device, vk::PipelineCache cache, const vk::GraphicsPipelineCreateInfo& info,
    const GraphicsPipelineKey& key, const vk::PipelineBinaryKeyKHR& global_key,
    const std::filesystem::path& directory, PipelineCachePolicy::Digest128 digest) {
    (void)key;
    return CreateCachedPipeline(
        device, cache, info, global_key, directory, digest, false,
        [device](vk::PipelineCache used_cache, const vk::GraphicsPipelineCreateInfo& used_info) {
            return device.createGraphicsPipelineUnique(used_cache, used_info);
        });
}

vk::ResultValue<vk::UniquePipeline> CreateCachedComputePipeline(
    vk::Device device, vk::PipelineCache cache, const vk::ComputePipelineCreateInfo& info,
    const ComputePipelineKey& key, const vk::PipelineBinaryKeyKHR& global_key,
    const std::filesystem::path& directory, PipelineCachePolicy::Digest128 digest) {
    (void)key;
    return CreateCachedPipeline(
        device, cache, info, global_key, directory, digest, true,
        [device](vk::PipelineCache used_cache, const vk::ComputePipelineCreateInfo& used_info) {
            return device.createComputePipelineUnique(used_cache, used_info);
        });
}

namespace {
std::string GraphicsBlobName(u64 hash) {
    return fmt::format("g_{:#018x}", hash);
}

std::string ComputeBlobName(u64 value) {
    return fmt::format("c_{:#018x}", value);
}

PipelineCachePolicy::StoreIdentity CurrentStore() {
    const auto& game = Common::ElfInfo::Instance();
    return PipelineCachePolicy::CurrentStoreIdentity(
        game.GameSerial(), game.AppVer(), Serialization::ShaderBinaryVersion,
        Serialization::ShaderMetaVersion, Serialization::PipelineKeyVersion,
        sizeof(Shader::Profile));
}

PipelineCachePolicy::GpuIdentity CurrentGpu(const Instance& instance) {
    return {
        .vendor_id = instance.GetVendorID(),
        .device_id = instance.GetDeviceID(),
        .driver_id = u32(instance.GetDriverID()),
        .driver_version = instance.GetDriverVersion(),
        .api_version = instance.ApiVersion(),
    };
}

// The game's own pipelines wait this long for the warm-up builds already running; a driver that
// takes longer is not going to answer a retry either.
constexpr auto WarmupPauseLimit = std::chrono::seconds(10);

// A cached pipeline is an optimisation: one the driver refuses is dropped, and the game builds
// it itself when it needs it.
void DropCachedPipeline(const std::string& name) {
    Storage::DataBase::Instance().Remove(Storage::BlobType::PipelineKey, name);
}
} // namespace

void RegisterPipelineData(const ComputePipelineKey& key,
                          ComputePipeline::SerializationSupport& sdata) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }

    Serialization::Archive ar{};
    Serialization::Writer pldata{ar};

    pldata.Write(Serialization::PipelineKeyVersion);
    pldata.Write(u32{1}); // compute

    key.Serialize(ar);
    sdata.Serialize(ar);

    Storage::DataBase::Instance().Save(Storage::BlobType::PipelineKey,
                                       ComputeBlobName(key.value), ar.TakeOff());
}

void RegisterPipelineData(const GraphicsPipelineKey& key, u64 hash,
                          GraphicsPipeline::SerializationSupport& sdata) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }

    Serialization::Archive ar{};
    Serialization::Writer pldata{ar};

    pldata.Write(Serialization::PipelineKeyVersion);
    pldata.Write(u32{0}); // graphics

    key.Serialize(ar);
    sdata.Serialize(ar);

    Storage::DataBase::Instance().Save(Storage::BlobType::PipelineKey,
                                       GraphicsBlobName(hash), ar.TakeOff());
}

void RegisterShaderMeta(const Shader::Info& info,
                        const std::optional<Shader::Gcn::FetchShaderData>& fetch_shader_data,
                        const Shader::StageSpecialization& spec, size_t perm_hash,
                        size_t perm_idx) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }

    Serialization::Archive ar;
    Serialization::Writer meta{ar};

    meta.Write(Serialization::ShaderMetaVersion);
    meta.Write(Serialization::ShaderBinaryVersion);

    meta.Write(perm_hash);
    meta.Write(perm_idx);

    spec.Serialize(ar);
    info.Serialize(ar);
    if (info.hw_stage == Shader::HwStage::Compute) {
        meta.Write(Serialization::Wave64MetaTag);
        meta.Write(Shader::Optimization::Wave64BinaryRevision(info));
    }

    Storage::DataBase::Instance().Save(Storage::BlobType::ShaderMeta,
                                       fmt::format("{:#018x}", perm_hash), ar.TakeOff());
}

void RegisterShaderBinary(std::vector<u32>&& spv, const Shader::Info& info, size_t perm_idx) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }

    Storage::DataBase::Instance().Save(Storage::BlobType::ShaderBinary,
                                       SpirvBlobName(info, perm_idx),
                                       std::move(spv));
}

bool LoadShaderMeta(Serialization::Archive& ar, Shader::Info& info,
                    std::optional<Shader::Gcn::FetchShaderData>& fetch_shader_data,
                    Shader::StageSpecialization& spec, size_t& perm_idx) {
    Serialization::Reader meta{ar};

    try {
        u32 meta_version{};
        meta.Read(meta_version);
        if (meta_version != Serialization::ShaderMetaVersion) {
            return false;
        }

        u32 binary_version{};
        meta.Read(binary_version);
        if (binary_version != Serialization::ShaderBinaryVersion) {
            return false;
        }

        u64 perm_hash_ar{};
        meta.Read(perm_hash_ar);
        meta.Read(perm_idx);

        spec.Deserialize(ar);
        info.Deserialize(ar);
        if (info.hw_stage == Shader::HwStage::Compute && ar.Remaining() >= sizeof(u32) * 2) {
            u32 tag{};
            meta.Read(tag);
            u32 revision{};
            meta.Read(revision);
            if (tag == Serialization::Wave64MetaTag && revision != 0 &&
                revision != Shader::Optimization::Wave64LoweringRevision) {
                return false;
            }
            if (tag == Serialization::Wave64MetaTag) {
                info.cached_wave64_revision = revision;
            }
        }
    } catch (const Serialization::CorruptData&) {
        Storage::DataBase::Instance().ReportCorrupt("shader entry");
        return false;
    }

    // Motion vertex shaders embed session-local buffer device addresses. They must be
    // recompiled for the current allocation, never loaded from a previous process.
    if (info.hw_stage == Shader::HwStage::Vertex && spec.runtime_info.hw.vs.motion_vectors) {
        return false;
    }

    fetch_shader_data = spec.fetch_shader_data;
    return true;
}

static std::vector<u32> LoadShaderSpirv(const Shader::Info& info,
                                        const Shader::RuntimeInfo& runtime, size_t perm_idx,
                                        const Shader::Profile& profile) {
    const bool legacy_compute = info.hw_stage == Shader::HwStage::Compute &&
                                !info.cached_wave64_revision.has_value();
    if (legacy_compute && info.shared_memory_scratch_size) {
        return {};
    }
    std::vector<u32> spirv;
    Storage::DataBase::Instance().Load(Storage::BlobType::ShaderBinary,
                                       SpirvBlobName(info, perm_idx), spirv);
    if (legacy_compute && profile.subgroup_size != 64) {
        const auto [x, y, z] = runtime.hw.cs.workgroup_size;
        if (u64{x} * y * z > 32 && Shader::Optimization::LegacyWave64SpirvNeedsRecompile(spirv)) {
            return {};
        }
    }
    return spirv;
}

void ComputePipelineKey::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer key{ar};
    key.Write(value);
}

bool ComputePipelineKey::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader key{ar};
    key.Read(value);
    return true;
}

void ComputePipeline::SerializationSupport::Serialize(Serialization::Archive& ar) const {
    // Nothing here yet
    return;
}

bool ComputePipeline::SerializationSupport::Deserialize(Serialization::Archive& ar) {
    // Nothing here yet
    return true;
}

bool PipelineCache::LoadComputePipeline(Serialization::Archive& ar) {
    SCOPE_EXIT {
        sel.infos.fill(nullptr);
        sel.modules.fill(nullptr);
        sel.spv_hashes.fill({});
    };
    compute_key.Deserialize(ar);

    ComputePipeline::SerializationSupport sdata{};
    sdata.Deserialize(ar);

    std::vector<u8> meta_blob;
    Storage::DataBase::Instance().Load(Storage::BlobType::ShaderMeta,
                                       fmt::format("{:#018x}", compute_key.value), meta_blob);
    if (meta_blob.empty()) {
        return false;
    }

    Serialization::Archive meta_ar{std::move(meta_blob)};

    if (!LoadPipelineStage(meta_ar, 0)) {
        return false;
    }

    std::unique_ptr<ComputePipeline> pipeline;
    try {
        pipeline = std::make_unique<ComputePipeline>(instance, scheduler, desc_heap, profile,
                                                     *pipeline_cache, compute_key, *sel.infos[0],
                                                     sel.modules[0], sdata, true,
                                                     sel.spv_hashes[0]);
    } catch (const PipelineCreationFailed& error) {
        LOG_WARNING(Render_Vulkan, "Pipeline warm-up: {}; left to the game", error.what());
        DropCachedPipeline(ComputeBlobName(compute_key.value));
        return false;
    }

    const bool is_new = compute_pipelines.try_emplace(compute_key, std::move(pipeline)).second;
    ASSERT(is_new);
    return true;
}

void GraphicsPipelineKey::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer key{ar};

    key.Write(this, sizeof(*this));
}

bool GraphicsPipelineKey::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader key{ar};

    key.Read(this, sizeof(*this));
    if (num_color_attachments > AmdGpu::NUM_COLOR_BUFFERS) {
        throw Serialization::CorruptData{};
    }
    return true;
}

void GraphicsPipeline::SerializationSupport::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer sdata{ar};

    sdata.Write(&vertex_attributes, sizeof(vertex_attributes));
    sdata.Write(&vertex_bindings, sizeof(vertex_bindings));
    sdata.Write(&divisors, sizeof(divisors));
    sdata.Write(multisampling);
    sdata.Write(tcs);
    sdata.Write(tes);
}

bool GraphicsPipeline::SerializationSupport::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader sdata{ar};

    sdata.Read(&vertex_attributes, sizeof(vertex_attributes));
    sdata.Read(&vertex_bindings, sizeof(vertex_bindings));
    sdata.Read(&divisors, sizeof(divisors));
    sdata.Read(multisampling);
    sdata.Read(tcs);
    sdata.Read(tes);
    if (vertex_attributes.size() > MaxVertexBufferCount ||
        vertex_bindings.size() > MaxVertexBufferCount || divisors.size() > MaxVertexBufferCount ||
        multisampling.pNext || multisampling.pSampleMask) {
        throw Serialization::CorruptData{};
    }
    return true;
}

bool PipelineCache::LoadGraphicsPipeline(Serialization::Archive& ar) {
    SCOPE_EXIT {
        sel.infos.fill(nullptr);
        sel.modules.fill(nullptr);
        sel.spv_hashes.fill({});
        sel.fetch_shader.reset();
    };
    sel.graphics_key.Deserialize(ar);

    GraphicsPipeline::SerializationSupport sdata{};
    sdata.Deserialize(ar);

    for (int stage_idx = 0; stage_idx < MaxShaderStages; ++stage_idx) {
        const auto& hash = sel.graphics_key.stage_hashes[stage_idx];
        if (!hash) {
            continue;
        }

        std::vector<u8> meta_blob;
        Storage::DataBase::Instance().Load(Storage::BlobType::ShaderMeta,
                                           fmt::format("{:#018x}", hash), meta_blob);
        if (meta_blob.empty()) {
            return false;
        }

        Serialization::Archive meta_ar{std::move(meta_blob)};

        if (!LoadPipelineStage(meta_ar, stage_idx)) {
            return false;
        }
    }

    std::unique_ptr<GraphicsPipeline> pipeline;
    try {
        pipeline = std::make_unique<GraphicsPipeline>(
            instance, scheduler, desc_heap, profile, sel.graphics_key, *pipeline_cache, sel.infos,
            sel.runtime_infos, sel.fetch_shader, sel.modules, sdata, true, sel.spv_hashes);
    } catch (const PipelineCreationFailed& error) {
        LOG_WARNING(Render_Vulkan, "Pipeline warm-up: {}; left to the game", error.what());
        DropCachedPipeline(GraphicsBlobName(std::hash<GraphicsPipelineKey>{}(sel.graphics_key)));
        return false;
    }

    const bool is_new =
        graphics_pipelines.try_emplace(sel.graphics_key, std::move(pipeline)).second;
    ASSERT(is_new);
    return true;
}

bool PipelineCache::LoadPipelineStage(Serialization::Archive& ar, size_t stage) {
    auto program = std::make_unique<Program>();
    Shader::StageSpecialization spec{};
    spec.info = &program->info;
    size_t perm_idx{};
    if (!LoadShaderMeta(ar, program->info, sel.fetch_shader, spec, perm_idx)) {
        return false;
    }

    const auto spv = LoadShaderSpirv(program->info, spec.runtime_info, perm_idx, profile);
    if (spv.empty()) {
        return false;
    }

    const auto spv_hash = HashSpirv(spv);
    vk::ShaderModule module{};

    auto [it_pgm, new_program] = program_cache.try_emplace(program->info.pgm_hash);
    if (new_program) {
        module = CompileSPV(spv, instance.GetDevice());
        Common::GpuTrace::NoteShaderRestored();
        it_pgm.value() = std::move(program);
    } else {
        const auto& it = std::ranges::find(it_pgm.value()->modules, spec, &Program::Module::spec);
        if (it != it_pgm.value()->modules.end()) {
            // A matching permutation is valid only at its original index. A different index means
            // the store holds entries from more than one cache generation, so this pipeline is
            // left to compile at runtime.
            const auto idx = std::distance(it_pgm.value()->modules.begin(), it);
            if (perm_idx != idx) {
                LOG_WARNING(Render_Vulkan,
                            "Cached permutation {} of {}_{:x} conflicts with index {}, skipping "
                            "preload",
                            perm_idx, program->info.hw_stage, program->info.pgm_hash, idx);
                return false;
            }
            module = it->module;
        } else {
            module = CompileSPV(spv, instance.GetDevice());
            Common::GpuTrace::NoteShaderRestored();
        }
    }
    it_pgm.value()->InsertPermut(module, std::move(spec), perm_idx, spv_hash);

    sel.infos[stage] = &it_pgm.value()->info;
    sel.modules[stage] = module;
    sel.spv_hashes[stage] = spv_hash;

    return true;
}

bool PipelineCache::TryLoadProgramFromDisk(u64 pgm_hash) {
    auto& db = Storage::DataBase::Instance();
    std::unique_ptr<Program> program;
    for (size_t expected_idx = 0; expected_idx < Serialization::MaxStoredPermutations; ++expected_idx) {
        const u64 perm_hash = HashCombine(pgm_hash, expected_idx);
        std::vector<u8> meta_blob;
        db.Load(Storage::BlobType::ShaderMeta, fmt::format("{:#018x}", perm_hash), meta_blob);
        if (meta_blob.empty()) {
            break;
        }
        auto candidate = std::make_unique<Program>();
        Shader::StageSpecialization spec{};
        spec.info = &candidate->info;
        std::optional<Shader::Gcn::FetchShaderData> fetch;
        size_t loaded_idx{};
        Serialization::Archive meta_ar{std::move(meta_blob)};
        if (!LoadShaderMeta(meta_ar, candidate->info, fetch, spec, loaded_idx) ||
            loaded_idx != expected_idx || candidate->info.pgm_hash != pgm_hash) {
            break;
        }
        const auto spv = LoadShaderSpirv(candidate->info, spec.runtime_info, loaded_idx, profile);
        if (spv.empty()) {
            break;
        }
        const auto spv_hash = HashSpirv(spv);
        const auto module = CompileSPV(spv, instance.GetDevice());
        if (!program) {
            program = std::move(candidate);
        }
        spec.info = &program->info;
        program->InsertPermut(module, std::move(spec), loaded_idx, spv_hash);
    }
    if (!program || program->modules.empty()) {
        return false;
    }
    program->info_template = std::make_unique<Shader::Info>(program->info);
    {
        std::unique_lock lk{programs_mutex};
        if (program_cache.contains(pgm_hash)) {
            for (const auto& m : program->modules) {
                if (m.module) {
                    instance.GetDevice().destroyShaderModule(m.module);
                }
            }
            return true;
        }
        program_cache.emplace(pgm_hash, std::move(program));
    }
    on_demand_shader_restores.fetch_add(1, std::memory_order_relaxed);
    Common::GpuTrace::NoteShaderRestored();
    return true;
}

bool PipelineCache::TryLoadPermutationFromDisk(Program& program, u64 pgm_hash,
                                               const Shader::StageSpecialization& wanted,
                                               size_t perm_idx) {
    auto& db = Storage::DataBase::Instance();
    const auto try_slot = [&](size_t stored) {
        Shader::Info loaded_info{};
        Shader::StageSpecialization spec{};
        spec.info = &loaded_info;
        std::optional<Shader::Gcn::FetchShaderData> fetch;
        size_t loaded_idx{};
        std::vector<u8> meta_blob;
        db.Load(Storage::BlobType::ShaderMeta, fmt::format("{:#018x}", HashCombine(pgm_hash, stored)),
                meta_blob);
        if (meta_blob.empty()) {
            return false;
        }
        Serialization::Archive meta_ar{std::move(meta_blob)};
        if (!LoadShaderMeta(meta_ar, loaded_info, fetch, spec, loaded_idx) ||
            loaded_idx != stored || loaded_info.pgm_hash != pgm_hash || spec != wanted) {
            return false;
        }
        const auto spv = LoadShaderSpirv(loaded_info, spec.runtime_info, loaded_idx, profile);
        if (spv.empty()) {
            return false;
        }
        const auto spv_hash = HashSpirv(spv);
        const auto module = CompileSPV(spv, instance.GetDevice());
        spec.info = &program.info;
        {
            std::unique_lock lk{programs_mutex};
            if (perm_idx < program.modules.size() && program.modules[perm_idx].module) {
                instance.GetDevice().destroyShaderModule(module);
                return false;
            }
            program.InsertPermut(module, std::move(spec), perm_idx, spv_hash);
        }
        on_demand_shader_restores.fetch_add(1, std::memory_order_relaxed);
        Common::GpuTrace::NoteShaderRestored();
        return true;
    };
    // A draw order that differs from the one that wrote the store can leave the same specialization in another slot.
    // Reusing it there avoids translating and compiling the shader again; the pipeline key still uses this run's slot.
    // The slot the old code would have loaded is tried first, so the common case reads one blob.
    if (try_slot(perm_idx)) {
        return true;
    }
    for (size_t stored = 0; stored < Serialization::MaxStoredPermutations; ++stored) {
        if (stored != perm_idx && try_slot(stored)) {
            return true;
        }
    }
    return false;
}

void PipelineCache::LoadBinaryIndex() {
    using namespace PipelineCachePolicy;
    const auto global = BinaryKey(instance.GetPipelineBinaryGlobalKey());
    const u64 profile_hash = XXH3_64bits(&profile, sizeof(profile));
    const auto id = MakeBinaryIndexIdentity(CurrentStore(), CurrentGpu(instance), profile_hash,
                                            global);
    if (!cache_reusable || global.empty()) {
        g_binary_index.Reset(id);
        return;
    }
    std::vector<u8> index_bytes;
    Storage::DataBase::Instance().Load(Storage::BlobType::ShaderProfile, "binary_index",
                                       index_bytes);
    const auto status = g_binary_index.Load(index_bytes, id);
    if (status == IndexLoadStatus::Loaded) {
        std::printf("Pipeline binary index: loaded %zu entries\n", g_binary_index.Size());
    } else if (status == IndexLoadStatus::Incompatible || status == IndexLoadStatus::Corrupt) {
        std::printf("Pipeline binary index: %s, rebuilding\n",
                    std::string(ToString(status)).c_str());
    }
}

bool PipelineCache::CheckCacheProfile() {
    cache_reusable = false;
    if (!EmulatorSettings.IsPipelineCacheEnabled()) {
        Common::GpuTrace::SetCacheState("disabled");
        return false;
    }

    using namespace PipelineCachePolicy;
    auto& db = Storage::DataBase::Instance();
    db.Open();

    std::vector<u8> profile_data, identity_data;
    db.Load(Storage::BlobType::ShaderProfile, "profile", profile_data);
    db.Load(Storage::BlobType::ShaderProfile, "identity", identity_data);
    const auto current = CurrentStore();
    const auto verdict = CheckStore(identity_data, current);
    bool profile_match = false;
    if (profile_data.size() == sizeof(Shader::Profile)) {
        Shader::Profile cached_profile{};
        std::memcpy(&cached_profile, profile_data.data(), sizeof(cached_profile));
        profile_match = cached_profile == profile;
    }
    const bool reusable = verdict == StoreVerdict::Reuse && profile_match;
    const auto action =
        DecideStoreAction(verdict, !profile_data.empty(), profile_match, !reusable && db.IsEmpty());
    Common::GpuTrace::SetCacheState(CacheStateText(action, verdict).c_str());
    if (action == StoreAction::Reuse) {
        cache_reusable = true;
        LoadBinaryIndex();
        return true;
    }

    // aln: upstream closed the cache for the session here, so it was never rewritten and every
    // later session compiled every shader again (stutters on each new area). Start a fresh
    // cache for this build and GPU instead.
    std::vector<u8> warmup_data;
    if (action == StoreAction::Rebuild) {
        std::printf("Pipeline cache: %s, rebuilding\n",
                    verdict != StoreVerdict::Reuse ? std::string(ToString(verdict)).c_str()
                                                   : "shader profile changed");
        db.Load(Storage::BlobType::ShaderProfile, "warmup", warmup_data);
        db.Clear();
    }
    db.FinishPreload();
    profile_data.resize(sizeof(profile));
    std::memcpy(profile_data.data(), &profile, sizeof(profile));
    db.Save(Storage::BlobType::ShaderProfile, "profile", std::move(profile_data));
    db.Save(Storage::BlobType::ShaderProfile, "identity", EncodeStoreIdentity(current));
    if (!warmup_data.empty()) {
        db.Save(Storage::BlobType::ShaderProfile, "warmup", std::move(warmup_data));
    }
    LoadBinaryIndex();
    return false;
}

void PipelineCache::ChooseWarmupMode() {
    using namespace PipelineCachePolicy;
    std::vector<u8> stored;
    Storage::DataBase::Instance().Load(Storage::BlobType::ShaderProfile, "warmup", stored);
    if (stored.empty()) {
        return;
    }
    if (PipelineCachePolicy::ChooseWarmupMode(stored, CurrentGpu(instance)) == WarmupMode::Serial) {
        build_gate.EnableSerial();
        std::printf("Pipeline warm-up: one pipeline at a time on this driver (a parallel build "
                    "failed before)\n");
    } else if (DecodeWarmupPolicy(stored)) {
        std::printf("Pipeline warm-up: another GPU or driver than the one that failed, parallel "
                    "builds\n");
    }
}

void PipelineCache::EnableSerialBuilds(std::string_view reason) {
    if (!build_gate.EnableSerial()) {
        return;
    }
    std::printf("Pipeline warm-up: %.*s; building one pipeline at a time from now on\n",
                int(reason.size()), reason.data());
    const PipelineCachePolicy::WarmupPolicy policy{CurrentGpu(instance), 1};
    Storage::DataBase::Instance().Save(Storage::BlobType::ShaderProfile, "warmup",
                                       PipelineCachePolicy::EncodeWarmupPolicy(policy));
}

void PipelineCache::WarmUp(const std::function<void(u32, u32)>& progress) {
    if (!CheckCacheProfile()) {
        return;
    }

    u32 num_pipelines{};
    u32 num_total_pipelines{};
    const u32 expected =
        u32(Storage::DataBase::Instance().CountBlobs(Storage::BlobType::PipelineKey));
    const auto started = std::chrono::steady_clock::now();
    const auto report = [&] {
        if (progress) {
            progress(num_total_pipelines, std::max(expected, num_total_pipelines));
        }
    };

    auto& db = Storage::DataBase::Instance();
    db.ForEachBlob(
        Storage::BlobType::PipelineKey, [&](std::vector<u8>&& data, const std::string& name) {
            ++num_total_pipelines;
            report();

            Serialization::Archive ar{std::move(data)};
            Serialization::Reader pldata{ar};

            try {
                u32 version{};
                pldata.Read(version);
                if (version != Serialization::PipelineKeyVersion) {
                    return;
                }

                u32 is_compute{};
                pldata.Read(is_compute);

                const bool result = is_compute ? LoadComputePipeline(ar) : LoadGraphicsPipeline(ar);
                if (result) {
                    ++num_pipelines;
                }
            } catch (const Serialization::CorruptData&) {
                db.ReportCorrupt("pipeline entry");
                db.Remove(Storage::BlobType::PipelineKey, name);
            }
        });

    std::printf("Pipeline warm-up: %u of %u pipelines in %.2f s\n", num_pipelines,
                num_total_pipelines,
                std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
    LOG_INFO(Render, "Preloaded {} pipelines", num_pipelines);
    ReportPipelineBinaryCache();
    if (num_total_pipelines > num_pipelines) {
        LOG_WARNING(Render, "{} stale pipelines were found. Consider re-generating the cache",
                    num_total_pipelines - num_pipelines);
    }

    Storage::DataBase::Instance().FinishPreload();
    FlushFastStartMetadata();
}

void PipelineCache::StartOnDemand() {
    CheckCacheProfile();
    Storage::DataBase::Instance().FinishPreload();
    std::printf("Pipeline startup: on demand, no bulk warm-up\n");
}

void PipelineCache::NoteStartupPipeline(std::string_view blob_name) {
    if (startup_order.Record(blob_name) && startup_order.Full() &&
        Storage::DataBase::Instance().IsOpened()) {
        if (auto snapshot = startup_order.TakeSnapshot(CurrentStore())) {
            Storage::DataBase::Instance().Save(Storage::BlobType::ShaderProfile, "startup_order",
                                               std::move(*snapshot));
        }
    }
}

void PipelineCache::FlushFastStartMetadata() {
    auto& db = Storage::DataBase::Instance();
    if (!db.IsOpened()) {
        return;
    }
    if (auto index_bytes = g_binary_index.TakeDirtySnapshot()) {
        db.Save(Storage::BlobType::ShaderProfile, "binary_index", std::move(*index_bytes));
    }
    if (auto order_bytes = startup_order.TakeSnapshot(CurrentStore())) {
        db.Save(Storage::BlobType::ShaderProfile, "startup_order", std::move(*order_bytes));
    }
}

// aln: one cached shader stage read by the background warm-up, shared by every cached
// pipeline that uses it. Workers read only immutable build_info/module/spv_hash; the GPU thread
// merges `program` into program_cache once (MergeWarmStage).
struct PipelineCache::WarmStage {
    vk::Device device;
    std::unique_ptr<Program> program;
    std::unique_ptr<const Shader::Info> build_info;
    Shader::StageSpecialization spec{};
    std::optional<Shader::Gcn::FetchShaderData> fetch;
    size_t perm_idx{};
    vk::ShaderModule module{};
    PipelineCachePolicy::Digest128 spv_hash{};
    // GPU thread, from the merge on.
    bool merged = false;
    bool module_kept = false;           ///< the module now belongs to a Program
    const Shader::Info* info = nullptr; ///< null: not usable (read failed or conflict)
    vk::ShaderModule result{};

    ~WarmStage() {
        if (module && !module_kept) {
            device.destroyShaderModule(module);
        }
    }
};

// aln: StartBackgroundWarmUp. The pool reads the store in startup-priority order and builds
// pipelines immediately at low priority; the GPU thread merges stages and publishes them.
struct PipelineCache::BackgroundWarmup {
    struct Built {
        bool is_compute = false;
        bool priority = false;
        GraphicsPipelineKey graphics_key{};
        ComputePipelineKey compute_key{};
        std::array<std::shared_ptr<WarmStage>, MaxShaderStages> stages{};
        std::unique_ptr<GraphicsPipeline> graphics;
        std::unique_ptr<ComputePipeline> compute;
    };

    std::vector<std::unordered_map<u64, std::shared_ptr<WarmStage>>> reader_stages; ///< one map per reader
    WarmupClaimSet<GraphicsPipelineKey> game_graphics;
    WarmupClaimSet<ComputePipelineKey> game_compute;
    WarmupInbox<Built> built;
    std::atomic<u32> total{0}, startup_total{0}, done{0}, skipped_game{0};
    std::atomic<u32> readers_left{0};
    std::atomic<bool> stopping{false};
    std::atomic<u64> reader_ns{0}, entry_ns{0}, shader_io_ns{0}, module_ns{0};
    std::atomic<u64> build_queue_ns{0}, build_ns{0};
    std::atomic<u32> entries{0}, modules{0}, submitted{0}, completed{0};
    u64 pump_ns = 0, pump_max_ns = 0, pump_gap_max_ns = 0;
    u32 batches = 0;
    bool finished = false;
    u32 loaded = 0, startup_loaded = 0, threads = 0;
    std::chrono::steady_clock::time_point started, last_batch;
    std::chrono::steady_clock::time_point last_pump{}, last_report{};
    std::unique_ptr<WarmupPool> pool; ///< last: its jobs use the members above
};

void PipelineCache::MarkGameOwnedGraphics(const GraphicsPipelineKey& key) {
    if (background && !background->finished) {
        background->game_graphics.Mark(key);
    }
}

void PipelineCache::MarkGameOwnedCompute(const ComputePipelineKey& key) {
    if (background && !background->finished) {
        background->game_compute.Mark(key);
    }
}

bool PipelineCache::StartBackgroundWarmUp() {
    if (!Storage::DataBase::Instance().ConcurrentReads()) {
        return false;
    }
    if (!CheckCacheProfile()) {
        return true; // nothing cached yet
    }
    ChooseWarmupMode();
    std::vector<std::string> saved_startup_order;
    {
        std::vector<u8> order_bytes;
        Storage::DataBase::Instance().Load(Storage::BlobType::ShaderProfile, "startup_order",
                                           order_bytes);
        const auto status = PipelineCachePolicy::DecodeStartupOrder(order_bytes, CurrentStore(),
                                                                    saved_startup_order);
        if (status == PipelineCachePolicy::IndexLoadStatus::Corrupt ||
            status == PipelineCachePolicy::IndexLoadStatus::Incompatible) {
            std::printf("Pipeline startup order: %s, rebuilding\n",
                        std::string(PipelineCachePolicy::ToString(status)).c_str());
        }
        startup_order.SetBaseline(saved_startup_order);
    }
    background = new BackgroundWarmup;
    auto& warm = *background;
    warm.started = std::chrono::steady_clock::now();
    warm.threads = WarmupThreadCount(std::max(1u, std::thread::hardware_concurrency()));
    warm.pool = std::make_unique<WarmupPool>(
        warm.threads,
        [] {
            Common::SetCurrentThreadName("aln:ShaderWarmup");
            Common::SetCurrentThreadPriority(Common::ThreadPriority::Low);
        },
        [](std::string_view message) {
            if (!message.empty()) {
                LOG_ERROR(Render_Vulkan, "aln: warm-up pipeline failed: {}", message);
            } else {
                LOG_ERROR(Render_Vulkan, "aln: warm-up pipeline failed");
            }
        });
    const size_t startup_hint = saved_startup_order.size();
    // One distributor lists and orders the entries; several readers load their stages (the metadata cost is file IO)
    // and push builds, so the priority entries reach the builders without a single reader thread in front of them.
    warm.pool->Push([this, &warm, saved_order = std::move(saved_startup_order)]() mutable {
        auto& db = Storage::DataBase::Instance();
        const auto blobs = db.ListBlobs(Storage::BlobType::PipelineKey);
        auto ordered = PipelineCachePolicy::OrderWarmupEntries(blobs, saved_order);
        warm.total.store(u32(ordered.names.size()), std::memory_order_relaxed);
        warm.startup_total.store(u32(ordered.priority_count), std::memory_order_relaxed);
        auto names = std::make_shared<const std::vector<std::string>>(std::move(ordered.names));
        const size_t priority_count = ordered.priority_count;
        const u32 readers = PipelineCachePolicy::WarmupReaderCount(warm.threads, names->size());
        warm.reader_stages.resize(readers);
        warm.readers_left.store(readers, std::memory_order_release);
        for (u32 r = 0; r < readers; ++r) {
            const bool queued =
                warm.pool->Push([this, &warm, names, r, readers, priority_count] {
                    SCOPE_EXIT {
                        warm.reader_stages[r].clear();
                        if (warm.readers_left.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                            warm.reader_ns.store(ElapsedNs(warm.started), std::memory_order_relaxed);
                        }
                    };
                    auto& db = Storage::DataBase::Instance();
                    for (size_t i = r; i < names->size(); i += readers) {
                        if (warm.stopping.load(std::memory_order_relaxed)) {
                            break;
                        }
                        std::vector<u8> data;
                        db.Load(Storage::BlobType::PipelineKey, (*names)[i], data);
                        if (data.empty()) {
                            warm.done.fetch_add(1, std::memory_order_relaxed);
                            continue;
                        }
                        if (!ReadWarmEntry(warm, warm.reader_stages[r], std::move(data), (*names)[i],
                                           i < priority_count)) {
                            break;
                        }
                    }
                    return true;
                });
            if (!queued &&
                warm.readers_left.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                warm.reader_ns.store(ElapsedNs(warm.started), std::memory_order_relaxed);
            }
        }
        return true;
    });
    std::printf("Pipeline warm-up: loading in the background (%u threads, %zu startup-priority)\n",
                warm.threads, startup_hint);
    return true;
}

bool PipelineCache::ReadWarmEntry(BackgroundWarmup& warm,
                                  std::unordered_map<u64, std::shared_ptr<WarmStage>>& stages,
                                  std::vector<u8>&& data, const std::string& name, bool priority) {
    const auto entry_started = std::chrono::steady_clock::now();
    SCOPE_EXIT { warm.entry_ns += ElapsedNs(entry_started); ++warm.entries; };
    const auto skip = [&] {
        warm.done.fetch_add(1, std::memory_order_relaxed);
        return true;
    };
    Serialization::Archive ar{std::move(data)};
    Serialization::Reader pldata{ar};
    bool compute = false;
    GraphicsPipelineKey graphics_key{};
    ComputePipelineKey compute_key{};
    GraphicsPipeline::SerializationSupport sdata{};
    std::array<u64, MaxShaderStages> hashes{};
    try {
        u32 version{};
        pldata.Read(version);
        if (version != Serialization::PipelineKeyVersion) {
            return skip();
        }
        u32 is_compute{};
        pldata.Read(is_compute);

        compute = is_compute != 0;
        if (compute) {
            compute_key.Deserialize(ar);
            ComputePipeline::SerializationSupport compute_sdata{};
            compute_sdata.Deserialize(ar);
            hashes[0] = compute_key.value;
        } else {
            graphics_key.Deserialize(ar);
            sdata.Deserialize(ar);
            for (u32 i = 0; i < MaxShaderStages; ++i) {
                hashes[i] = graphics_key.stage_hashes[i];
            }
        }
    } catch (const Serialization::CorruptData&) {
        Storage::DataBase::Instance().ReportCorrupt("pipeline entry");
        Storage::DataBase::Instance().Remove(Storage::BlobType::PipelineKey, name);
        return skip();
    }

    if (compute ? warm.game_compute.Contains(compute_key)
                : warm.game_graphics.Contains(graphics_key)) {
        warm.skipped_game.fetch_add(1, std::memory_order_relaxed);
        return skip();
    }

    auto& db = Storage::DataBase::Instance();
    std::array<std::shared_ptr<WarmStage>, MaxShaderStages> entry_stages{};
    std::array<const Shader::Info*, MaxShaderStages> infos{};
    std::array<vk::ShaderModule, MaxShaderStages> modules{};
    std::array<PipelineCachePolicy::Digest128, MaxShaderStages> spv_hashes{};
    std::optional<Shader::Gcn::FetchShaderData> fetch;
    for (u32 i = 0; i < MaxShaderStages; ++i) {
        if (!hashes[i]) {
            continue;
        }
        auto& stage = stages[hashes[i]];
        if (!stage) {
            stage = std::make_shared<WarmStage>();
            stage->device = instance.GetDevice();
            stage->program = std::make_unique<Program>();
            stage->spec.info = &stage->program->info;
            const auto io_started = std::chrono::steady_clock::now();
            u64 module_time = 0;
            std::vector<u8> meta_blob;
            db.Load(Storage::BlobType::ShaderMeta, fmt::format("{:#018x}", hashes[i]), meta_blob);
            if (!meta_blob.empty()) {
                Serialization::Archive meta_ar{std::move(meta_blob)};
                if (LoadShaderMeta(meta_ar, stage->program->info, stage->fetch, stage->spec,
                                   stage->perm_idx)) {
                    const auto spv =
                        LoadShaderSpirv(stage->program->info, stage->spec.runtime_info,
                                        stage->perm_idx, profile);
                    if (!spv.empty()) {
                        stage->spv_hash = HashSpirv(spv);
                        const auto module_started = std::chrono::steady_clock::now();
                        stage->module = CompileSPV(spv, stage->device);
                        module_time = ElapsedNs(module_started);
                        warm.module_ns += module_time;
                        ++warm.modules;
                        stage->build_info = std::make_unique<const Shader::Info>(stage->program->info);
                    }
                }
            }
            warm.shader_io_ns += ElapsedNs(io_started) - module_time;
            if (!stage->module) {
                stage->merged = true; // unusable: info stays null
            }
        }
        if (!stage->module || !stage->build_info) {
            return skip();
        }
        entry_stages[i] = stage;
        infos[i] = stage->build_info.get();
        modules[i] = stage->module;
        spv_hashes[i] = stage->spv_hash;
        if (stage->fetch) {
            fetch = stage->fetch;
        }
    }

    static const std::array<Shader::RuntimeInfo, MaxShaderStages> no_runtime_infos{};
    ++warm.submitted;
    return warm.pool->Push([this, &warm, queued = std::chrono::steady_clock::now(), compute,
                            priority, graphics_key, compute_key, sdata = std::move(sdata),
                            entry_stages = std::move(entry_stages), infos, modules, spv_hashes,
                            fetch]() mutable {
        if (warm.stopping.load(std::memory_order_relaxed)) {
            return true;
        }
        if (compute ? warm.game_compute.Contains(compute_key)
                    : warm.game_graphics.Contains(graphics_key)) {
            warm.skipped_game.fetch_add(1, std::memory_order_relaxed);
            warm.done.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
        const auto build_started = std::chrono::steady_clock::now();
        warm.build_queue_ns += ElapsedNs(queued);
        SCOPE_EXIT { warm.build_ns += ElapsedNs(build_started); ++warm.completed; };
        const PipelineCachePolicy::BuildGate::Slot slot{
            build_gate, PipelineCachePolicy::BuildGate::Kind::Warmup};
        BackgroundWarmup::Built built{compute, priority, graphics_key, compute_key,
                                      std::move(entry_stages)};
        try {
            if (compute) {
                ComputePipeline::SerializationSupport compute_data{};
                built.compute = std::make_unique<ComputePipeline>(
                    instance, scheduler, desc_heap, profile, *pipeline_cache, compute_key,
                    *infos[0], modules[0], compute_data, true, spv_hashes[0]);
            } else {
                built.graphics = std::make_unique<GraphicsPipeline>(
                    instance, scheduler, desc_heap, profile, graphics_key, *pipeline_cache, infos,
                    no_runtime_infos, fetch, modules, sdata, true, spv_hashes);
            }
        } catch (const PipelineCreationFailed& error) {
            LOG_WARNING(Render_Vulkan, "Pipeline warm-up: {}; left to the game", error.what());
            const auto failure = PipelineCachePolicy::OnWarmupBuildFailure(slot.Overlapped());
            if (failure.drop_entry) {
                DropCachedPipeline(
                    compute ? ComputeBlobName(compute_key.value)
                            : GraphicsBlobName(std::hash<GraphicsPipelineKey>{}(graphics_key)));
            }
            if (failure.record_serial) {
                EnableSerialBuilds("a pipeline failed in a parallel build");
            }
            return false;
        }
        warm.built.Push(std::move(built));
        return true;
    });
}

bool PipelineCache::MergeWarmStage(WarmStage& stage) {
    stage.merged = true;
    const u64 hash = stage.program->info.pgm_hash;
    const auto it_pgm = program_cache.find(hash);
    if (it_pgm == program_cache.end()) {
        Program* program = stage.program.get();
        program->InsertPermut(stage.module, std::move(stage.spec), stage.perm_idx, stage.spv_hash);
        program_cache.emplace(hash, std::move(stage.program));
        stage.module_kept = true;
        stage.result = stage.module;
        stage.info = &program->info;
        return true;
    }
    // The game already uses this shader: its permutations are the ones that count.
    Program& program = *it_pgm->second;
    if (program.pending) {
        return false; // the game is compiling a permutation that takes the next index
    }
    const auto it = std::ranges::find(program.modules, stage.spec, &Program::Module::spec);
    if (it != program.modules.end()) {
        if (size_t(std::distance(program.modules.begin(), it)) != stage.perm_idx) {
            return false;
        }
        stage.result = it->module;
    } else {
        if (stage.perm_idx < program.modules.size() && program.modules[stage.perm_idx].module) {
            return false;
        }
        stage.spec.info = &program.info;
        program.InsertPermut(stage.module, std::move(stage.spec), stage.perm_idx, stage.spv_hash);
        stage.module_kept = true;
        stage.result = stage.module;
    }
    stage.info = &program.info;
    return true;
}

void PipelineCache::PumpWarmUp() {
    if (!background || background->finished) {
        return;
    }
    auto& warm = *background;
    using namespace std::chrono_literals;
    const auto pump_started = std::chrono::steady_clock::now();
    if (warm.last_pump.time_since_epoch().count()) {
        warm.pump_gap_max_ns = std::max(warm.pump_gap_max_ns,
            u64(std::chrono::duration_cast<std::chrono::nanoseconds>(
                    pump_started - warm.last_pump).count()));
    }
    warm.last_pump = pump_started;
    SCOPE_EXIT {
        const auto ns = ElapsedNs(pump_started);
        warm.pump_ns += ns;
        warm.pump_max_ns = std::max(warm.pump_max_ns, ns);
    };

    // Publish ready pipelines within a short frame budget so early draws hit prebuilt entries.
    u32 published_this_pump = 0;
    while (published_this_pump < 256) {
        auto ready = warm.built.Take(64);
        if (ready.empty()) {
            break;
        }
        for (auto& built : ready) {
            const bool already = built.is_compute ? compute_pipelines.contains(built.compute_key)
                                                  : graphics_pipelines.contains(built.graphics_key);
            if (!already) {
                std::array<const Shader::Info*, MaxShaderStages> live_infos{};
                bool usable = true;
                {
                    std::unique_lock lock{programs_mutex};
                    for (u32 i = 0; i < MaxShaderStages && usable; ++i) {
                        if (!built.stages[i]) {
                            continue;
                        }
                        auto& stage = *built.stages[i];
                        if (!stage.merged) {
                            MergeWarmStage(stage);
                        }
                        usable = stage.info != nullptr;
                        live_infos[i] = stage.info;
                    }
                }
                if (usable) {
                    bool kept = false;
                    if (built.graphics) {
                        built.graphics->PublishStages(live_infos);
                        kept = PublishFirst(graphics_pipelines, built.graphics_key,
                                            std::move(built.graphics));
                    } else if (built.compute) {
                        built.compute->PublishStage(live_infos[0]);
                        kept = PublishFirst(compute_pipelines, built.compute_key,
                                            std::move(built.compute));
                    }
                    warm.loaded += kept;
                    if (kept && built.priority) {
                        ++warm.startup_loaded;
                    }
                }
            }
            warm.done.fetch_add(1, std::memory_order_relaxed);
            ++published_this_pump;
        }
        if (std::chrono::steady_clock::now() - pump_started >= 2ms) {
            break;
        }
    }

    const auto now = std::chrono::steady_clock::now();
    if (now - warm.last_batch >= 16ms) {
        warm.last_batch = now;
        ++warm.batches;
        const u32 total = warm.total.load(std::memory_order_relaxed);
        const u32 done = warm.done.load(std::memory_order_relaxed) +
                         warm.pool->failed.load(std::memory_order_relaxed);
        if (total) {
            AlnOverlay::SetBackgroundLoading(done, std::max(total, done));
        }
    }

    if (now - warm.last_report >= 1s) {
        warm.last_report = now;
        std::printf("Warm-up progress: %.2f s, read %u, submitted %u, completed %u, done %u/%u, "
                    "batches %u, reading %u\n",
                    std::chrono::duration<double>(now - warm.started).count(),
                    warm.entries.load(), warm.submitted.load(), warm.completed.load(),
                    warm.done.load(), warm.total.load(), warm.batches, unsigned(warm.readers_left.load()));
    }

    if (warm.readers_left.load(std::memory_order_acquire) != 0 || !warm.pool->Idle() || !warm.built.Empty()) {
        return;
    }
    std::printf("Pipeline warm-up: %u of %u pipelines in %.2f s in the background (%u threads; "
                "priority %u/%u, on-demand %u, skipped %u, shader disk restores %u)\n",
                warm.loaded, warm.total.load(),
                std::chrono::duration<double>(now - warm.started).count(), warm.threads,
                warm.startup_loaded, warm.startup_total.load(),
                on_demand_pipeline_builds.load(), warm.skipped_game.load(),
                on_demand_shader_restores.load());
    LOG_INFO(Render, "Preloaded {} pipelines in the background", warm.loaded);
    ReportPipelineBinaryCache();
    std::printf("Warm-up profile: reader wall %.3f s, entries %.3f thread-s, shader IO/meta %.3f thread-s, "
                "modules %.3f thread-s (%u); GPU pump %.3f s, max %.3f ms, gap max %.3f ms, "
                "batches %u; builds %.3f thread-s, build queue %.3f item-s\n",
                warm.reader_ns.load() / 1e9, warm.entry_ns.load() / 1e9,
                warm.shader_io_ns.load() / 1e9, warm.module_ns.load() / 1e9, warm.modules.load(),
                warm.pump_ns / 1e9, warm.pump_max_ns / 1e6, warm.pump_gap_max_ns / 1e6,
                warm.batches, warm.build_ns.load() / 1e9, warm.build_queue_ns.load() / 1e9);
    std::printf("Pipeline binary profile: keys %.3f thread-s, disk/decode/migration %.3f thread-s, "
                "binary handles %.3f thread-s, driver restore %.3f thread-s, "
                "driver compile %.3f thread-s\n",
                binary_key_ns.load() / 1e9, binary_load_ns.load() / 1e9,
                binary_handles_ns.load() / 1e9, binary_restore_ns.load() / 1e9,
                binary_compile_ns.load() / 1e9);
    extern std::atomic<u64> g_aln_pipeline_total_ns, g_aln_pipeline_driver_ns;
    extern std::atomic<u32> g_aln_pipelines_built;
    const u32 built = std::max(1u, g_aln_pipelines_built.load());
    std::printf("Pipeline build time: %u graphics pipelines, %.1f ms each (driver %.1f ms, the rest "
                "%.1f ms), %.1f s in all\n",
                built, g_aln_pipeline_total_ns / 1e6 / built, g_aln_pipeline_driver_ns / 1e6 / built,
                (g_aln_pipeline_total_ns - g_aln_pipeline_driver_ns) / 1e6 / built,
                g_aln_pipeline_total_ns / 1e9);
    // The idle threads stay parked (StopWarmUp).
    warm.finished = true;
    AlnOverlay::SetBackgroundLoading(0, 0);
    Storage::DataBase::Instance().FinishPreload();
    FlushFastStartMetadata();
}

void PipelineCache::PauseParallelWarmUp() {
    if (background && !background->finished) {
        EnableSerialBuilds("a game pipeline failed during the warm-up");
    }
    if (!build_gate.WaitForParallelBuilds(WarmupPauseLimit)) {
        LOG_WARNING(Render_Vulkan, "Pipeline warm-up: parallel builds still running, retrying anyway");
    }
}

void PipelineCache::StopWarmUp() {
    if (!background) {
        return;
    }
    background->stopping = true;
    background->pool->Drain();
    // ponytail: leaked with its parked threads (this runs at exit only): a thread that ended
    // while the game ran crashed in ntdll (RtlWakeAllConditionVariable). Join them once the
    // cause is known.
    background = nullptr;
    AlnOverlay::SetBackgroundLoading(0, 0);
}

void PipelineCache::Sync() {
    StopWarmUp();
    FinishCompilations();
    FlushFastStartMetadata();
    Storage::DataBase::Instance().Close();
}

} // namespace Vulkan

namespace Shader {

namespace {
constexpr size_t MaxWalkerCodeBytes = 1u << 20;
constexpr u32 MaxFlattenedUserDataDwords = 1u << 16;
} // namespace

void Info::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer info{ar};

    info.Write(this, sizeof(InfoPersistent));
    info.Write(flattened_ud_buf);
    srt_info.Serialize(ar);
}

bool Info::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader info{ar};

    info.Read(this, sizeof(Shader::InfoPersistent));
    info.Read(flattened_ud_buf);
    if (buffers.size() > buffers.capacity() || images.size() > images.capacity() ||
        samplers.size() > samplers.capacity() || fmasks.size() > fmasks.capacity() ||
        u32(sw_stage) >= MaxStageTypes) {
        throw Serialization::CorruptData{};
    }

    return srt_info.Deserialize(ar);
}

void Gcn::FetchShaderData::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer fetch{ar};
    ar.Grow(6 + attributes.size() * sizeof(VertexAttribute));

    fetch.Write(size);
    fetch.Write(vertex_offset_sgpr);
    fetch.Write(instance_offset_sgpr);
    fetch.Write(attributes);
}

bool Gcn::FetchShaderData::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader fetch{ar};

    fetch.Read(size);
    fetch.Read(vertex_offset_sgpr);
    fetch.Read(instance_offset_sgpr);
    fetch.Read(attributes);

    return true;
}

void PersistentSrtInfo::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer srt{ar};

    srt.Write(this, sizeof(*this));
    if (walker_func_size) {
        srt.Write(reinterpret_cast<void*>(walker_func), walker_func_size);
    }
}

bool PersistentSrtInfo::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader srt{ar};

    srt.Read(this, sizeof(*this));
    if (flattened_bufsize_dw > MaxFlattenedUserDataDwords || walker_func_size > MaxWalkerCodeBytes) {
        throw Serialization::CorruptData{};
    }

    if (walker_func_size) {
        walker_func = RegisterWalkerCode(srt.Borrow(walker_func_size), walker_func_size);
    }

    return true;
}

void StageSpecialization::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer spec{ar};

    spec.Write(start);
    spec.Write(runtime_info);

    spec.Write(bitset.to_string());

    if (fetch_shader_data) {
        spec.Write(sizeof(*fetch_shader_data));
        fetch_shader_data->Serialize(ar);
    } else {
        spec.Write(size_t{0});
    }

    spec.Write(vs_attribs);
    spec.Write(buffers);
    spec.Write(images);
    spec.Write(fmasks);
    spec.Write(samplers);
}

bool StageSpecialization::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader spec{ar};

    spec.Read(start);
    spec.Read(runtime_info);

    std::string bits{};
    spec.Read(bits);
    if (bits.size() != MaxStageResources || bits.find_first_not_of("01") != std::string::npos) {
        throw Serialization::CorruptData{};
    }
    bitset = std::bitset<MaxStageResources>(bits);

    u64 fetch_data_size{};
    spec.Read(fetch_data_size);

    if (fetch_data_size) {
        Gcn::FetchShaderData fetch_data;
        fetch_data.Deserialize(ar);
        fetch_shader_data = fetch_data;
    }

    spec.Read(vs_attribs);
    spec.Read(buffers);
    spec.Read(images);
    spec.Read(fmasks);
    spec.Read(samplers);

    return true;
}

} // namespace Shader
