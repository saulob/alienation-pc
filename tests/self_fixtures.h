// Synthetic PS4 executables for the tests: what the boot image and the build diagnostics read of a SELF, no game code.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace self_fixtures {

using Bytes = std::vector<uint8_t>;

inline void Put16(Bytes& out, size_t at, uint16_t value) { std::memcpy(out.data() + at, &value, 2); }
inline void Put32(Bytes& out, size_t at, uint32_t value) { std::memcpy(out.data() + at, &value, 4); }
inline void Put64(Bytes& out, size_t at, uint64_t value) { std::memcpy(out.data() + at, &value, 8); }

struct Segment {
    uint32_t type = 1, flags = 5;
    uint64_t vaddr = 0, memsz = 0;
    Bytes data;
};

struct Relative {
    uint64_t target;
    int64_t addend;
};

struct SelfSpec {
    uint16_t elf_type = 0xfe10, machine = 62;
    uint64_t entry = 0;
    std::vector<Segment> loads;
    std::vector<Relative> relocations;
    std::vector<std::string> needed;
    uint64_t sdk = 0x3008041;
    uint16_t phnum_override = 0;
};

inline constexpr uint32_t kPtDynamic = 2, kPtDynlib = 0x61000000, kPtProcparam = 0x61000001;

inline Bytes MakeSelf(const SelfSpec& spec) {
    std::vector<Segment> segments = spec.loads;
    std::string strings(1, '\0');
    std::vector<uint64_t> needed_offsets;
    for (const std::string& name : spec.needed) {
        needed_offsets.push_back(strings.size());
        strings += name + '\0';
    }
    Bytes blob(strings.begin(), strings.end());
    blob.resize((blob.size() + 7) & ~size_t(7), 0);
    const uint64_t symtab = blob.size();
    blob.resize(blob.size() + 24, 0);
    const uint64_t rela = blob.size();
    for (const Relative& r : spec.relocations) {
        const size_t at = blob.size();
        blob.resize(at + 24, 0);
        Put64(blob, at, r.target);
        Put64(blob, at + 8, 8);
        Put64(blob, at + 16, uint64_t(r.addend));
    }
    const uint64_t rela_size = blob.size() - rela;
    std::vector<std::pair<uint64_t, uint64_t>> tags = {
        {0x61000035, 0}, {0x61000037, strings.size()}, {0x61000039, symtab}, {0x6100003f, 24},
        {0x61000029, rela}, {0x6100002d, rela_size}, {0x6100002f, blob.size()}, {0x61000031, 0}};
    for (const uint64_t offset : needed_offsets) {
        tags.emplace_back(1, offset);
    }
    tags.emplace_back(0, 0);
    Bytes dynamic(tags.size() * 16, 0);
    for (size_t i = 0; i < tags.size(); ++i) {
        Put64(dynamic, i * 16, tags[i].first);
        Put64(dynamic, i * 16 + 8, tags[i].second);
    }
    Bytes procparam(32, 0);
    Put64(procparam, 0, 32);
    Put64(procparam, 16, spec.sdk);
    segments.push_back({kPtDynamic, 4, 0, dynamic.size(), dynamic});
    segments.push_back({kPtDynlib, 4, 0, blob.size(), blob});
    segments.push_back({kPtProcparam, 4, 0, procparam.size(), procparam});

    const size_t count = segments.size();
    const uint64_t header_end = 64 + count * 56;
    std::vector<uint64_t> elf_offsets;
    uint64_t elf_at = (header_end + 0xfff) & ~uint64_t(0xfff);
    for (const Segment& s : segments) {
        elf_offsets.push_back(elf_at);
        elf_at = (elf_at + s.data.size() + 15) & ~uint64_t(15);
    }
    const size_t self_segments = count;
    const uint64_t base = 32 + self_segments * 32;
    Bytes file(base + header_end, 0);
    const uint8_t magic[] = {0x4f, 0x15, 0x3d, 0x1d, 0, 1, 1, 0x12, 1, 1};
    std::memcpy(file.data(), magic, sizeof(magic));
    Put16(file, 12, uint16_t(base));
    Put16(file, 24, uint16_t(self_segments));
    Put16(file, 26, 0x22);
    const uint8_t ident[] = {0x7f, 'E', 'L', 'F', 2, 1, 1};
    std::memcpy(file.data() + base, ident, sizeof(ident));
    Put16(file, base + 16, spec.elf_type);
    Put16(file, base + 18, spec.machine);
    Put32(file, base + 20, 1);
    Put64(file, base + 24, spec.entry);
    Put64(file, base + 32, 64);
    Put16(file, base + 52, 64);
    Put16(file, base + 54, 56);
    Put16(file, base + 56, spec.phnum_override ? spec.phnum_override : uint16_t(count));
    for (size_t i = 0; i < count; ++i) {
        const Segment& s = segments[i];
        const size_t at = base + 64 + i * 56;
        Put32(file, at, s.type);
        Put32(file, at + 4, s.flags);
        Put64(file, at + 8, elf_offsets[i]);
        Put64(file, at + 16, s.vaddr);
        Put64(file, at + 24, s.vaddr);
        Put64(file, at + 32, s.data.size());
        Put64(file, at + 40, std::max<uint64_t>(s.memsz, s.data.size()));
        Put64(file, at + 48, s.type == 1 ? 0x4000 : 8);
    }
    for (size_t i = 0; i < count; ++i) {
        const Segment& s = segments[i];
        const uint64_t self_offset = file.size();
        file.insert(file.end(), s.data.begin(), s.data.end());
        const size_t at = 32 + i * 32;
        Put64(file, at, 0x800 | (uint64_t(i) << 20));
        Put64(file, at + 8, self_offset);
        Put64(file, at + 16, s.data.size());
        Put64(file, at + 24, s.data.size());
    }
    Put32(file, 16, uint32_t(file.size()));
    return file;
}

inline Bytes Module(size_t code_bytes = 0x400) {
    SelfSpec spec;
    spec.elf_type = 0xfe18;
    spec.loads.push_back({1, 5, 0, code_bytes, Bytes(code_bytes, 0xc3)});
    spec.loads.push_back({1, 6, 0x4000, 0x100, Bytes(0x100, 0)});
    return MakeSelf(spec);
}

} // namespace self_fixtures
