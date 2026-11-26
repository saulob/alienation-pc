// The loader's boot image (boot.bin, content.bin and the image.json report) built from a prepared game tree: the
// eboot mapped, the game's bundled modules linked after it, every other import left by name for the host runtime.
// Same output as scripts/prepare_image.py.
#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace aln {

// Writes the three files into `out` (created when missing). Empty on success, else the reason.
std::string BuildBootImage(const std::filesystem::path& game, const std::filesystem::path& out);

inline constexpr uint64_t kBootImageLimit = 512ull << 20;
inline constexpr uint64_t kBootModuleAlignment = 0x10000;

struct ElfProgramHeader {
    uint32_t type = 0, flags = 0;
    uint64_t offset = 0, vaddr = 0, paddr = 0, filesz = 0, memsz = 0, align = 0;
};

struct SelfSegmentEntry {
    uint64_t flags = 0, offset = 0, size = 0, memory = 0;
};

// One PS4 SELF as the boot image reads it, with the boot image's own rules. The fields hold what was read before
// `error`, the first rule the file broke.
struct ExecutableLayout {
    uint64_t file_size = 0;
    bool self_valid = false;    // SELF header and segment table
    bool elf_valid = false;     // the inner ELF header and program headers
    bool dynamic_valid = false; // dynamic table, symbols, relocations and libraries: the boot image can link it
    bool mappable = false;      // its load segments fit the image limit and the entry is inside them
    std::string error;
    uint8_t self_version = 0, mode = 0, endian = 0, attributes = 0, category = 0, program_type = 0;
    uint16_t header_size = 0, meta_size = 0, segment_count = 0;
    uint32_t declared_size = 0;
    std::vector<SelfSegmentEntry> segments;
    uint8_t elf_class = 0, elf_data = 0, elf_version = 0;
    uint16_t elf_type = 0, machine = 0, phentsize = 0, phnum = 0;
    uint64_t entry = 0, phoff = 0, elf_size = 0, mapped_size = 0, sdk_version = 0;
    std::vector<ElfProgramHeader> headers;
    std::vector<std::string> overlaps; // load segments sharing memory; the boot image maps them anyway
    size_t relocations = 0, symbols = 0, imports = 0, exports = 0;
    std::vector<std::string> needed;
};

// Reads `file` with the boot image's SELF and ELF rules; nothing is mapped, linked or run.
ExecutableLayout InspectExecutable(std::span<const uint8_t> file, uint64_t image_limit);

// The SELF file offset of the byte the ELF loads at `vaddr`, when a SELF segment holds it.
bool SelfFileOffset(const ExecutableLayout& layout, uint64_t vaddr, uint64_t& file_offset);

struct BootModuleFile {
    std::string name; // "libc.prx"
    std::span<const uint8_t> bytes;
};

struct LinkedSegment {
    uint64_t address = 0, size = 0, flags = 0;
};

struct LinkedRelocation {
    uint64_t target = 0, kind = 0; // kind 0: image-relative value; 1 code import, 2 data import (value: import index)
    int64_t value = 0, addend = 0;
};

struct LinkedModule {
    std::string file, sha256;
    uint64_t base = 0, size = 0, init = 0;
    size_t exports = 0;
};

// The memory image boot.bin carries, built in memory.
struct LinkedBootImage {
    std::vector<uint8_t> image;
    uint64_t entry = 0, eboot_size = 0;
    std::vector<LinkedSegment> segments;
    std::vector<LinkedRelocation> relocations;
    std::vector<LinkedModule> modules;
    size_t imports = 0, native_bindings = 0, unresolved = 0;
    int fs_loads_patched = 0;
    bool init_env_is_ret = false;
};

// The executable mapped and `modules` linked after it in their order, by the same code as BuildBootImage, in memory:
// nothing is written or run and no relocation is applied. Empty on success, else the reason; `out` is then empty.
std::string LinkBootImage(std::span<const uint8_t> eboot, std::span<const BootModuleFile> modules, uint64_t image_limit,
                          LinkedBootImage& out);

} // namespace aln
