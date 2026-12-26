// The game's particle effects frame by frame: its CPU keeps the buffers of an effect only while the thread group count its
// compute shader left is not 0, and the port records the draws that read them later, on another thread, from GPU memory or
// from a copy of guest memory. The console is the same frames on one memory with nothing in between.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <compare>
#include <deque>
#include <functional>
#include <iterator>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "common/types.h"
#include "video_core/buffer_cache/dispatch_args_mirror.h"
#include "video_core/renderer_vulkan/pending_gpu_writes.h"

namespace Effects {

constexpr VAddr MemoryBase = 0x10000;
constexpr u64 PageBytes = 4096;
constexpr u64 PageWords = PageBytes / sizeof(u32);
constexpr u64 DownloadBytes = 512 * 1024; // what comes back when the CPU writes a page the GPU owns
constexpr u64 RingBytes = 16 * 1024;      // the largest buffer the command thread copies from guest memory
constexpr u64 SmallBlock = 1024;          // blocks up to this size share pages, as in the game's heap
constexpr u64 SmallBlocksBytes = 64 * 1024;
constexpr u32 ArgsWords = 12;
constexpr u32 CpuRecordWords = 2;
constexpr u32 FramesKept = 4;
constexpr u32 FramesUntilFreed = 5;

enum class Fed { Cpu, Tracked, Gpu };

struct Emission {
    u32 child;
    u32 count;
    bool every_frame;
};

struct Effect {
    const char* name;
    Fed fed;
    u32 capacity;
    u32 threads; // records per thread group
    u32 record_bytes = 0;
    u32 render_bytes = 0;
    float lifetime = 0.0f; // of its particles; 0: no age
    bool one_frame = false;
    s32 parent = -1; // particles end with this effect's record of the same id
    std::vector<Emission> emits = {};
};

struct CpuRecord {
    u32 id;
    bool fresh;
};

struct Scene {
    std::vector<Effect> effects;
    std::function<std::vector<CpuRecord>(u32 effect, u32 frame)> records;
    u32 frames;
    float dt = 1.0f / 30.0f;
    u32 latency = 3; // submissions until a copy the GPU makes is in guest memory
    u32 delay = 1;   // frames the GPU runs behind the CPU
    u32 submits = 1; // per frame
    u32 lag = 3;     // packets the recording thread takes at once
    u32 seed = 1;
    u64 first_position = 0;
    std::vector<u32> checkpoints = {}; // frames to report the state at
};

struct Drawn {
    u32 effect;
    u32 id;
    u32 born;
    u32 age;

    auto operator<=>(const Drawn&) const = default;
};

template <typename Mirror, typename Writes>
class World {
public:
    World(const Scene& scene_, bool console_)
        : scene{scene_}, console{console_}, random{scene_.seed}, reached{scene_.first_position},
          states(scene_.effects.size()), counters(scene_.effects.size()), cpu_records(scene_.effects.size()) {
        Grow();
        for (size_t i = 0; i < scene.effects.size(); ++i) {
            if (scene.effects[i].fed != Fed::Gpu) {
                for (VAddr& list : cpu_records[i]) {
                    list = Allocate(u64{scene.effects[i].capacity} * CpuRecordWords * sizeof(u32));
                }
            }
        }
    }

    /// Runs a frame and returns what it draws, sorted.
    std::vector<Drawn> Frame() {
        frames.push_back(RunManager());
        drawn.clear();
        if (frame >= scene.delay) {
            for (Packet& packet : frames.front()) {
                if (packet.kind == Kind::Submit) {
                    EndSubmission();
                } else {
                    Issue(std::move(packet));
                }
            }
            frames.pop_front();
            EndSubmission();
        }
        ++frame;
        std::ranges::sort(drawn);
        return drawn;
    }

    [[nodiscard]] u32 EffectsKept() const {
        return u32(std::ranges::count_if(states, [](const State& state) { return state.made; }));
    }

    [[nodiscard]] u64 MemoryBytes() const {
        return top - MemoryBase;
    }

    /// Where the next buffers of each size go.
    [[nodiscard]] const std::map<u64, std::vector<VAddr>>& FreeBuffers() const {
        return freed;
    }

    u64 args_copies{};
    u64 ring_copies{};
    u64 downloads{};

private:
    enum class Kind { Reset, Update, ListEnd, Draw, Submit };

    struct Buffers {
        VAddr pools[2]{};
        VAddr render{};
        VAddr args{};
    };

