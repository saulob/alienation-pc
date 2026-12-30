// ALN-B2J5JN: longint_new, longint_add and pretty_format_number of each prepared build, run from a copy of its image. The C
// library around them and the script heap belong to the test.
#pragma once

#include <cfloat>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "effect_counts_image.h"
#include "guest_hook.h"

namespace b2j5jn {

inline constexpr const char* Builds[] = {"CUSA00062-1.06", "CUSA00062-1.00", "CUSA04430-1.00"};
inline constexpr int Languages = 19;

struct FormatterSite {
    uint32_t format, make, add;                       // pretty_format_number, longint_new, longint_add
    uint32_t guard, heap, language, languages;        // globals: stack guard, script heap, language and its table
    uint32_t fail, malloc, memset, free, memcpy, vsnprintf, strlen, strtoll, strchr; // import slots
};
inline constexpr FormatterSite FormatterSites[] = {
    {0xb1270, 0xa9450, 0xa95c0, 0x217a300, 0x27bbfe8, 0x278bd10, 0x278bb50,
     0x217a6e8, 0x217a770, 0x217a778, 0x217a7a0, 0x217a7c0, 0x217a850, 0x217a950, 0x217aa70, 0x217aa90},
    {0xb0b40, 0xa92c0, 0xa9430, 0x217de70, 0x27bf1a8, 0x278eef0, 0x278edb0,
     0x217e258, 0x217e2e0, 0x217e2e8, 0x217e310, 0x217e330, 0x217e3c0, 0x217e4c0, 0x217e5e0, 0x217e600},
    {0xb0c70, 0xa91d0, 0xa9340, 0x2171e40, 0x27b3438, 0x2783160, 0x2782fa0,
     0x2172228, 0x21722b0, 0x21722b8, 0x21722e0, 0x2172300, 0x2172390, 0x2172490, 0x21725b0, 0x21725d0},
};

/// A script value as the numbers of a league take it.
using Number = std::variant<int32_t, std::string>;

class Formatter {
public:
    explicit Formatter(int build) : site{FormatterSites[build]}, image{Load(Builds[build])}, memory(image.size() + Heap) {
        std::memcpy(memory.at, image.data(), image.size());
        if (build == 1) { // its separators are a table of pointers
            for (uint32_t at = 0x1f60f80; at < 0x1f60f80 + 10 * 8; at += 8) {
                uint64_t text;
                std::memcpy(&text, memory.at + at, 8);
                Put(at, Address(memory.at + text));
            }
        }
        Put(site.guard, Address(&guard));
        Put(site.fail, Address(&Fail));
        Put(site.malloc, Address(&Malloc));
        Put(site.memset, Address(&Memset));
        Put(site.free, Address(&Free));
        Put(site.memcpy, Address(&Memcpy));
        Put(site.vsnprintf, Address(&Vsnprintf));
        Put(site.strlen, Address(&Strlen));
        Put(site.strtoll, Address(&Strtoll));
        Put(site.strchr, Address(&Strchr));
    }

    void Language(int id) {
        Put<int32_t>(site.language, 0);
        Put<int32_t>(site.languages, id);
    }
    std::string Format(const Number& value) { return std::get<std::string>(Call(site.format, {Cell(value)}, true)); }
    Number Add(const Number& left, const Number& right) { return Call(site.add, {Cell(left), Cell(right)}); }
    /// longint_new({high, low}), as the country statistics make their XP.
    Number Words(uint32_t high, uint32_t low) {
        Restart();
        uint64_t* items = Take<uint64_t>(2);
        items[0] = Int | high;
        items[1] = Int | low;
        uint64_t* list = Take<uint64_t>(5);
        list[3] = Address(items);
        list[2] = Address(items + 2);
        return Call(site.make, {[list] { return List | Address(list); }}, false, false);
    }

    /// The width the game's own code measures for one line of `text` in a font of its own.
    float Measure(uint32_t function, const uint8_t* font, const std::u16string& text, float size) {
        std::vector<float> result(0x1018 / sizeof(float) + 16);
        const float sizes[2] = {size, size};
        reinterpret_cast<void(GUEST_HOOK_ABI*)(float*, const uint8_t*, const char16_t*, const char16_t*, const float*, float)>(memory.at + function)(
            result.data(), font, text.data(), text.data() + text.size(), sizes, FLT_MAX);
        return result[0];
    }

private:
    static constexpr uint64_t Tag = 0xfe00000000000000, Int = 0x0600000000000000, Text = 0x1c00000000000000, List = 0x2200000000000000;
    static constexpr std::size_t Heap = 1 << 16;
    struct Later {
        std::function<uint64_t()> make;
        template <typename F> Later(F f) : make{std::move(f)} {}
    };

