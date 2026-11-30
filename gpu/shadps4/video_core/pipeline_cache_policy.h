// SPDX-License-Identifier: GPL-2.0-or-later
// aln: the Vulkan-independent rules of the persistent pipeline cache: blob integrity, cache
// identity, the warm-up mode and what a failed pipeline creation leads to.

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace PipelineCachePolicy {

struct PermutationSlot {
    std::size_t index;
    bool found;
};

/// Readers for the background warm-up: enough to overlap the per-blob file IO, while half the pool stays free to build.
inline std::uint32_t WarmupReaderCount(std::uint32_t threads, std::size_t entries) {
    if (entries < 128) {
        return 1;
    }
    return std::clamp(threads / 2, 1u, 4u);
}

/// Where `spec` sits in a program's `modules` (`spec_of(module)` reads each one's), else the slot
/// a new compile appends to. `restore(index)` may load that slot's stored permutation, which can
/// be another specialization: the new one then goes after it, never into the restored slot.
template <typename Modules, typename Spec, typename SpecOf, typename Restore>
PermutationSlot FindPermutation(const Modules& modules, std::size_t last_used, const Spec& spec,
                                SpecOf&& spec_of, bool may_restore, Restore&& restore) {
    const auto find = [&](bool try_last_used) -> std::optional<std::size_t> {
        if (try_last_used && last_used < modules.size() && spec_of(modules[last_used]) == spec) {
            return last_used;
        }
        for (std::size_t i = 0; i < modules.size(); ++i) {
            if (spec_of(modules[i]) == spec) {
                return i;
            }
        }
        return std::nullopt;
    };
    if (const auto index = find(true)) {
        return {*index, true};
    }
    if (may_restore && restore(modules.size())) {
        if (const auto index = find(false)) {
            return {*index, true};
        }
    }
    return {modules.size(), false};
}

/// Largest blob the cache writes or reads; bounds every allocation made from a stored size.
constexpr std::size_t MaxBlobBytes = 64u * 1024 * 1024;

inline std::uint64_t Fnv1a(std::span<const std::uint8_t> bytes,
                           std::uint64_t hash = 0xcbf29ce484222325ull) {
    for (const auto byte : bytes) {
        hash = (hash ^ byte) * 0x100000001b3ull;
    }
    return hash;
}

namespace Detail {
template <typename T>
void Append(std::vector<std::uint8_t>& bytes, const T& value) {
    static_assert(std::is_trivially_copyable_v<T>);
    const auto* p = reinterpret_cast<const std::uint8_t*>(&value);
    bytes.insert(bytes.end(), p, p + sizeof(value));
}
template <typename T>
T At(std::span<const std::uint8_t> bytes, std::size_t offset) {
    T value;
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}
} // namespace Detail

constexpr std::uint32_t SealMagic = 0x424e4c41; // "ALNB"
constexpr std::size_t SealSize = 16;

/// Appends magic, payload size and checksum: a truncated, zero-filled, partially overwritten or
/// unsealed (older) file never passes Unseal.
inline void Seal(std::vector<std::uint8_t>& bytes) {
    const auto size = std::uint32_t(bytes.size());
    const auto hash = Fnv1a(bytes);
    Detail::Append(bytes, SealMagic);
    Detail::Append(bytes, size);
    Detail::Append(bytes, hash);
}

/// Strips the seal; false (bytes untouched) when the blob is not intact.
inline bool Unseal(std::vector<std::uint8_t>& bytes) {
    if (bytes.size() < SealSize || bytes.size() - SealSize > MaxBlobBytes) {
        return false;
    }
    const std::size_t payload = bytes.size() - SealSize;
    const std::span<const std::uint8_t> all{bytes};
    if (Detail::At<std::uint32_t>(all, payload) != SealMagic ||
        Detail::At<std::uint32_t>(all, payload + 4) != payload ||
        Detail::At<std::uint64_t>(all, payload + 8) != Fnv1a(all.first(payload))) {
        return false;
    }
    bytes.resize(payload);
    return true;
}

/// Store name of a shader's SPIR-V. A nonzero translation revision gives a name that SPIR-V
/// cached before that translation change never had, so it cannot be preloaded.
inline std::string ShaderBinaryName(std::uint64_t pgm_hash, std::size_t perm_idx,
                                    std::uint32_t revision) {
    char name[64];
    if (revision) {
        std::snprintf(name, sizeof(name), "0x%016llx_%zu_r%u",
                      static_cast<unsigned long long>(pgm_hash), perm_idx, revision);
    } else {
        std::snprintf(name, sizeof(name), "0x%016llx_%zu",
                      static_cast<unsigned long long>(pgm_hash), perm_idx);
    }
    return name;
}

/// One store per game build: 1.00 and 1.06 of a title never share a folder.
inline std::string CacheFolderName(std::string_view serial, std::string_view version) {
    std::string name{serial};
    if (!version.empty()) {
        name += '-';
        name += version;
    }
    for (auto& c : name) {
        const bool plain = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                           (c >= 'a' && c <= 'z') || c == '-' || c == '_' || c == '.';
        if (!plain) {
            c = '_';
        }
    }
    return name;
}

inline std::uint64_t GameIdentity(std::string_view serial, std::string_view version) {
    const auto bytes = [](std::string_view text) {
        return std::span{reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
    };
    const std::uint8_t separator = 0;
    return Fnv1a(bytes(version), Fnv1a({&separator, 1}, Fnv1a(bytes(serial))));
}

/// The GPU and driver a pipeline failed on.
struct GpuIdentity {
    std::uint32_t vendor_id{};
    std::uint32_t device_id{};
    std::uint32_t driver_id{};
    std::uint32_t driver_version{};
    std::uint32_t api_version{};
    bool operator==(const GpuIdentity&) const = default;
};

/// What the shader and pipeline store is a function of besides the shader profile: the game
/// build and the three serialization layouts. The driver and the GPU are not in it: whatever in
/// them changes the translation is in the profile, and the rest does not touch SPIR-V.
struct StoreIdentity {
    std::uint64_t game{};
    std::uint32_t shader_binary_version{};
    std::uint32_t shader_meta_version{};
    std::uint32_t pipeline_key_version{};
    std::uint32_t profile_size{};
    bool operator==(const StoreIdentity&) const = default;
};

constexpr std::uint32_t StoreIdentityMagic = 0x49424c41; // "ALBI"
constexpr std::uint32_t WarmupPolicyMagic = 0x57424c41;  // "ALBW"
constexpr std::uint32_t RecordVersion = 1;

namespace Detail {
template <typename T>
std::vector<std::uint8_t> EncodeRecord(std::uint32_t magic, const T& value) {
    static_assert(std::has_unique_object_representations_v<T>);
    std::vector<std::uint8_t> bytes;
    Append(bytes, magic);
    Append(bytes, RecordVersion);
    Append(bytes, std::uint32_t(sizeof(T)));
    Append(bytes, value);
    return bytes;
}
template <typename T>
std::optional<T> DecodeRecord(std::uint32_t magic, std::span<const std::uint8_t> bytes) {
    if (bytes.size() != 12 + sizeof(T) || At<std::uint32_t>(bytes, 0) != magic ||
        At<std::uint32_t>(bytes, 4) != RecordVersion || At<std::uint32_t>(bytes, 8) != sizeof(T)) {
        return std::nullopt;
    }
    return At<T>(bytes, 12);
}
} // namespace Detail

inline std::vector<std::uint8_t> EncodeStoreIdentity(const StoreIdentity& identity) {
    return Detail::EncodeRecord(StoreIdentityMagic, identity);
}
inline std::optional<StoreIdentity> DecodeStoreIdentity(std::span<const std::uint8_t> bytes) {
    return Detail::DecodeRecord<StoreIdentity>(StoreIdentityMagic, bytes);
}

inline StoreIdentity CurrentStoreIdentity(std::string_view serial, std::string_view version,
                                          std::uint32_t shader_binary_version,
                                          std::uint32_t shader_meta_version,
                                          std::uint32_t pipeline_key_version,
                                          std::size_t profile_size) {
    return {
        .game = GameIdentity(serial, version),
        .shader_binary_version = shader_binary_version,
        .shader_meta_version = shader_meta_version,
        .pipeline_key_version = pipeline_key_version,
        .profile_size = std::uint32_t(profile_size),
    };
}

enum class StoreVerdict { Reuse, Missing, Corrupt, Incompatible };

inline StoreVerdict CheckStore(std::span<const std::uint8_t> stored, const StoreIdentity& current) {
    if (stored.empty()) {
        return StoreVerdict::Missing;
    }
    const auto identity = DecodeStoreIdentity(stored);
    if (!identity) {
        return StoreVerdict::Corrupt;
    }
    return *identity == current ? StoreVerdict::Reuse : StoreVerdict::Incompatible;
}

enum class StoreAction { Reuse, Create, Rebuild };

/// What to do with the store folder. A store that is not provably this build's and this GPU's
/// is cleared; an empty one is only filled.
constexpr StoreAction DecideStoreAction(StoreVerdict verdict, bool profile_present,
                                        bool profile_match, bool store_empty) {
    if (verdict == StoreVerdict::Reuse && profile_match) {
        return StoreAction::Reuse;
    }
    return verdict == StoreVerdict::Missing && !profile_present && store_empty
               ? StoreAction::Create
               : StoreAction::Rebuild;
}

inline std::string_view ToString(StoreVerdict verdict) {
    switch (verdict) {
    case StoreVerdict::Reuse:
        return "compatible";
    case StoreVerdict::Missing:
        return "no identity record";
    case StoreVerdict::Corrupt:
        return "corrupt identity record";
    case StoreVerdict::Incompatible:
        return "written by another game build or cache format";
    }
    return "unknown";
}

/// The store state at startup, as the crash trace reports it.
inline std::string CacheStateText(StoreAction action, StoreVerdict verdict) {
    switch (action) {
    case StoreAction::Reuse:
        return "warm (store reused)";
    case StoreAction::Create:
        return "cold (new store)";
    case StoreAction::Rebuild:
        break;
    }
    return std::string{"cold (rebuilt: "} +
           std::string{verdict != StoreVerdict::Reuse ? ToString(verdict) : "shader profile changed"} +
           ")";
}

/// Driver-dependent: recorded after a pipeline failed while the warm-up built in parallel.
struct WarmupPolicy {
    GpuIdentity gpu{};
    std::uint32_t serial_builds{};
};

inline std::vector<std::uint8_t> EncodeWarmupPolicy(const WarmupPolicy& policy) {
    return Detail::EncodeRecord(WarmupPolicyMagic, policy);
}
inline std::optional<WarmupPolicy> DecodeWarmupPolicy(std::span<const std::uint8_t> bytes) {
    return Detail::DecodeRecord<WarmupPolicy>(WarmupPolicyMagic, bytes);
}

enum class WarmupMode { Parallel, Serial };

/// Serial only on the exact GPU and driver that failed; a driver update gets parallel back.
inline WarmupMode ChooseWarmupMode(std::span<const std::uint8_t> stored, const GpuIdentity& gpu) {
    const auto policy = DecodeWarmupPolicy(stored);
    return policy && policy->serial_builds && policy->gpu == gpu ? WarmupMode::Serial
                                                                 : WarmupMode::Parallel;
}

/// Pipelines build in parallel until EnableSerial, then one at a time; the game's own builds go
/// ahead of the warm-up's.
class BuildGate {
public:
    enum class Kind { Warmup, Game };

private:
    struct Ticket {
        bool parallel;
        bool peers;
        std::uint64_t entries;
    };

public:
    class Slot {
    public:
        Slot(BuildGate& gate_, Kind kind) : gate{gate_}, ticket{gate_.Enter(kind)} {}
        ~Slot() {
            gate.Leave(ticket.parallel);
        }
        Slot(const Slot&) = delete;
        Slot& operator=(const Slot&) = delete;

        bool Parallel() const {
            return ticket.parallel;
        }
        /// Another build ran at the same time as this one.
        bool Overlapped() const {
            return ticket.parallel && (ticket.peers || gate.entries.load() != ticket.entries);
        }

    private:
        BuildGate& gate;
        const Ticket ticket;
    };

    /// True for the call that switched to serial builds.
    bool EnableSerial() {
        std::scoped_lock lock{mutex};
        return !std::exchange(serial, true);
    }
    bool Serial() const {
        std::scoped_lock lock{mutex};
        return serial;
    }
    /// False when builds still run in parallel after `limit`.
    bool WaitForParallelBuilds(std::chrono::milliseconds limit) {
        std::unique_lock lock{mutex};
        return cv.wait_for(lock, limit, [this] { return parallel == 0; });
    }

private:
    Ticket Enter(Kind kind) {
        std::unique_lock lock{mutex};
        if (!serial) {
            const bool peers = parallel > 0;
            ++parallel;
            return Ticket{true, peers, entries.fetch_add(1) + 1};
        }
        if (kind == Kind::Game) {
            ++games_waiting;
        }
        cv.wait(lock, [&] {
            return parallel == 0 && !serial_running && (kind == Kind::Game || games_waiting == 0);
        });
        if (kind == Kind::Game) {
            --games_waiting;
        }
        serial_running = true;
        return Ticket{false, false, entries.load()};
    }
    void Leave(bool was_parallel) {
        {
            std::scoped_lock lock{mutex};
            if (was_parallel) {
                --parallel;
            } else {
                serial_running = false;
            }
        }
        cv.notify_all();
    }

    mutable std::mutex mutex;
    std::condition_variable cv;
    std::atomic<std::uint64_t> entries{0};
    unsigned parallel{};
    unsigned games_waiting{};
    bool serial{};
    bool serial_running{};
};

/// The driver refused a pipeline even without the shared pipeline cache and binaries.
struct BuildFailed : std::runtime_error {
    using std::runtime_error::runtime_error;
};

enum class PipelineOrigin { Preload, Game };
enum class FailureAction { DropCachedEntry, RetryWithWarmUpPaused, Fatal };

/// After a creation already retried without the driver pipeline cache failed again. A preloaded
/// pipeline is only an optimisation; the game's own gets one more try with the warm-up paused.
constexpr FailureAction OnPipelineFailure(PipelineOrigin origin, bool game_retried) {
    if (origin == PipelineOrigin::Preload) {
        return FailureAction::DropCachedEntry;
    }
    return game_retried ? FailureAction::Fatal : FailureAction::RetryWithWarmUpPaused;
}

/// What a failed warm-up build leads to. The cached entry is dropped and left to the game; the
/// build mode turns serial only when the failed build was not alone.
struct WarmupFailure {
    bool drop_entry;
    bool record_serial;
};

constexpr WarmupFailure OnWarmupBuildFailure(bool build_overlapped) {
    return {true, build_overlapped};
}

/// Builds a pipeline the game asked for: one more try after `pause_warmup`, and `fatal` (which
/// does not return in the game) when that fails too. Builds hold a game slot of `gate`.
template <typename Make, typename Pause, typename Fatal>
auto BuildGamePipeline(BuildGate& gate, Make&& make, Pause&& pause_warmup, Fatal&& fatal) {
    for (bool retried = false;; retried = true) {
        try {
            const BuildGate::Slot slot{gate, BuildGate::Kind::Game};
            return make();
        } catch (const BuildFailed& error) {
            if (OnPipelineFailure(PipelineOrigin::Game, retried) == FailureAction::Fatal) {
                fatal(error);
                throw;
            }
            pause_warmup(error);
        }
    }
}

enum class PipelineStartup { Background, OnDemand };

/// ALN_PIPELINE_ON_DEMAND: any non-empty value but "0" skips the background warm-up.
inline bool PipelineOnDemandRequested(const char* env_value) {
    return env_value && *env_value && std::strcmp(env_value, "0") != 0;
}

/// `start_background` runs only when on-demand was not requested and returns whether it started.
template <typename StartBackground>
PipelineStartup ChoosePipelineStartup(const char* env_value, StartBackground&& start_background) {
    if (PipelineOnDemandRequested(env_value) || !start_background()) {
        return PipelineStartup::OnDemand;
    }
    return PipelineStartup::Background;
}

struct Digest128 {
    std::uint64_t lo{};
    std::uint64_t hi{};
    bool operator==(const Digest128&) const = default;
    [[nodiscard]] bool Valid() const noexcept {
        return lo != 0 || hi != 0;
    }
};

struct Digest128Hash {
    std::size_t operator()(const Digest128& d) const noexcept {
        const std::uint64_t mixed = d.lo ^ (d.hi + 0x9e3779b97f4a7c15ull + (d.lo << 6) + (d.lo >> 2));
        return static_cast<std::size_t>(mixed);
    }
};

class DigestBuilder {
public:
    void WriteBytes(std::span<const std::uint8_t> bytes) noexcept {
        lo = Fnv1a(bytes, lo);
        for (const auto byte : bytes) {
            hi = (hi ^ (std::uint64_t(byte) + 0x9eu)) * 0x100000001b3ull;
            hi ^= hi >> 27;
        }
        length += bytes.size();
    }

    template <typename T>
    void Write(const T& value) noexcept {
        static_assert(std::is_trivially_copyable_v<T>);
        WriteBytes({reinterpret_cast<const std::uint8_t*>(&value), sizeof(value)});
    }

    [[nodiscard]] Digest128 Finish() const noexcept {
        auto mix = [](std::uint64_t x) noexcept {
            x ^= x >> 30;
            x *= 0xbf58476d1ce4e5b9ull;
            x ^= x >> 27;
            x *= 0x94d049bb133111ebull;
            x ^= x >> 31;
            return x;
        };
        Digest128 out{mix(lo ^ length), mix(hi ^ (length * 0x9e3779b97f4a7c15ull))};
        if (!out.Valid()) {
            out.lo = 1;
        }
        return out;
    }

private:
    std::uint64_t lo = 0xcbf29ce484222325ull;
    std::uint64_t hi = 0x84222325cbf29ce4ull;
    std::uint64_t length = 0;
};

constexpr std::uint32_t BinaryIndexMagic = 0x58424c41; // "ALBX"
constexpr std::uint32_t BinaryIndexVersion = 1;
constexpr std::size_t MaxBinaryKeyBytes = 32;
constexpr std::size_t MaxBinaryIndexEntries = 65536;

struct BinaryIndexIdentity {
    StoreIdentity store{};
    GpuIdentity gpu{};
    std::uint32_t global_key_size{};
    std::uint64_t profile_hash{};
    std::array<std::uint8_t, MaxBinaryKeyBytes> global_key{};
    bool operator==(const BinaryIndexIdentity&) const = default;
};
static_assert(std::has_unique_object_representations_v<BinaryIndexIdentity>);

inline BinaryIndexIdentity MakeBinaryIndexIdentity(const StoreIdentity& store, const GpuIdentity& gpu,
                                                   std::uint64_t profile_hash,
                                                   std::span<const std::uint8_t> global_key) {
    BinaryIndexIdentity id{};
    id.store = store;
    id.gpu = gpu;
    id.profile_hash = profile_hash;
    if (global_key.size() <= MaxBinaryKeyBytes) {
        id.global_key_size = std::uint32_t(global_key.size());
        std::copy(global_key.begin(), global_key.end(), id.global_key.begin());
    }
    return id;
}

enum class IndexLoadStatus { Loaded, Missing, Corrupt, Incompatible };

inline std::string_view ToString(IndexLoadStatus status) {
    switch (status) {
    case IndexLoadStatus::Loaded:
        return "loaded";
    case IndexLoadStatus::Missing:
        return "missing";
    case IndexLoadStatus::Corrupt:
        return "corrupt";
    case IndexLoadStatus::Incompatible:
        return "incompatible";
    }
    return "unknown";
}

struct BinaryIndexEntry {
    Digest128 digest{};
    std::vector<std::uint8_t> key;
};

inline std::vector<std::uint8_t> EncodeBinaryIndex(const BinaryIndexIdentity& identity,
                                                   std::span<const BinaryIndexEntry> entries) {
    if (!identity.global_key_size || identity.global_key_size > MaxBinaryKeyBytes ||
        entries.size() > MaxBinaryIndexEntries) {
        return {};
    }
    std::vector<std::uint8_t> bytes;
    bytes.reserve(16 + sizeof(BinaryIndexIdentity) + entries.size() * 52 + 8);
    Detail::Append(bytes, BinaryIndexMagic);
    Detail::Append(bytes, BinaryIndexVersion);
    Detail::Append(bytes, std::uint32_t(sizeof(BinaryIndexIdentity)));
    Detail::Append(bytes, identity);
    std::uint32_t valid_count = 0;
    for (const auto& entry : entries) {
        if (entry.digest.Valid() && !entry.key.empty() && entry.key.size() <= MaxBinaryKeyBytes) {
            ++valid_count;
        }
    }
    Detail::Append(bytes, valid_count);
    for (const auto& entry : entries) {
        if (!entry.digest.Valid() || entry.key.empty() || entry.key.size() > MaxBinaryKeyBytes) {
            continue;
        }
        Detail::Append(bytes, entry.digest.lo);
        Detail::Append(bytes, entry.digest.hi);
        Detail::Append(bytes, std::uint32_t(entry.key.size()));
        bytes.insert(bytes.end(), entry.key.begin(), entry.key.end());
    }
    const std::uint64_t checksum = Fnv1a(bytes);
    Detail::Append(bytes, checksum);
    return bytes;
}

inline IndexLoadStatus DecodeBinaryIndex(std::span<const std::uint8_t> bytes,
                                         const BinaryIndexIdentity& expected,
                                         std::vector<BinaryIndexEntry>& out) {
    out.clear();
    if (bytes.empty()) {
        return IndexLoadStatus::Missing;
    }
    constexpr std::size_t HeaderSize = 12 + sizeof(BinaryIndexIdentity) + 4;
    if (bytes.size() < HeaderSize + 8 || bytes.size() > MaxBlobBytes) {
        return IndexLoadStatus::Corrupt;
    }
    const std::size_t payload_size = bytes.size() - 8;
    const auto payload = bytes.first(payload_size);
    if (Detail::At<std::uint64_t>(bytes, payload_size) != Fnv1a(payload)) {
        return IndexLoadStatus::Corrupt;
    }
    if (Detail::At<std::uint32_t>(payload, 0) != BinaryIndexMagic) {
        return IndexLoadStatus::Corrupt;
    }
    const auto version = Detail::At<std::uint32_t>(payload, 4);
    const auto id_size = Detail::At<std::uint32_t>(payload, 8);
    if (version != BinaryIndexVersion || id_size != sizeof(BinaryIndexIdentity)) {
        return IndexLoadStatus::Incompatible;
    }
    const auto stored_id = Detail::At<BinaryIndexIdentity>(payload, 12);
    if (stored_id != expected) {
        return IndexLoadStatus::Incompatible;
    }
    const auto count = Detail::At<std::uint32_t>(payload, 12 + sizeof(BinaryIndexIdentity));
    if (count > MaxBinaryIndexEntries) {
        return IndexLoadStatus::Corrupt;
    }
    std::size_t offset = HeaderSize;
    std::vector<BinaryIndexEntry> parsed;
    parsed.reserve(std::min<std::size_t>(count, (payload_size - offset) / 21));
    for (std::uint32_t i = 0; i < count; ++i) {
        if (payload_size - offset < 20) {
            return IndexLoadStatus::Corrupt;
        }
        Digest128 digest{Detail::At<std::uint64_t>(payload, offset),
                         Detail::At<std::uint64_t>(payload, offset + 8)};
        const auto key_size = Detail::At<std::uint32_t>(payload, offset + 16);
        offset += 20;
        if (!digest.Valid() || !key_size || key_size > MaxBinaryKeyBytes ||
            key_size > payload_size - offset) {
            return IndexLoadStatus::Corrupt;
        }
        std::vector<std::uint8_t> key(payload.begin() + std::ptrdiff_t(offset),
                                      payload.begin() + std::ptrdiff_t(offset + key_size));
        offset += key_size;
        parsed.push_back({digest, std::move(key)});
    }
    if (offset != payload_size) {
        return IndexLoadStatus::Corrupt;
    }
    out = std::move(parsed);
    return IndexLoadStatus::Loaded;
}

class BinaryKeyIndex {
public:
    IndexLoadStatus Load(std::span<const std::uint8_t> bytes, const BinaryIndexIdentity& id) {
        std::unique_lock lock{mutex};
        identity = id;
        enabled = id.global_key_size != 0 && id.global_key_size <= MaxBinaryKeyBytes;
        entries.clear();
        dirty = false;
        if (!enabled) {
            return IndexLoadStatus::Incompatible;
        }
        std::vector<BinaryIndexEntry> parsed;
        const auto status = DecodeBinaryIndex(bytes, id, parsed);
        if (status == IndexLoadStatus::Loaded) {
            entries.reserve(parsed.size());
            for (auto& entry : parsed) {
                entries.insert_or_assign(entry.digest, std::move(entry.key));
            }
        }
        return status;
    }

    void Reset(const BinaryIndexIdentity& id) {
        std::unique_lock lock{mutex};
        identity = id;
        enabled = id.global_key_size != 0 && id.global_key_size <= MaxBinaryKeyBytes;
        entries.clear();
        dirty = false;
    }

    [[nodiscard]] std::optional<std::vector<std::uint8_t>> Find(const Digest128& digest) const {
        if (!digest.Valid()) {
            return std::nullopt;
        }
        std::shared_lock lock{mutex};
        if (!enabled) {
            return std::nullopt;
        }
        const auto it = entries.find(digest);
        if (it == entries.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    void Put(const Digest128& digest, std::span<const std::uint8_t> key) {
        if (!digest.Valid() || key.empty() || key.size() > MaxBinaryKeyBytes) {
            return;
        }
        std::unique_lock lock{mutex};
        if (!enabled || entries.size() >= MaxBinaryIndexEntries) {
            return;
        }
        const auto it = entries.find(digest);
        if (it != entries.end() && it->second.size() == key.size() &&
            std::equal(key.begin(), key.end(), it->second.begin())) {
            return;
        }
        entries.insert_or_assign(digest, std::vector<std::uint8_t>(key.begin(), key.end()));
        dirty = true;
    }

    bool Erase(const Digest128& digest) {
        if (!digest.Valid()) {
            return false;
        }
        std::unique_lock lock{mutex};
        if (entries.erase(digest) == 0) {
            return false;
        }
        dirty = true;
        return true;
    }

    std::optional<std::vector<std::uint8_t>> TakeDirtySnapshot() {
        std::unique_lock lock{mutex};
        if (!enabled || !dirty) {
            return std::nullopt;
        }
        std::vector<BinaryIndexEntry> flat;
        flat.reserve(entries.size());
        for (const auto& [digest, key] : entries) {
            flat.push_back({digest, key});
        }
        auto bytes = EncodeBinaryIndex(identity, flat);
        if (bytes.empty()) {
            return std::nullopt;
        }
        dirty = false;
        return bytes;
    }

    [[nodiscard]] std::size_t Size() const {
        std::shared_lock lock{mutex};
        return entries.size();
    }

    [[nodiscard]] bool Dirty() const {
        std::shared_lock lock{mutex};
        return dirty;
    }

private:
    mutable std::shared_mutex mutex;
    BinaryIndexIdentity identity{};
    bool enabled = false;
    bool dirty = false;
    std::unordered_map<Digest128, std::vector<std::uint8_t>, Digest128Hash> entries;
};

constexpr std::uint32_t StartupOrderMagic = 0x4f424c41; // "ALBO"
constexpr std::uint32_t StartupOrderVersion = 1;
constexpr std::size_t MaxStartupOrderEntries = 128;
constexpr std::size_t MaxStartupBlobNameBytes = 64;

inline std::vector<std::uint8_t> EncodeStartupOrder(const StoreIdentity& identity,
                                                    std::span<const std::string> names) {
    std::vector<std::string_view> accepted;
    std::unordered_set<std::string_view> seen;
    accepted.reserve(std::min(names.size(), MaxStartupOrderEntries));
    for (const auto& name : names) {
        if (accepted.size() >= MaxStartupOrderEntries) {
            break;
        }
        if (name.empty() || name.size() > MaxStartupBlobNameBytes || !seen.insert(name).second) {
            continue;
        }
        accepted.push_back(name);
    }
    std::vector<std::uint8_t> bytes;
    bytes.reserve(16 + sizeof(StoreIdentity) + accepted.size() * 24 + 8);
    Detail::Append(bytes, StartupOrderMagic);
    Detail::Append(bytes, StartupOrderVersion);
    Detail::Append(bytes, std::uint32_t(sizeof(StoreIdentity)));
    Detail::Append(bytes, identity);
    Detail::Append(bytes, std::uint32_t(accepted.size()));
    for (const auto name : accepted) {
        Detail::Append(bytes, std::uint32_t(name.size()));
        bytes.insert(bytes.end(), name.begin(), name.end());
    }
    const std::uint64_t checksum = Fnv1a(bytes);
    Detail::Append(bytes, checksum);
    return bytes;
}

inline IndexLoadStatus DecodeStartupOrder(std::span<const std::uint8_t> bytes,
                                          const StoreIdentity& expected,
                                          std::vector<std::string>& out) {
    out.clear();
    if (bytes.empty()) {
        return IndexLoadStatus::Missing;
    }
    constexpr std::size_t HeaderSize = 12 + sizeof(StoreIdentity) + 4;
    if (bytes.size() < HeaderSize + 8 || bytes.size() > MaxBlobBytes) {
        return IndexLoadStatus::Corrupt;
    }
    const std::size_t payload_size = bytes.size() - 8;
    const auto payload = bytes.first(payload_size);
    if (Detail::At<std::uint64_t>(bytes, payload_size) != Fnv1a(payload)) {
        return IndexLoadStatus::Corrupt;
    }
    if (Detail::At<std::uint32_t>(payload, 0) != StartupOrderMagic) {
        return IndexLoadStatus::Corrupt;
    }
    const auto version = Detail::At<std::uint32_t>(payload, 4);
    const auto id_size = Detail::At<std::uint32_t>(payload, 8);
    if (version != StartupOrderVersion || id_size != sizeof(StoreIdentity)) {
        return IndexLoadStatus::Incompatible;
    }
    if (Detail::At<StoreIdentity>(payload, 12) != expected) {
        return IndexLoadStatus::Incompatible;
    }
    const auto count = Detail::At<std::uint32_t>(payload, 12 + sizeof(StoreIdentity));
    if (count > MaxStartupOrderEntries) {
        return IndexLoadStatus::Corrupt;
    }
    std::size_t offset = HeaderSize;
    std::vector<std::string> parsed;
    parsed.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        if (payload_size - offset < 4) {
            return IndexLoadStatus::Corrupt;
        }
        const auto len = Detail::At<std::uint32_t>(payload, offset);
        offset += 4;
        if (!len || len > MaxStartupBlobNameBytes || len > payload_size - offset) {
            return IndexLoadStatus::Corrupt;
        }
        parsed.emplace_back(reinterpret_cast<const char*>(payload.data() + offset), len);
        offset += len;
    }
    if (offset != payload_size) {
        return IndexLoadStatus::Corrupt;
    }
    out = std::move(parsed);
    return IndexLoadStatus::Loaded;
}

struct OrderedWarmup {
    std::vector<std::string> names;
    std::size_t priority_count{};
};

inline OrderedWarmup OrderWarmupEntries(std::span<const std::string> disk_blobs,
                                        std::span<const std::string> startup_order) {
    OrderedWarmup result;
    result.names.reserve(disk_blobs.size());
    std::unordered_set<std::string_view> available;
    available.reserve(disk_blobs.size());
    for (const auto& name : disk_blobs) {
        available.insert(name);
    }
    std::unordered_set<std::string_view> emitted;
    emitted.reserve(disk_blobs.size());
    for (const auto& name : startup_order) {
        if (available.contains(name) && emitted.insert(name).second) {
            result.names.push_back(name);
        }
    }
    result.priority_count = result.names.size();
    for (const auto& name : disk_blobs) {
        if (emitted.insert(name).second) {
            result.names.push_back(name);
        }
    }
    return result;
}

class StartupOrderRecorder {
public:
    explicit StartupOrderRecorder(std::size_t limit_ = MaxStartupOrderEntries)
        : limit{std::min(limit_, MaxStartupOrderEntries)} {}

    void SetBaseline(std::vector<std::string> baseline_) {
        baseline = std::move(baseline_);
        recorded.clear();
        seen.clear();
        saved = false;
    }

    bool Record(std::string_view name) {
        if (recorded.size() >= limit || name.empty() || name.size() > MaxStartupBlobNameBytes) {
            return false;
        }
        std::string copy{name};
        if (!seen.insert(copy).second) {
            return false;
        }
        recorded.push_back(std::move(copy));
        saved = false;
        return true;
    }

    [[nodiscard]] bool Full() const noexcept {
        return recorded.size() >= limit;
    }

    [[nodiscard]] bool Dirty() const noexcept {
        return !saved && !recorded.empty() && recorded != baseline;
    }

    std::optional<std::vector<std::uint8_t>> TakeSnapshot(const StoreIdentity& identity) {
        if (!Dirty()) {
            return std::nullopt;
        }
        saved = true;
        baseline = recorded;
        return EncodeStartupOrder(identity, recorded);
    }

    [[nodiscard]] const std::vector<std::string>& Recorded() const noexcept {
        return recorded;
    }

private:
    std::size_t limit;
    std::vector<std::string> baseline;
    std::vector<std::string> recorded;
    std::unordered_set<std::string> seen;
    bool saved = false;
};

} // namespace PipelineCachePolicy