    struct State {
        u32 active{};
        u32 countdown{};
        bool made{};
        bool had_records{};
        Buffers buffers;
    };

    struct Packet {
        Kind kind{};
        u32 effect{};
        u32 frame{};
        VAddr old_pool{};
        VAddr new_pool{};
        VAddr render{};
        VAddr args{};
        VAddr records{};
        u32 record_count{};
        VAddr parents{};
        u32 parent_count{};
        std::vector<VAddr> children{}; // the lists its emissions go to
        std::map<VAddr, std::vector<u32>> ring{};
    };

    struct Range {
        VAddr address;
        u64 size;
    };

    struct Counters {
        u32 records{};
        u32 render{};
    };

    struct Flight {
        u64 lands;
        typename Mirror::Batch batch;
        std::vector<std::vector<u32>> values;
    };

    u32 Random() {
        random = random * 1664525u + 1013904223u;
        return random >> 16;
    }

    std::vector<u32>& Gpu() {
        return console ? guest : gpu;
    }

    static size_t Word(VAddr address) {
        return size_t(address - MemoryBase) / sizeof(u32);
    }

    static size_t Page(VAddr address) {
        return size_t(address - MemoryBase) / PageBytes;
    }

    VAddr Allocate(u64 size) {
        auto& unused = freed[size];
        if (!unused.empty()) {
            const VAddr address = unused.back();
            unused.pop_back();
            return address;
        }
        if (size <= SmallBlock) {
            const VAddr address = small_top;
            small_top += (size + 255) & ~u64{255};
            return address;
        }
        const VAddr address = top;
        top += (size + PageBytes - 1) & ~(PageBytes - 1);
        Grow();
        return address;
    }

    void Grow() {
        const size_t pages = Page(top - 1) + 1;
        guest.resize(pages * PageWords);
        if (!console) {
            gpu.resize(pages * PageWords);
        }
        gpu_owned.resize(pages);
        cpu_dirty.resize(pages);
    }

    void Free(VAddr address, u64 size) {
        freed[size].push_back(address);
    }

    bool GpuOwns(VAddr address, u64 size) const {
        for (size_t page = Page(address); page <= Page(address + size - 1); ++page) {
            if (gpu_owned[page]) {
                return true;
            }
        }
        return false;
    }

    // The write faults on a page the GPU owns: everything recorded so far runs and the pages around it come back.
    void CpuWrite(VAddr address, const std::vector<u32>& words) {
        const u64 size = words.size() * sizeof(u32);
        if (!console) {
            if (GpuOwns(address, size)) {
                Download(address);
            }
            for (size_t page = Page(address); page <= Page(address + size - 1); ++page) {
                cpu_dirty[page] = true;
            }
        }
        std::ranges::copy(words, guest.begin() + Word(address));
    }

    void Download(VAddr address) {
        ++downloads;
        RunAllPackets();
        const VAddr begin = std::max(address & ~(DownloadBytes - 1), MemoryBase);
        const VAddr end = (address & ~(DownloadBytes - 1)) + DownloadBytes;
        for (size_t page = Page(begin); page < std::min(Page(end), gpu_owned.size()); ++page) {
            if (gpu_owned[page]) {
                mirror.Cancel(MemoryBase + page * PageBytes, PageBytes);
                const auto from = gpu.begin() + page * PageWords;
                std::copy(from, from + PageWords, guest.begin() + page * PageWords);
                gpu_owned[page] = false;
            }
        }
    }

    // A buffer the GPU uses next: pages the CPU wrote are uploaded first, and written ones become the GPU's.
    void Obtain(const Range& range, bool written) {
        if (console) {
            return;
        }
        for (size_t page = Page(range.address); page <= Page(range.address + range.size - 1); ++page) {
            if (cpu_dirty[page]) {
                const auto from = guest.begin() + page * PageWords;
                std::copy(from, from + PageWords, gpu.begin() + page * PageWords);
                cpu_dirty[page] = false;
            }
            gpu_owned[page] = gpu_owned[page] || written;
        }
        if (written) {
            mirror.NoteWrite(range.address, range.size);
        }
    }