    static std::vector<std::uint8_t> Load(const char* build) {
        std::vector<std::uint8_t> bytes = ReadImage(std::filesystem::path(ALN_SOURCE_DIR) / "build" / "image" / build / "boot.bin");
        if (bytes.empty()) throw std::runtime_error(std::string{"no image of "} + build + " in build/image");
        return bytes;
    }
    template <typename T> void Put(uint32_t at, T value) { std::memcpy(memory.at + at, &value, sizeof(value)); }
    void Restart() {
        std::memset(memory.at + image.size(), 0, Heap);
        used = (image.size() + 15) & ~std::size_t{15};
    }
    template <typename T> T* Take(std::size_t count) {
        T* at = reinterpret_cast<T*>(memory.at + used);
        used += (count * sizeof(T) + 15) & ~std::size_t{15};
        return at;
    }
    Later Cell(const Number& value) {
        return Later{[this, value]() -> uint64_t {
            if (const int32_t* whole = std::get_if<int32_t>(&value)) return Int | uint32_t(*whole);
            const std::string& text = std::get<std::string>(value);
            char* string = Take<char>(0x20 + text.size() + 1);
            const uint32_t length = uint32_t(text.size());
            std::memcpy(string + 0x10, &length, 4);
            std::memcpy(string + 0x20, text.data(), text.size());
            return Text | Address(string);
        }};
    }
    Number Call(uint32_t function, std::vector<Later> arguments, bool text = false, bool restart = true) {
        if (restart) Restart();
        uint64_t* values = Take<uint64_t>(arguments.size());
        uint64_t* result = Take<uint64_t>(1);
        uint64_t* context = Take<uint64_t>(32);
        for (std::size_t i = 0; i < arguments.size(); ++i) values[i] = arguments[i].make();
        context[5] = Address(values);
        context[6] = Address(result);
        Put(site.heap, Address(memory.at + used));
        reinterpret_cast<void(GUEST_HOOK_ABI*)(void*)>(memory.at + function)(context);
        if ((*result & Tag) == Int && !text) return int32_t(uint32_t(*result));
        if ((*result & Tag) != Text) throw std::runtime_error("the game made neither a text nor a number");
        return std::string{reinterpret_cast<const char*>((*result & ~Tag) + 0x20)};
    }

    static GUEST_HOOK_ABI void Fail() { std::abort(); }
    static GUEST_HOOK_ABI void* Malloc(std::size_t size) { return std::malloc(size); }
    static GUEST_HOOK_ABI void* Memset(void* to, int value, std::size_t size) { return std::memset(to, value, size); }
    static GUEST_HOOK_ABI void Free(void* at) { std::free(at); }
    static GUEST_HOOK_ABI void* Memcpy(void* to, const void* from, std::size_t size) { return std::memcpy(to, from, size); }
    static GUEST_HOOK_ABI std::size_t Strlen(const char* text) { return std::strlen(text); }
    static GUEST_HOOK_ABI long long Strtoll(const char* text, char** end, int base) { return std::strtoll(text, end, base); }
    static GUEST_HOOK_ABI const char* Strchr(const char* text, int c) { return std::strchr(text, c); }

    /// The variable arguments of the console's own ABI, which no host compiler reads on Windows.
    struct Arguments {
        uint32_t general, vector;
        uint8_t *stack, *saved;
        uint64_t Next() {
            uint8_t*& from = general < 48 ? saved : stack;
            const uint8_t* at = general < 48 ? saved + general : stack;
            if (&from == &stack) stack += 8;
            else general += 8;
            uint64_t value;
            std::memcpy(&value, at, 8);
            return value;
        }
    };
    static GUEST_HOOK_ABI int Vsnprintf(char* to, std::size_t size, const char* format, Arguments* arguments) {
        std::string out;
        for (const char* at = format; *at; ++at) {
            if (*at != '%') {
                out += *at;
                continue;
            }
            char number[32];
            if (!std::strncmp(at, "%03d", 4)) {
                std::snprintf(number, sizeof(number), "%03d", int(arguments->Next()));
                out += number;
                at += 3;
            } else if (!std::strncmp(at, "%lld", 4)) {
                out += std::to_string(int64_t(arguments->Next()));
                at += 3;
            } else if (at[1] == 'd') {
                out += std::to_string(int32_t(arguments->Next()));
                ++at;
            } else if (at[1] == 's') {
                out += reinterpret_cast<const char*>(arguments->Next());
                ++at;
            } else {
                std::abort();
            }
        }
        if (size) std::snprintf(to, size, "%s", out.c_str());
        return int(out.size());
    }

    const FormatterSite& site;
    std::vector<std::uint8_t> image;
    Executable memory;
    uint64_t guard = 0x5afe;
    std::size_t used = 0;
};

} // namespace b2j5jn
