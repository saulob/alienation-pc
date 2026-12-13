// Country map selection: which 4-byte DMA sources are read from a render target's image, and which texel
// of it (texel_readback.h).
#include <cstdio>

#include "video_core/texture_cache/texel_readback.h"

using namespace VideoCore;
using AmdGpu::TileMode;

static int failures = 0;
static int checks = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        ++checks;                                                                                  \
        if (!(cond)) {                                                                             \
            ++failures;                                                                            \
            std::fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);                 \
        }                                                                                          \
    } while (0)

struct GuestRead {
    u32 tile_mode, width, height, pitch, rows, x, y, offset;
};

static constexpr GuestRead guest_reads[] = {
#include "texel_readback_addresses.inc"
};

static TexelSurface Surface(u32 tile_mode, u32 pitch, u32 rows, bool alt_tile = false, u32 bank_swizzle = 0) {
    const auto mode = static_cast<TileMode>(tile_mode);
    return {.tiling = {mode, AmdGpu::GetArrayMode(mode), 32, 1, alt_tile, bank_swizzle},
            .pitch = pitch,
            .rows = rows,
            .tiled = true};
}

static TexelTarget MaterialTarget(u32 width, u32 height) {
    const u64 pitch = (width + 127) / 128 * 128;
    const u64 rows = (height + 63) / 64 * 64;
    return {.address = 0x2'0000'0000,
            .guest_bytes = pitch * rows * 4,
            .bits = 32,
            .samples = 1,
            .levels = 1,
            .layers = 1,
            .depth = 1,
            .color = true,
            .block = false,
            .render_target = true,
            .holds_gpu_data = true};
}

static void TargetRanges() {
    constexpr u32 sizes[][2] = {{1280, 720},  {1920, 1080}, {2560, 1440},
                                {3840, 2160}, {2560, 1080}, {3440, 1440}};
    for (const auto& size : sizes) {
        const TexelTarget target = MaterialTarget(size[0], size[1]);
        const u64 end = target.address + target.guest_bytes;
        CHECK(CheckTexel(target, target.address) == TexelRefusal::None);
        CHECK(CheckTexel(target, end - 4) == TexelRefusal::None);
        CHECK(CheckTexel(target, end) == TexelRefusal::NotTarget);
        CHECK(CheckTexel(target, end - 2) == TexelRefusal::NotTarget);
        CHECK(CheckTexel(target, target.address - 4) == TexelRefusal::NotTarget);
        CHECK(CheckTexel(target, target.address + 6) == TexelRefusal::Layout);
    }
}

static void TargetKinds() {
    const TexelTarget good = MaterialTarget(1920, 1080);
    const u64 source = good.address + 0x1234 * 4;
    const auto refusal = [&](auto change) {
        TexelTarget target = good;
        change(target);
        return CheckTexel(target, source);
    };
    CHECK(CheckTexel(good, source) == TexelRefusal::None);
    CHECK(refusal([](TexelTarget& t) { t.render_target = false; }) == TexelRefusal::NotTarget);
    CHECK(refusal([](TexelTarget& t) { t.color = false; }) == TexelRefusal::NotTarget);
    CHECK(refusal([](TexelTarget& t) { t.holds_gpu_data = false; }) == TexelRefusal::Stale);
    CHECK(refusal([](TexelTarget& t) { t.block = true; }) == TexelRefusal::Layout);
    CHECK(refusal([](TexelTarget& t) { t.bits = 64; }) == TexelRefusal::Layout);
    CHECK(refusal([](TexelTarget& t) { t.bits = 16; }) == TexelRefusal::Layout);
    CHECK(refusal([](TexelTarget& t) { t.samples = 4; }) == TexelRefusal::Layout);
    CHECK(refusal([](TexelTarget& t) { t.levels = 2; }) == TexelRefusal::Layout);
    CHECK(refusal([](TexelTarget& t) { t.layers = 6; }) == TexelRefusal::Layout);
    CHECK(refusal([](TexelTarget& t) { t.depth = 4; }) == TexelRefusal::Layout);
}

// Orders are the texture cache's write counter: memory reused by a render target keeps the old buffer marks.
static void Ownership() {
    constexpr u64 gameplay_write = 100, map_draw = 5000;
    CHECK(TargetOwnsTexel(false, map_draw, 0));
    CHECK(TargetOwnsTexel(true, map_draw, 0));
    CHECK(TargetOwnsTexel(true, map_draw, gameplay_write));
    CHECK(!TargetOwnsTexel(true, map_draw, map_draw + 1));
    CHECK(!TargetOwnsTexel(true, 0, gameplay_write));
    CHECK(!TargetOwnsTexel(true, 0, 0));
}