    void Activate(u32 index) {
        const Effect& effect = scene.effects[index];
        State& state = states[index];
        if (!state.made) {
            state.made = true;
            state.buffers = {};
            if (effect.fed == Fed::Gpu) {
                for (VAddr& pool : state.buffers.pools) {
                    pool = Allocate(PoolBytes(effect));
                }
            }
            if (effect.render_bytes != 0) {
                state.buffers.render = Allocate(RenderBytes(effect));
            }
            state.buffers.args = Allocate(ArgsWords * sizeof(u32));
            CpuWrite(state.buffers.args, {0, 1, 1, 0, 4, 0, 0, 0, 0, 0, 0, 0});
        }
        state.active = FramesKept;
        state.countdown = 0;
    }

    void Release(u32 index) {
        const Effect& effect = scene.effects[index];
        State& state = states[index];
        for (const VAddr pool : state.buffers.pools) {
            if (pool != 0) {
                Free(pool, PoolBytes(effect));
            }
        }
        if (state.buffers.render != 0) {
            Free(state.buffers.render, RenderBytes(effect));
        }
        Free(state.buffers.args, ArgsWords * sizeof(u32));
        state.made = false;
    }

    // The game's side of a frame.
    std::vector<Packet> RunManager() {
        for (u32 i = 0; i < states.size(); ++i) {
            State& state = states[i];
            if (!state.made) {
                continue;
            }
            if (state.active > 0) {
                if (--state.active == 0) {
                    state.countdown = FramesUntilFreed;
                }
            } else if (--state.countdown == 0) {
                Release(i);
            }
        }
        std::vector<u32> record_counts(states.size());
        for (u32 i = 0; i < states.size(); ++i) {
            const Effect& effect = scene.effects[i];
            State& state = states[i];
            if (effect.fed != Fed::Gpu) {
                const std::vector<CpuRecord> records = scene.records(i, frame);
                if (!records.empty() || (effect.fed == Fed::Tracked && state.had_records)) {
                    Activate(i);
                }
                state.had_records = !records.empty();
                record_counts[i] = u32(records.size());
                std::vector<u32> words;
                for (const CpuRecord& record : records) {
                    words.push_back(record.id);
                    words.push_back(record.fresh ? 1 : 0);
                }
                if (!words.empty()) {
                    CpuWrite(cpu_records[i][frame % 3], words);
                }
            } else if (state.active > 0 && guest[Word(state.buffers.args)] * effect.threads > 0) {
                Activate(i);
            }
            if (state.active > 0) {
                for (const Emission& emission : effect.emits) {
                    Activate(emission.child);
                }
            }
        }

        std::vector<Packet> packets{Packet{.kind = Kind::Reset}};
        std::vector<Packet> ends;
        std::vector<Packet> draws;
        for (u32 i = 0; i < states.size(); ++i) {
            if (states[i].active == 0) {
                continue;
            }
            const Effect& effect = scene.effects[i];
            const Buffers& buffers = states[i].buffers;
            Packet packet{.kind = Kind::Update,
                          .effect = i,
                          .frame = frame,
                          .old_pool = buffers.pools[1 - frame % 2],
                          .new_pool = buffers.pools[frame % 2],
                          .render = buffers.render,
                          .args = buffers.args};
            ends.push_back(packet);
            ends.back().kind = Kind::ListEnd;
            if (effect.render_bytes != 0) {
                draws.push_back(packet);
                draws.back().kind = Kind::Draw;
            }
            if (effect.fed != Fed::Gpu) {
                packet.records = cpu_records[i][frame % 3];
                packet.record_count = record_counts[i];
            }
            if (effect.parent >= 0) {
                packet.parents = cpu_records[effect.parent][frame % 3];
                packet.parent_count = record_counts[effect.parent];
            }
            for (const Emission& emission : effect.emits) {
                packet.children.push_back(states[emission.child].buffers.pools[frame % 2]);
            }
            packets.push_back(std::move(packet));
        }
        if (scene.submits > 1) {
            packets.push_back(Packet{.kind = Kind::Submit});
        }
        std::ranges::move(ends, std::back_inserter(packets));
        std::ranges::move(draws, std::back_inserter(packets));
        return packets;
    }

    static u64 PoolBytes(const Effect& effect) {
        return u64{effect.capacity} * effect.record_bytes;
    }

    static u64 RenderBytes(const Effect& effect) {
        return u64{effect.capacity} * effect.render_bytes;
    }

    static u64 CpuBytes(const Effect& effect) {
        return u64{effect.capacity} * CpuRecordWords * sizeof(u32);
    }

