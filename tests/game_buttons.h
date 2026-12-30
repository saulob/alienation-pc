// What a pad state means to the game: its own tables (which button does each action, and each button's name) from the
// prepared stream.dat, and its own compiled code, run here, for what a button name stands for and whether it is held.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <zlib.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#include "exit_game_script.h"
#include "game_build_run.h"

class GameButtons {
public:
    explicit GameButtons(const char* build) {
        const Code& code = CodeOf(build);
        LoadTables(build);
        LoadImage(build);
        // The switch from a button name to its index is the middle of a larger function: it is entered with the name's hash
        // in eax and left with the index in ebx, "is an axis" in cl and "known" in r8b.
        const uint8_t enter[] = {0x53, 0x89, 0xf8, 0xe9};                               // push rbx; mov eax, edi; jmp
        const uint8_t leave[] = {0x41, 0xc1, 0xe0, 0x10, 0x0f, 0xb6, 0xc9, 0xc1, 0xe1, 0x08, 0x0f, 0xb6, 0xc3,
                                 0x09, 0xc8, 0x44, 0x09, 0xc0, 0x5b, 0xc3};             // eax = known, axis, index; pop rbx; ret
        const uint8_t first[] = {0x31, 0xdb, 0x3d, 0x4a, 0x09, 0x02, 0x77};
        Expect(code.names, first, sizeof(first));
        std::memcpy(image_ + kThunk, enter, sizeof(enter));
        const int32_t jump = static_cast<int32_t>(code.names) - static_cast<int32_t>(kThunk + sizeof(enter) + 4);
        std::memcpy(image_ + kThunk + sizeof(enter), &jump, 4);
        std::memcpy(image_ + code.names + kSwitchBytes, leave, sizeof(leave));
        const uint8_t axis[] = {0x83, 0xfe, 0x01, 0x75}, button[] = {0x89, 0xf0, 0x83, 0xfe, 0x0f};
        Expect(code.axis, axis, sizeof(axis));
        Expect(code.button, button, sizeof(button));
        name_ = reinterpret_cast<NameOf>(image_ + kThunk);
        axis_ = reinterpret_cast<Axis>(image_ + code.axis);
        button_ = reinterpret_cast<Button>(image_ + code.button);
        for (const auto& [action, id] : actions_) {
            const std::string& name = names_.at(id);
            const uint32_t found = name_(NameHash(name));
            if (!(found >> 16)) throw std::runtime_error("the game does not know the button " + name);
            buttons_[action] = {static_cast<int>(found & 0xff), (found >> 8 & 0xff) != 0};
        }
    }
    ~GameButtons() {
#ifdef _WIN32
        VirtualFree(image_, 0, MEM_RELEASE);
#else
        munmap(image_, size_);
#endif
    }
    GameButtons(const GameButtons&) = delete;
    GameButtons& operator=(const GameButtons&) = delete;

    // The actions of the controls screen that a scePadReadState result holds.
    std::string Held(const uint8_t (&state)[120]) const {
        alignas(16) uint8_t pad[0x18 + 120 + 64] = {};
        std::memcpy(pad + 0x18, state, 120);
        std::string held;
        for (const auto& [action, button] : buttons_) {
            const bool down = button.axis ? axis_(pad, button.index) > 0.5f : button_(pad, button.index) != 0;
            if (down) held += (held.empty() ? "" : " ") + action;
        }
        return held;
    }
    size_t Actions() const { return actions_.size(); }

private:
    typedef uint32_t(__attribute__((sysv_abi)) * NameOf)(uint32_t hash);
    typedef float(__attribute__((sysv_abi)) * Axis)(const uint8_t* pad, int index);
    typedef uint8_t(__attribute__((sysv_abi)) * Button)(const uint8_t* pad, int index);
    struct Place {
        int index;
        bool axis;
    };
    struct Code {
        const char* build;
        uint32_t names, axis, button;
    };
    static constexpr uint32_t kSwitchBytes = 0x28f, kThunk = 0x40;

    static const Code& CodeOf(const char* build) {
        static constexpr Code kCode[] = {{"CUSA00062-1.00", 0x24514f, 0x129f930, 0x129f960},
                                         {"CUSA00062-1.06", 0x24867f, 0x12a4ab0, 0x12a4ae0},
                                         {"CUSA04430-1.00", 0x245d5f, 0x12a0bb0, 0x12a0be0}};
        for (const Code& code : kCode)
            if (!std::strcmp(code.build, build)) return code;
        throw std::runtime_error("an unknown build");
    }

    void Expect(uint32_t at, const uint8_t* bytes, size_t count) const {
        if (std::memcmp(image_ + at, bytes, count) != 0) throw std::runtime_error("the game's code is not where it was");
    }

