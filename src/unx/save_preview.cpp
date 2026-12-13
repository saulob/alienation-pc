#include "unx/save_preview.h"

#include <zlib.h>

#include <cstring>
#include <string>

namespace aln::unx {
namespace {

constexpr uint32_t kIdKey = 0xecad18b7;
constexpr uint32_t kPreviewMarkerKey = 0x50524556;
constexpr size_t kMaxPayload = 8u << 20;
constexpr int kMaxDepth = 24;

struct Span {
    size_t begin, end;
};

struct CountFix {
    size_t at;
    uint16_t value;
};

struct Reader {
    const uint8_t* data;
    size_t end;
    size_t pos;
    bool ok = true;
    std::vector<Span> cuts;
    std::vector<CountFix> counts;
    int removed = 0;

    bool Need(size_t n) {
        if (n > end - pos) ok = false;
        return ok;
    }
    uint32_t U32() {
        if (!Need(4)) return 0;
        const uint32_t v = uint32_t(data[pos]) | uint32_t(data[pos + 1]) << 8 | uint32_t(data[pos + 2]) << 16 | uint32_t(data[pos + 3]) << 24;
        pos += 4;
        return v;
    }
    uint16_t U16() {
        if (!Need(2)) return 0;
        const uint16_t v = uint16_t(data[pos] | data[pos + 1] << 8);
        pos += 2;
        return v;
    }
};

bool IsPreviewId(const std::string& id) {
    if (id.size() != 9 || id[0] != 't' || id[1] != '9' || id[7] != '-') return false;
    for (int i = 2; i < 7; ++i)
        if (id[i] < '0' || id[i] > '9') return false;
    return id[8] >= '0' && id[8] <= '9';
}

// Walks one value. For a table, `preview` tells whether its id or marker field says it belongs to a preview.
void Walk(Reader& r, int depth, std::string* text, bool* preview);

void WalkList(Reader& r, int depth) {
    const size_t count_at = r.pos;
    const uint16_t count = r.U16();
    int kept = 0;
    for (uint16_t i = 0; i < count && r.ok; ++i) {
        const size_t begin = r.pos;
        std::string text;
        bool preview = false;
        const size_t cuts_before = r.cuts.size();
        const int removed_before = r.removed;
        Walk(r, depth + 1, &text, &preview);
        if (!r.ok) return;
        if (IsPreviewId(text) || preview) {
            r.cuts.resize(cuts_before);
            r.removed = removed_before + 1;
            r.cuts.push_back({begin, r.pos});
        } else {
            ++kept;
        }
    }
    if (kept != count) r.counts.push_back({count_at, uint16_t(kept)});
}

void Walk(Reader& r, int depth, std::string* text, bool* preview) {
    if (depth > kMaxDepth || !r.Need(1)) return void(r.ok = false);
    const uint8_t tag = r.data[r.pos++];
    switch (tag) {
    case 0x01: return;
    case 0x02: if (r.Need(1)) ++r.pos; return;
    case 0x03:
    case 0x05: if (r.Need(4)) r.pos += 4; return;
    case 0x0a: if (r.Need(8)) r.pos += 8; return;
    case 0x0b: if (r.Need(12)) r.pos += 12; return;
    case 0x0c: if (r.Need(16)) r.pos += 16; return;
    case 0x0e: {
        const uint32_t length = r.U32();
        if (!r.Need(length)) return;
        if (text) text->assign(reinterpret_cast<const char*>(r.data + r.pos), length);
        r.pos += length;
        return;
    }
    case 0x10:
    case 0x11: WalkList(r, depth); return;
    case 0x12: {
        const uint16_t count = r.U16();
        for (uint16_t i = 0; i < count && r.ok; ++i) {
            const uint32_t key = r.U32();
            if (key == kPreviewMarkerKey && preview) *preview = true;
            std::string value;
            Walk(r, depth + 1, key == kIdKey ? &value : nullptr, nullptr);
            if (key == kIdKey && preview && IsPreviewId(value)) *preview = true;
        }
        return;
    }
    default: r.ok = false; return;
    }
}

} // namespace

std::optional<PreviewStrip> strip_preview_assignments(const uint8_t* data, size_t size) {
    if (!data || size < 22 || std::memcmp(data, "AYE!", 4) != 0) return std::nullopt;
    const auto u32 = [&](size_t at) { return uint32_t(data[at]) | uint32_t(data[at + 1]) << 8 | uint32_t(data[at + 2]) << 16 | uint32_t(data[at + 3]) << 24; };
    const uint32_t crc = u32(4), header_size = u32(8), payload = u32(12);
    if (header_size != 0x14 || payload < 2 || payload > kMaxPayload || size_t(payload) + 20 > size) return std::nullopt;
    const size_t end = 20 + size_t(payload);
    if (uint32_t(crc32(0, data + 8, uInt(end - 8))) != crc) return std::nullopt;
    Reader r{data, end, 21, true, {}, {}, 0};
    bool preview = false;
    Walk(r, 0, nullptr, &preview);
    if (!r.ok || r.pos != end) return std::nullopt;
    PreviewStrip result;
    result.removed = r.removed;
    if (!r.removed) {
        result.bytes.assign(data, data + size);
        return result;
    }
    std::vector<uint8_t> body(data + 20, data + end);
    for (const CountFix& fix : r.counts) {
        body[fix.at - 20] = uint8_t(fix.value);
        body[fix.at - 20 + 1] = uint8_t(fix.value >> 8);
    }
    std::vector<Span> cuts = r.cuts;
    // Cuts are in file order only per list; sort and drop any cut inside another (an outer entry already holds it).
    for (size_t i = 1; i < cuts.size(); ++i)
        for (size_t j = i; j > 0 && cuts[j].begin < cuts[j - 1].begin; --j) std::swap(cuts[j], cuts[j - 1]);
    std::vector<uint8_t> payload_bytes;
    size_t at = 20;
    for (const Span& cut : cuts) {
        if (cut.begin < at) continue;
        payload_bytes.insert(payload_bytes.end(), body.begin() + long(at - 20), body.begin() + long(cut.begin - 20));
        at = cut.end;
    }
    payload_bytes.insert(payload_bytes.end(), body.begin() + long(at - 20), body.end());
    result.bytes.assign(data, data + size);
    std::memcpy(result.bytes.data() + 20, payload_bytes.data(), payload_bytes.size());
    std::memset(result.bytes.data() + 20 + payload_bytes.size(), 0, size - 20 - payload_bytes.size());
    const uint32_t length = uint32_t(payload_bytes.size());
    for (int i = 0; i < 4; ++i) result.bytes[12 + size_t(i)] = uint8_t(length >> (8 * i));
    const uint32_t made = uint32_t(crc32(0, result.bytes.data() + 8, uInt(20 + payload_bytes.size() - 8)));
    for (int i = 0; i < 4; ++i) result.bytes[4 + size_t(i)] = uint8_t(made >> (8 * i));
    return result;
}

} // namespace aln::unx