// A 720p map after gameplay: an older half-size target shares the address and buffer marks remain.
static void Reuse() {
    const TexelTarget map = MaterialTarget(1280, 720);
    TexelTarget gameplay = MaterialTarget(640, 360);
    const u64 shared = map.address + 0x100 * 4;
    const u64 beyond = map.address + gameplay.guest_bytes + 0x100 * 4;
    constexpr u64 gameplay_draw = 40, gameplay_write = 100, map_draw = 5000;

    CHECK(CheckTexel(gameplay, shared) == TexelRefusal::None);
    CHECK(CheckTexel(gameplay, beyond) == TexelRefusal::NotTarget);
    CHECK(PreferTexelTarget(map_draw, TexelRefusal::None, gameplay_draw, TexelRefusal::None));
    CHECK(!PreferTexelTarget(gameplay_draw, TexelRefusal::None, map_draw, TexelRefusal::None));
    CHECK(TargetOwnsTexel(true, map_draw, gameplay_write));

    // The newest target decides even when it cannot be read: an older one never answers for it.
    CHECK(PreferTexelTarget(map_draw, TexelRefusal::Stale, gameplay_draw, TexelRefusal::None));
    CHECK(!PreferTexelTarget(gameplay_draw, TexelRefusal::None, map_draw, TexelRefusal::Stale));
    CHECK(PreferTexelTarget(0, TexelRefusal::None, 0, TexelRefusal::Stale));
    CHECK(!PreferTexelTarget(0, TexelRefusal::Stale, 0, TexelRefusal::None));
}

static void GuestAddresses() {
    for (const GuestRead& read : guest_reads) {
        const auto found = LocateTexel(Surface(read.tile_mode, read.pitch, read.rows), read.offset);
        CHECK(found && found->x == read.x && found->y == read.y);
    }
}

static void RoundTrip(const TexelSurface& surface, u32 step) {
    const OpenGL::SurfaceTiler tiler{surface.tiling, surface.pitch, surface.rows};
    u32 wrong = 0;
    for (u64 i = 0; i < u64{surface.pitch} * surface.rows; i += step) {
        const u32 x = u32(i % surface.pitch), y = u32(i / surface.pitch);
        const auto found = LocateTexel(surface, tiler.Address(x, y, 0));
        wrong += !found || found->x != x || found->y != y;
    }
    CHECK(wrong == 0);
}

static void Layouts() {
    for (const u32 mode : {u32(TileMode::Thin2DThin), u32(TileMode::Display2DThin), u32(TileMode::Thin1DThin)}) {
        RoundTrip(Surface(mode, 1280, 768), 7);
        RoundTrip(Surface(mode, 2560, 1472), 61);
    }
    const auto [width, height] = GetMacroTileExtents(TileMode::Thin2DThin, 32, 1, true);
    const u32 pitch = (1920 + width - 1) / width * width, rows = (1080 + height - 1) / height * height;
    RoundTrip(Surface(u32(TileMode::Thin2DThin), pitch, rows, true), 13);
    RoundTrip(Surface(u32(TileMode::Thin2DThin), pitch, rows, true, 5), 13);
    CHECK(!LocateTexel(Surface(u32(TileMode::Thin2DThin), pitch + 8, rows, true), 0));

    const TexelSurface surface = Surface(u32(TileMode::Thin2DThin), 1280, 768);
    const OpenGL::SurfaceTiler tiler{surface.tiling, 1280, 768};
    // The allocation pads 720 rows to 768: those elements are located, and are outside the image.
    const auto padding = LocateTexel(surface, tiler.Address(10, 760, 0));
    CHECK(padding && padding->y == 760);
    CHECK(!LocateTexel(surface, 1280ull * 768 * 4));
    CHECK(!LocateTexel(surface, 6));

    TexelSurface linear = surface;
    linear.tiled = false;
    const auto found = LocateTexel(linear, (1280ull * 300 + 17) * 4);
    CHECK(found && found->x == 17 && found->y == 300);
}

int main() {
    TargetRanges();
    TargetKinds();
    Ownership();
    Reuse();
    GuestAddresses();
    Layouts();
    std::printf("texel readback: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