    // The game's hash of a name: the first word of the MD5 of it in capitals. Names are short: one block.
    static uint32_t NameHash(const std::string& name) {
        uint8_t block[64] = {};
        if (name.size() > 55) throw std::runtime_error("a button name that long");
        for (size_t i = 0; i < name.size(); ++i)
            block[i] = static_cast<uint8_t>(name[i] >= 'a' && name[i] <= 'z' ? name[i] - 32 : name[i]);
        block[name.size()] = 0x80;
        const uint64_t bits = name.size() * 8;
        std::memcpy(block + 56, &bits, 8);
        uint32_t words[16];
        std::memcpy(words, block, 64);
        constexpr int kTurns[4][4] = {{7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}};
        constexpr uint32_t kStart = 0x67452301;
        uint32_t a = kStart, b = 0xefcdab89, c = 0x98badcfe, d = 0x10325476;
        for (int i = 0; i < 64; ++i) {
            const int round = i / 16;
            const uint32_t mix = round == 0   ? (b & c) | (~b & d)
                                 : round == 1 ? (d & b) | (~d & c)
                                 : round == 2 ? b ^ c ^ d
                                              : c ^ (b | ~d);
            const int word = round == 0 ? i : round == 1 ? (5 * i + 1) % 16 : round == 2 ? (3 * i + 5) % 16 : 7 * i % 16;
            const auto sine = static_cast<uint32_t>(std::floor(std::fabs(std::sin(i + 1.0)) * 4294967296.0));
            const uint32_t sum = a + mix + sine + words[word];
            const int turn = kTurns[round][i % 4];
            a = d, d = c, c = b;
            b += sum << turn | sum >> (32 - turn);
        }
        return kStart + a;
    }

    void LoadImage(const char* build) {
        std::ifstream file(std::filesystem::path(ALN_SOURCE_DIR) / "build" / "image" / build / "boot.bin", std::ios::binary);
        char header[16] = {};
        uint64_t length = 0;
        if (!file.read(header, sizeof(header))) throw std::runtime_error("the build is not prepared (boot.bin)");
        std::memcpy(&length, header + 8, sizeof(length));
        size_ = static_cast<size_t>(length);
#ifdef _WIN32
        image_ = static_cast<uint8_t*>(VirtualAlloc(nullptr, size_, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
#else
        void* memory = mmap(nullptr, size_, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        image_ = memory == MAP_FAILED ? nullptr : static_cast<uint8_t*>(memory);
#endif
        if (!image_) throw std::runtime_error("no executable memory");
        file.seekg(-static_cast<std::streamoff>(length), std::ios::end);
        if (!file.read(reinterpret_cast<char*>(image_), static_cast<std::streamsize>(length)))
            throw std::runtime_error("boot.bin is cut short");
        GameBuildRead(build);
    }

    uint32_t Word(size_t at) const {
        uint32_t value = 0;
        if (at + 4 <= data_.size()) std::memcpy(&value, data_.data() + at, 4);
        return value;
    }

    // `name = "text"` of a table entry: 08 constant, 0b 1, 14 field.
    std::optional<uint32_t> Field(size_t& at, uint32_t field) const {
        if (at + 10 > data_.size() || data_[at] != 0x08 || data_[at + 3] != 0x0b || data_[at + 4] != 1 || data_[at + 5] != 0x14 ||
            Word(at + 6) != field)
            return std::nullopt;
        const uint32_t constant = Word(at + 1) & 0xffff;
        at += 10;
        return constant;
    }
    std::string Constant(uint32_t index) const {
        const uint32_t offset = Word(Word(32) + 4 + 8 * index);
        return offset < data_.size() ? reinterpret_cast<const char*>(data_.data() + offset) : "";
    }

    void LoadTables(const char* build) {
        const ExitGameScriptSite* block = exit_game_script_site(build);
        std::ifstream in(std::filesystem::path(ALN_SOURCE_DIR) / "game" / "prepared" / build / "stream.dat", std::ios::binary);
        if (!block || !in) throw std::runtime_error("the build is not prepared (stream.dat)");
        std::vector<uint8_t> compressed(block->zsize);
        in.seekg(std::streamoff(block->block + EXIT_GAME_BLOCK_HEADER));
        in.read(reinterpret_cast<char*>(compressed.data()), std::streamsize(compressed.size()));
        data_.assign(block->dsize, 0);
        uLongf size = block->dsize;
        if (uncompress(data_.data(), &size, compressed.data(), uLong(compressed.size())) != Z_OK)
            throw std::runtime_error("stream.dat does not unpack");
        constexpr uint32_t kId = 0x46480508, kType = 0x14958494, kDefault = 0xb5c8395b, kPs3 = 0x0eed2abf, kXbox = 0xc95e3312;
        const size_t begin = Word(20), end = begin + Word(24);
        for (size_t at = begin; at + 32 < end; ++at) {
            if (data_[at] != 0x08) continue;
            size_t next = at;
            const auto id = Field(next, kId);
            if (!id) continue;
            size_t button = next;
            if (const auto type = Field(button, kType); type && Constant(*type) == "button") {
                if (const auto by_default = Field(button, kDefault)) actions_[Constant(*id)] = Constant(*by_default);
            }
            size_t physical = next;
            if (Field(physical, kPs3)) {
                if (const auto xbox = Field(physical, kXbox)) names_[Constant(*id)] = Constant(*xbox);
            }
        }
    }

    std::vector<uint8_t> data_;
    std::map<std::string, std::string> actions_; ///< action: the button it starts with
    std::map<std::string, std::string> names_;   ///< button: its name in the pad code
    std::map<std::string, Place> buttons_;       ///< action: where the pad code reads it
    uint8_t* image_ = nullptr;
    size_t size_ = 0;
    NameOf name_ = nullptr;
    Axis axis_ = nullptr;
    Button button_ = nullptr;
};
