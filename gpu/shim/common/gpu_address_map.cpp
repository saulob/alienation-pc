// aln: see gpu_address_map.h.
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include "common/gpu_address_map.h"
#include "common/gpu_trace.h"

namespace Common::GpuAddressMap {
namespace {

enum State : u32 { Empty, Alive, Retired };
constexpr u32 LabelWords = 3;
constexpr u64 AfterWindow = 64 * 1024;

// Written under `writer`; read without a lock through the slot's version (odd while written), so
// the fault report never waits for a thread that may be parked or dead.
struct Slot {
    std::atomic<u32> version{};
    std::atomic<u32> state{};
    std::atomic<u64> id{}, device{}, size{}, guest{}, created_tick{}, retired_tick{}, retire_order{};
    std::atomic<u64> label[LabelWords]{};
};

struct Record {
    u32 state;
    u64 id, device, size, guest, created_tick, retired_tick, retire_order;
    char label[LabelWords * 8 + 1];

    u64 End() const noexcept {
        return device + size;
    }
};

std::array<Slot, Capacity> slots;
std::mutex writer;
u64 next_id = 1;
u64 next_retire = 1;
std::atomic<u64> overwritten_alive{};

u64 DrawTick() noexcept {
    return GpuTrace::SubmittedTick(GpuTrace::Timeline::Draw);
}

template <typename Write>
void Update(Slot& slot, Write&& write) noexcept {
    const u32 version = slot.version.load(std::memory_order_relaxed);
    slot.version.store(version + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    write();
    slot.version.store(version + 2, std::memory_order_release);
}

bool Read(const Slot& slot, Record& out) noexcept {
    for (int attempt = 0; attempt < 4; ++attempt) {
        const u32 before = slot.version.load(std::memory_order_acquire);
        if (before & 1) {
            continue;
        }
        out.state = slot.state.load(std::memory_order_relaxed);
        out.id = slot.id.load(std::memory_order_relaxed);
        out.device = slot.device.load(std::memory_order_relaxed);
        out.size = slot.size.load(std::memory_order_relaxed);
        out.guest = slot.guest.load(std::memory_order_relaxed);
        out.created_tick = slot.created_tick.load(std::memory_order_relaxed);
        out.retired_tick = slot.retired_tick.load(std::memory_order_relaxed);
        out.retire_order = slot.retire_order.load(std::memory_order_relaxed);
        for (u32 i = 0; i < LabelWords; ++i) {
            const u64 word = slot.label[i].load(std::memory_order_relaxed);
            std::memcpy(out.label + i * 8, &word, 8);
        }
        out.label[LabelWords * 8] = '\0';
        std::atomic_thread_fence(std::memory_order_acquire);
        if (slot.version.load(std::memory_order_relaxed) == before) {
            return true;
        }
    }
    return false;
}

Slot& ChooseSlot() noexcept {
    Slot* oldest_retired = nullptr;
    Slot* oldest_alive = nullptr;
    for (Slot& slot : slots) {
        const u32 state = slot.state.load(std::memory_order_relaxed);
        if (state == Empty) {
            return slot;
        }
        if (state == Retired &&
            (!oldest_retired || slot.retire_order.load(std::memory_order_relaxed) <
                                    oldest_retired->retire_order.load(std::memory_order_relaxed))) {
            oldest_retired = &slot;
        }
        if (state == Alive && (!oldest_alive || slot.id.load(std::memory_order_relaxed) <
                                                    oldest_alive->id.load(std::memory_order_relaxed))) {
            oldest_alive = &slot;
        }
    }
    if (oldest_retired) {
        return *oldest_retired;
    }
    overwritten_alive.fetch_add(1, std::memory_order_relaxed);
    return *oldest_alive;
}

class Line {
public:
    Line(char* out, size_t size) : out{out}, size{size} {
        if (size) {
            out[0] = '\0';
        }
    }
    template <typename... Args>
    void Add(const char* format, Args... args) noexcept {
        if (used + 1 >= size) {
            return;
        }
        int written = 0;
        if constexpr (sizeof...(Args) == 0) {
            written = std::snprintf(out + used, size - used, "%s", format);
        } else {
            written = std::snprintf(out + used, size - used, format, args...);
        }
        if (written > 0) {
            used = std::min(size - 1, used + size_t(written));
        }
    }

private:
    char* out;
    size_t size;
    size_t used = 0;
};

void AddRange(Line& line, const Record& r) noexcept {
    line.Add("%s #%llu [%#llx, +%#llx)", r.label[0] ? r.label : "buffer", (unsigned long long)r.id,
             (unsigned long long)r.device, (unsigned long long)r.size);
}

void AddInside(Line& line, const Record& r, u64 address) noexcept {
    line.Add("inside %s", r.state == Retired ? "destroyed " : "");
    AddRange(line, r);
    const u64 offset = address >= r.device ? address - r.device : 0;
    line.Add(" at +%#llx", (unsigned long long)offset);
    if (r.guest) {
        line.Add(" (guest %#llx)", (unsigned long long)(r.guest + offset));
    }
    if (r.state == Retired) {
        line.Add(", created at draw tick %llu, destroyed at draw tick %llu",
                 (unsigned long long)r.created_tick, (unsigned long long)r.retired_tick);
    } else {
        line.Add(", alive since draw tick %llu", (unsigned long long)r.created_tick);
    }
}

} // namespace

void Register(u64 device_address, u64 size, u64 guest_address, const char* label) noexcept {
    if (device_address == 0 || size == 0) {
        return;
    }
    u64 words[LabelWords]{};
    if (label) {
        std::strncpy(reinterpret_cast<char*>(words), label, sizeof(words) - 1);
    }
    const u64 tick = DrawTick();
    std::scoped_lock lock{writer};
    Slot& slot = ChooseSlot();
    const u64 id = next_id++;
    Update(slot, [&] {
        slot.id.store(id, std::memory_order_relaxed);
        slot.device.store(device_address, std::memory_order_relaxed);
        slot.size.store(size, std::memory_order_relaxed);
        slot.guest.store(guest_address, std::memory_order_relaxed);
        slot.created_tick.store(tick, std::memory_order_relaxed);
        slot.retired_tick.store(0, std::memory_order_relaxed);
        slot.retire_order.store(0, std::memory_order_relaxed);
        for (u32 i = 0; i < LabelWords; ++i) {
            slot.label[i].store(words[i], std::memory_order_relaxed);
        }
        slot.state.store(Alive, std::memory_order_relaxed);
    });
}

void Retire(u64 device_address) noexcept {
    if (device_address == 0) {
        return;
    }
    const u64 tick = DrawTick();
    std::scoped_lock lock{writer};
    Slot* newest = nullptr;
    for (Slot& slot : slots) {
        if (slot.state.load(std::memory_order_relaxed) == Alive &&
            slot.device.load(std::memory_order_relaxed) == device_address &&
            (!newest ||
             slot.id.load(std::memory_order_relaxed) > newest->id.load(std::memory_order_relaxed))) {
            newest = &slot;
        }
    }
    if (!newest) {
        return;
    }
    const u64 order = next_retire++;
    Update(*newest, [&] {
        newest->retired_tick.store(tick, std::memory_order_relaxed);
        newest->retire_order.store(order, std::memory_order_relaxed);
        newest->state.store(Retired, std::memory_order_relaxed);
    });
}

bool IsDataAddressType(u32 fault_address_type) noexcept {
    // VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID, WRITE_INVALID, EXECUTE_INVALID.
    return fault_address_type >= 1 && fault_address_type <= 3;
}

void Describe(u64 address, u64 precision, char* out, size_t size) noexcept {
    const u64 page = precision > 1 && (precision & (precision - 1)) == 0 ? precision : 1;
    const u64 start = address & ~(page - 1);
    const u64 end = start + page < start ? ~0ull : start + page;

    Record inside_alive[2]{}, inside_retired{}, after{}, below{}, above{};
    u32 alive_hits = 0, retired_hits = 0, recorded = 0, unstable = 0;
    bool has_after = false, has_below = false, has_above = false;
    for (const Slot& slot : slots) {
        Record r;
        if (!Read(slot, r)) {
            ++unstable;
            continue;
        }
        if (r.state == Empty) {
            continue;
        }
        ++recorded;
        if (r.device < end && start < r.End()) {
            if (r.state == Alive) {
                if (alive_hits < 2) {
                    inside_alive[alive_hits] = r;
                }
                ++alive_hits;
            } else if (!retired_hits++ || r.retire_order > inside_retired.retire_order) {
                inside_retired = r;
            }
            continue;
        }
        if (r.End() <= start && start - r.End() < AfterWindow &&
            (!has_after || r.End() > after.End() ||
             (r.End() == after.End() && r.state == Alive))) {
            after = r;
            has_after = true;
        }
        if (r.state != Alive) {
            continue;
        }
        if (r.End() <= start && (!has_below || r.End() > below.End())) {
            below = r;
            has_below = true;
        }
        if (r.device >= end && (!has_above || r.device < above.device)) {
            above = r;
            has_above = true;
        }
    }

    Line line{out, size};
    if (recorded == 0) {
        line.Add("no buffer device addresses recorded");
    } else if (alive_hits || retired_hits) {
        for (u32 i = 0; i < std::min(alive_hits, 2u); ++i) {
            line.Add(i ? "; also " : "");
            AddInside(line, inside_alive[i], start);
        }
        if (alive_hits > 2) {
            line.Add("; %u more live buffers overlap", alive_hits - 2);
        }
        if (retired_hits) {
            line.Add(alive_hits ? "; earlier " : "");
            AddInside(line, inside_retired, start);
            if (retired_hits > 1) {
                line.Add(" (newest of %u destroyed buffers there)", retired_hits);
            }
        }
    } else if (has_after) {
        line.Add("%#llx bytes past the end of %s", (unsigned long long)(start - after.End()),
                 after.state == Retired ? "destroyed " : "");
        AddRange(line, after);
    } else {
        line.Add("outside every recorded buffer (images and driver memory have no recorded address)");
        if (has_below) {
            line.Add("; nearest below ");
            AddRange(line, below);
            line.Add(" ends %#llx before", (unsigned long long)(start - below.End()));
        }
        if (has_above) {
            line.Add("; nearest above ");
            AddRange(line, above);
            line.Add(" starts %#llx after", (unsigned long long)(above.device - start));
        }
    }
    if (unstable) {
        line.Add("; %u records changing, skipped", unstable);
    }
}

Counts Snapshot() noexcept {
    Counts counts{0, 0, overwritten_alive.load(std::memory_order_relaxed)};
    for (const Slot& slot : slots) {
        Record r;
        if (!Read(slot, r)) {
            continue;
        }
        counts.alive += r.state == Alive;
        counts.retired += r.state == Retired;
    }
    return counts;
}

} // namespace Common::GpuAddressMap