    void Access(const Packet& packet, std::vector<Range>& reads, std::vector<Range>& writes) const {
        const Effect& effect = scene.effects[packet.effect];
        if (packet.kind == Kind::Update) {
            if (effect.fed == Fed::Gpu) {
                reads.push_back({packet.old_pool, PoolBytes(effect)});
                writes.push_back({packet.new_pool, PoolBytes(effect)});
            } else {
                reads.push_back({packet.records, CpuBytes(effect)});
            }
            if (effect.render_bytes != 0) {
                writes.push_back({packet.render, RenderBytes(effect)});
            }
            for (size_t i = 0; i < effect.emits.size(); ++i) {
                writes.push_back({packet.children[i], PoolBytes(scene.effects[effect.emits[i].child])});
            }
            if (effect.parent >= 0) {
                reads.push_back({packet.parents, CpuBytes(scene.effects[effect.parent])});
            }
        } else if (packet.kind == Kind::ListEnd) {
            if (effect.fed == Fed::Gpu) {
                writes.push_back({packet.new_pool, PoolBytes(effect)});
            }
            writes.push_back({packet.args, ArgsWords * sizeof(u32)});
        } else if (packet.kind == Kind::Draw) {
            reads.push_back({packet.render, RenderBytes(effect)});
        }
    }

    // The recording thread runs at its own pace, also between two looks of the command thread, and takes longer over some
    // packets.
    void Advance() {
        if (busy > 0) {
            --busy;
            return;
        }
        for (u32 left = scene.lag; left > 0 && !queue.empty(); --left) {
            RunNextPacket();
            const u32 roll = Random();
            if (roll % 4 == 0) {
                busy = (roll >> 2) % 24;
                return;
            }
        }
    }

    void RunNextPacket() {
        Run(queue.front());
        queue.pop_front();
        ++reached;
    }

    void RunAllPackets() {
        while (!queue.empty()) {
            RunNextPacket();
        }
    }

    // The command thread's side of a dispatch or draw.
    void Issue(Packet packet) {
        if (console) {
            Run(packet);
            return;
        }
        Advance();
        std::vector<Range> reads;
        std::vector<Range> written;
        Access(packet, reads, written);
        const auto has_run = [this](u64 position) {
            Advance();
            return reached >= position;
        };
        const auto gpu_modified = [this](VAddr address, u64 size) {
            Advance();
            return GpuOwns(address, size);
        };
        writes.BeginPacket();
        for (const Range& range : written) {
            writes.Note(range.address, range.size, reached + queue.size());
        }
        for (const Range& range : reads) {
            if (range.size <= RingBytes &&
                writes.GuestMemoryIsCurrent(range.address, range.size, has_run, gpu_modified)) {
                const auto from = guest.begin() + Word(range.address);
                packet.ring[range.address].assign(from, from + range.size / sizeof(u32));
                ++ring_copies;
            }
        }
        queue.push_back(std::move(packet));
        writes.EndPacket(reached + queue.size());
    }

    void EndSubmission() {
        if (console) {
            return;
        }
        RunAllPackets();
        std::vector<std::vector<u32>> values;
        const auto batch = mirror.EndSubmission([&](VAddr address) {
            if (!GpuOwns(address, Mirror::ArgsBytes)) {
                return false;
            }
            const auto from = gpu.begin() + Word(address);
            values.emplace_back(from, from + Mirror::ArgsBytes / sizeof(u32));
            return true;
        });
        ++submission;
        if (batch) {
            args_copies += batch->size();
            flying.push_back({submission + scene.latency, batch, std::move(values)});
        }
        while (!flying.empty() && flying.front().lands <= submission) {
            mirror.Complete(flying.front().batch, [&](size_t index, VAddr address) {
                std::ranges::copy(flying.front().values[index], guest.begin() + Word(address));
            });
            flying.pop_front();
        }
    }

    u32 Load(const Packet& packet, VAddr address, u32 word) {
        const auto copy = packet.ring.find(address);
        return copy == packet.ring.end() ? Gpu()[Word(address) + word] : copy->second[word];
    }

    void Store(VAddr address, u32 word, u32 value) {
        Gpu()[Word(address) + word] = value;
    }

    // What the GPU does for a packet.
    void Run(const Packet& packet) {
        if (packet.kind == Kind::Reset) {
            std::ranges::fill(counters, Counters{});
            return;
        }
        std::vector<Range> reads;
        std::vector<Range> written;
        Access(packet, reads, written);
        for (const Range& range : reads) {
            if (!packet.ring.contains(range.address)) {
                Obtain(range, false);
            }
        }
        for (const Range& range : written) {
            Obtain(range, true);
        }
        switch (packet.kind) {
        case Kind::Update:
            Update(packet);
            break;
        case Kind::ListEnd:
            EndList(packet);
            break;
        default:
            Draw(packet);
            break;
        }
    }

    // Record words: id, frame it was born, life, lifetime, alive.
    void Append(VAddr pool, const Effect& effect, u32& counter, const std::array<u32, 5>& record) {
        const u32 slot = counter++;
        if (slot < effect.capacity) {
            for (u32 i = 0; i < record.size(); ++i) {
                Store(pool, slot * (effect.record_bytes / 4) + i, record[i]);
            }
        }
    }

    void Update(const Packet& packet) {
        const Effect& effect = scene.effects[packet.effect];
        const bool gpu_fed = effect.fed == Fed::Gpu;
        u32 total = packet.record_count;
        if (gpu_fed) {
            if (!console) {
                mirror.NoteDispatch(packet.args);
            }
            Obtain({packet.args, ArgsWords * sizeof(u32)}, false);
            total = std::min(Gpu()[Word(packet.args)] * effect.threads, effect.capacity);
        }
        for (u32 i = 0; i < total; ++i) {
            u32 id;
            u32 born = packet.frame;
            u32 life = 0;
            bool emits_new = true;
            if (gpu_fed) {
                const u32 first = i * (effect.record_bytes / 4);
                if (Load(packet, packet.old_pool, first + 4) == 0) {
                    continue;
                }
                id = Load(packet, packet.old_pool, first);
                born = Load(packet, packet.old_pool, first + 1);
                const u32 lifetime = Load(packet, packet.old_pool, first + 3);
                if (effect.parent >= 0 && !HasParent(packet, id)) {
                    continue;
                }
                const float age = std::bit_cast<float>(Load(packet, packet.old_pool, first + 2)) + scene.dt;
                if (effect.lifetime > 0.0f && age > std::bit_cast<float>(lifetime)) {
                    continue;
                }
                life = std::bit_cast<u32>(age);
                if (!effect.one_frame) {
                    Append(packet.new_pool, effect, counters[packet.effect].records, {id, born, life, lifetime, 1});
                }
            } else {
                id = Load(packet, packet.records, i * CpuRecordWords);
                emits_new = Load(packet, packet.records, i * CpuRecordWords + 1) != 0;
            }
            if (effect.render_bytes != 0) {
                const u32 slot = counters[packet.effect].render++;
                if (slot < effect.capacity) {
                    const u32 first = slot * (effect.render_bytes / 4);
                    Store(packet.render, first, id);
                    Store(packet.render, first + 1, born);
                    Store(packet.render, first + 2, life);
                }
            }
            for (size_t k = 0; k < effect.emits.size(); ++k) {
                const Emission& emission = effect.emits[k];
                if (!emission.every_frame && !emits_new) {
                    continue;
                }
                const Effect& child = scene.effects[emission.child];
                for (u32 n = 0; n < emission.count; ++n) {
                    Append(packet.children[k], child, counters[emission.child].records,
                           {child.parent >= 0 ? id : id * 1024 + n, packet.frame, 0,
                            std::bit_cast<u32>(child.lifetime), 1});
                }
            }
        }
    }

    bool HasParent(const Packet& packet, u32 id) {
        for (u32 i = 0; i < packet.parent_count; ++i) {
            if (Load(packet, packet.parents, i * CpuRecordWords) == id) {
                return true;
            }
        }
        return false;
    }

    // Ends the list with dead records up to a whole thread group and leaves the next dispatch and the draw.
    void EndList(const Packet& packet) {
        const Effect& effect = scene.effects[packet.effect];
        Counters& counter = counters[packet.effect];
        u32 groups = 0;
        if (effect.fed == Fed::Gpu) {
            for (u32 i = 1; i < effect.threads; ++i) {
                Append(packet.new_pool, effect, counter.records, {});
            }
            groups = std::min(effect.capacity, counter.records) / effect.threads;
        }
        const u32 instances = std::min(effect.capacity, counter.render);
        const u32 args[] = {groups, 1, 1, 0, 4, instances};
        for (u32 i = 0; i < std::size(args); ++i) {
            Store(packet.args, i, args[i]);
        }
    }

    void Draw(const Packet& packet) {
        const Effect& effect = scene.effects[packet.effect];
        Obtain({packet.args, ArgsWords * sizeof(u32)}, false);
        const u32 instances = std::min(Gpu()[Word(packet.args) + 5], effect.capacity);
        for (u32 i = 0; i < instances; ++i) {
            const u32 first = i * (effect.render_bytes / 4);
            drawn.push_back({packet.effect, Load(packet, packet.render, first), Load(packet, packet.render, first + 1),
                             Load(packet, packet.render, first + 2)});
        }
    }

    const Scene& scene;
    const bool console;
    u32 random;
    u32 busy{};
    u32 frame{};
    u64 submission{};
    u64 reached; // packets the recording thread has run
    Mirror mirror;
    Writes writes;
    std::vector<u32> guest;
    std::vector<u32> gpu;
    std::vector<bool> gpu_owned;
    std::vector<bool> cpu_dirty;
    std::map<u64, std::vector<VAddr>> freed;
    VAddr small_top = MemoryBase;
    VAddr top = MemoryBase + SmallBlocksBytes;
    std::vector<State> states;
    std::vector<Counters> counters;
    std::vector<std::array<VAddr, 3>> cpu_records;
    std::deque<std::vector<Packet>> frames;
    std::deque<Packet> queue;
    std::deque<Flight> flying;
    std::vector<Drawn> drawn;
};

struct Checkpoint {
    u32 effects_kept;
    u32 console_kept;
    u64 memory_bytes;
    u64 console_bytes;
    u64 args_copies;
    u64 downloads;
    std::map<u64, std::vector<VAddr>> free_buffers;
};

struct Outcome {
    std::string missing; // the first frame that lacks particles the console draws
    std::string extra;   // the first frame that draws particles the console does not
    s32 left_behind{};   // effects still holding buffers at the end that the console has released
    size_t most_drawn{};
    u64 particles_drawn{};
    u64 args_copies{};
    u64 ring_copies{};
    u64 downloads{};
    std::vector<Checkpoint> checkpoints;
};

inline std::string FirstOf(const Scene& scene, u32 frame, const std::vector<Drawn>& particles, const char* what) {
    const u32 effect = particles.front().effect;
    const auto count = std::ranges::count(particles, effect, &Drawn::effect);
    return "frame " + std::to_string(frame) + ": " + std::to_string(count) + " " + scene.effects[effect].name + what;
}

template <typename Mirror, typename Writes>
Outcome Play(const Scene& scene) {
    World<Mirror, Writes> console{scene, true};
    World<Mirror, Writes> port{scene, false};
    Outcome out;
    for (u32 frame = 0; frame < scene.frames; ++frame) {
        const std::vector<Drawn> expected = console.Frame();
        const std::vector<Drawn> seen = port.Frame();
        out.most_drawn = std::max(out.most_drawn, expected.size());
        out.particles_drawn += expected.size();
        if (expected != seen) {
            std::vector<Drawn> difference;
            std::ranges::set_difference(expected, seen, std::back_inserter(difference));
            if (!difference.empty() && out.missing.empty()) {
                out.missing = FirstOf(scene, frame, difference, " missing");
            }
            difference.clear();
            std::ranges::set_difference(seen, expected, std::back_inserter(difference));
            if (!difference.empty() && out.extra.empty()) {
                out.extra = FirstOf(scene, frame, difference, " the console does not draw");
            }
        }
        if (std::ranges::find(scene.checkpoints, frame) != scene.checkpoints.end()) {
            out.checkpoints.push_back(
                {port.EffectsKept(), console.EffectsKept(), port.MemoryBytes(), console.MemoryBytes(), port.args_copies,
                 port.downloads, port.FreeBuffers()});
        }
    }
    out.left_behind = s32(port.EffectsKept()) - s32(console.EffectsKept());
    out.args_copies = port.args_copies;
    out.ring_copies = port.ring_copies;
    out.downloads = port.downloads;
    return out;
}

using PlayScene = Outcome (*)(const Scene&);

inline constexpr PlayScene Production = &Play<VideoCore::DispatchArgsMirror, Vulkan::PendingGpuWrites>;

/// The frames the console draws, one after the other.
inline std::vector<std::vector<Drawn>> ConsoleFrames(const Scene& scene) {
    World<VideoCore::DispatchArgsMirror, Vulkan::PendingGpuWrites> console{scene, true};
    std::vector<std::vector<Drawn>> frames;
    for (u32 frame = 0; frame < scene.frames; ++frame) {
        frames.push_back(console.Frame());
    }
    return frames;
}

} // namespace Effects
