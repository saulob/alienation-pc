// Issue #13: a page holds bytes of the game's CPU and of its GPU at the same time. Whatever each of them writes, both see
// every byte in the order the game wrote it, with and without the copies made ahead of guest writes. The bytes that are
// right come from a plain array the machine applies every event to (issue13_machine.cpp), not from the code under test.
#include <algorithm>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "issue13_machine.h"

using namespace Issue13;

namespace {

constexpr u64 Page = 0x1000;
constexpr u64 Border = 0x100000; // between two arenas and two tracked regions, in the middle of the world

void SmallWrite(World& w, u64 at, u64 size) {
    w.GpuWrite(0x4000, Pattern(2 * Page, 1));
    w.Submit();
    w.Store(at, Pattern(size, 2));
    w.GpuRead(0x4000, 2 * Page);
    w.GpuWrite(0x4000, Pattern(2 * Page, 3));
    w.Bulk(at, Pattern(size, 4));
    w.GpuRead(0x4000, 64);
}

void RandomPlay(World& w, u64 seed, u32 steps) {
    Random random{seed};
    for (u32 i = 0; i < steps; ++i) {
        const u32 what = random.Below(24);
        const u64 around = Border - 4 * Page + random.Below(8 * Page);
        const u64 at = random.Below(4) == 0 ? u64{random.Below(8 * Page)} : around;
        const u64 word = at / 4 * 4;
        const u64 size = 1 + random.Below(300);
        if (what < 5) {
            w.GpuWrite(word, Pattern(size / 4 * 4 + 4, i));
        } else if (what < 6) {
            w.GpuWrite(at / 256 * 256 + 64, Pattern(32, i), {at / 256 * 256, 6000});
        } else if (what < 7) {
            w.GpuAdd(word, i);
        } else if (what < 10) {
            w.Bulk(at, Pattern(size, i));
        } else if (what < 11) {
            w.Bulk(at / Page * Page, Pattern(Page, i));
        } else if (what < 12) {
            w.BulkSet(at, 0x5A, size * 20);
        } else if (what < 13) {
            w.SyncRead(at, size);
            w.BulkMove(at + 40, at, size);
        } else if (what < 16) {
            w.Store(at, Pattern(1 + size % 32, i));
        } else if (what < 17) {
            w.GpuRead(at, size);
        } else if (what < 18) {
            w.DmaFill(word, i, 64);
        } else if (what < 19) {
            w.DmaCopy(word, 0x20000 + word % 0x1000, 64);
        } else if (what < 20) {
            w.SyncRead(at, size);
        } else if (what < 21) {
            w.GpuWriteArgs(word, {i, 1, 1});
        } else if (what < 22) {
            w.SubmitEarly();
        } else if (what < 23) {
            w.Submit();
            w.RunGpu(random.Below(3));
        } else {
            w.Poll();
            w.RunPriorityOperations();
        }
    }
}

const Scenario Scenarios[] = {
    {"1 a page only the CPU uses",
     [](World& w) {
         w.Store(0x3000, Pattern(8, 1));
         w.Bulk(0x3100, Pattern(64, 2));
         w.GpuRead(0x3000, Page);
         w.Store(0x3004, Pattern(8, 3));
         w.GpuRead(0x3000, 32 * Page);
         w.Store(0x3008, Pattern(8, 4));
     }},
    {"2 a page only the GPU uses",
     [](World& w) {
         w.GpuWrite(0x3000, Pattern(256, 1));
         w.GpuAdd(0x3000, 5);
         w.Submit();
         w.GpuWrite(0x3080, Pattern(16, 2));
         w.GpuAdd(0x3080, 7);
         w.GpuRead(0x3000, Page);
     }},
    {"3 a page both use",
     [](World& w) {
         w.GpuWrite(0x3000, Pattern(64, 1));
         w.Submit();
         w.Store(0x3800, Pattern(8, 2));
         w.GpuRead(0x3000, Page);
         w.SyncRead(0x3000, Page);
     }},
    {"4 a guest write of 1 byte", [](World& w) { SmallWrite(w, 0x4123, 1); }},
    {"5 a guest write of 2 bytes", [](World& w) { SmallWrite(w, 0x4124, 2); }},
    {"6 a guest write of 4 bytes", [](World& w) { SmallWrite(w, 0x4128, 4); }},
    {"7 a guest write of 8 bytes", [](World& w) { SmallWrite(w, 0x4130, 8); }},
    {"8 a guest vector write", [](World& w) { SmallWrite(w, 0x4141, 32); }},
    {"9 the first byte of a page", [](World& w) { SmallWrite(w, 0x5000, 1); }},
    {"10 the last byte of a page", [](World& w) { SmallWrite(w, 0x4FFF, 1); }},
    {"11 a guest write across two pages",
     [](World& w) {
         SmallWrite(w, 0x4FFC, 8);
         w.GpuWrite(0x9000, Pattern(16, 5));
         w.Submit();
         w.Store(0x8FFD, Pattern(8, 6));
         w.Store(0x9FFE, Pattern(16, 7));
         w.GpuRead(0x8000, 3 * Page);
     }},
    {"12 a whole aligned page",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(Page, 1));
         w.Submit();
         w.Bulk(0x4000, Pattern(Page, 2));
         w.GpuRead(0x4000, Page);
     }},
    {"13 a page's worth of bytes that starts within one",
     [](World& w) {
         w.GpuWrite(0x3000, Pattern(3 * Page, 1));
         w.Submit();
         w.Bulk(0x3F80, Pattern(Page + 0x100, 2));
         w.GpuRead(0x3000, 3 * Page);
     }},
    {"14 several pages",
     [](World& w) {
         w.GpuWrite(0x3100, Pattern(64, 1));
         w.GpuWrite(0x5000, Pattern(Page, 2));
         w.GpuWrite(0x7FF0, Pattern(32, 3));
         w.Submit();
         w.Bulk(0x3800, Pattern(5 * Page, 4));
         w.GpuRead(0x3000, 6 * Page);
         w.BulkSet(0x3110, 0x77, 4 * Page);
     }},
    {"15 a guest write that replaces everything the GPU wrote",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(Page, 1));
         w.Submit();
         const Count before = w.count;
         w.Bulk(0x4000, Pattern(Page, 2));
         w.Expect(w.count.waits == before.waits, "the guest waits for bytes it replaces");
         w.RunGpu();
         w.Poll();
     }},
    {"16 a guest write over a part of what the GPU wrote",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(256, 1));
         w.Submit();
         w.Bulk(0x4040, Pattern(128, 2));
         w.RunGpu();
         w.Poll();
         w.GpuRead(0x4000, 256);
         w.GpuWrite(0x4080, Pattern(256, 3));
         w.Store(0x4100, Pattern(32, 4));
     }},
    {"17 read, change and write",
     [](World& w) {
         w.GpuWrite(0x4000, BytesOf(u32{40}));
         w.Submit();
         w.SyncRead(0x4000, 4);
         w.Store(0x4000, BytesOf(w.Peek(0x4000) + 1));
         w.GpuAdd(0x4000, 1);
         w.SyncRead(0x4000, 4);
         w.Expect(w.Peek(0x4000) == 42, "an increment is lost");
     }},
    {"18 a guest read after a GPU write",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(64, 1));
         w.Submit();
         w.SyncRead(0x4000, 64);
         w.GpuWrite(0x4020, Pattern(64, 2));
         w.SyncRead(0x4000, 128);
     }},
    {"19 a guest write after a GPU write",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(64, 1));
         w.Submit();
         w.Store(0x4010, Pattern(8, 2));
         w.GpuWrite(0x4040, Pattern(64, 3));
         w.Store(0x4050, Pattern(8, 4));
         w.GpuRead(0x4000, 128);
     }},
    {"20 a GPU write after a guest write",
     [](World& w) {
         w.Store(0x4000, Pattern(64, 1));
         w.GpuWrite(0x4010, Pattern(16, 2));
         w.Bulk(0x4100, Pattern(64, 3));
         w.GpuWrite(0x4110, Pattern(16, 4));
         w.GpuRead(0x4000, Page);
     }},
    {"21 CPU and GPU take turns",
     [](World& w) {
         for (u32 i = 0; i < 12; ++i) {
             w.GpuWrite(0x4000 + 4 * i, Pattern(64, i));
             w.Submit();
             if (i % 2 == 0) {
                 w.Bulk(0x4010 + 4 * i, Pattern(24, i + 50));
             } else {
                 w.Store(0x4010 + 4 * i, Pattern(24, i + 90));
             }
             w.RunGpu(1);
         }
     }},
    {"22 a guest write of the bytes it wrote before the GPU",
     [](World& w) {
         w.Bulk(0x4000, Pattern(64, 5));
         w.GpuWrite(0x4000, Pattern(64, 6));
         w.Bulk(0x4000, Pattern(64, 5));
         w.GpuRead(0x4000, 64);
         w.GpuWrite(0x4000, Pattern(64, 6));
         w.Submit();
         w.Store(0x4000, Pattern(64, 5));
         w.GpuRead(0x4000, 64);
     }},
    {"23 different bytes of one page",
     [](World& w) {
         for (u32 i = 0; i < 40; ++i) {
             w.GpuWrite(0x4000 + 16 * i, Pattern(4, i));
             w.Store(0x4004 + 16 * i, Pattern(4, i + 100));
             w.Bulk(0x4008 + 16 * i, Pattern(8, i + 200));
             if (i % 7 == 6) {
                 w.Submit();
                 w.RunGpu(1);
             }
         }
         w.GpuRead(0x4000, Page);
     }},
    {"24 guest writes over each other",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(512, 1));
         w.Submit();
         w.Bulk(0x4000, Pattern(64, 2));
         w.Bulk(0x4020, Pattern(64, 3));
         w.Bulk(0x4010, Pattern(32, 4));
         w.BulkMove(0x4030, 0x4010, 64);
         w.BulkMove(0x4000, 0x4010, 64);
         w.GpuRead(0x4000, 512);
     }},
    {"25 one guest write after the other",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(2 * Page, 1));
         w.Submit();
         for (u32 i = 0; i < 100; ++i) {
             w.Bulk(0x4000 + 64 * i, Pattern(64, i));
         }
         w.GpuRead(0x4000, 2 * Page);
     }},
    {"26 a guest write while an upload is under way",
     [](World& w) {
         w.Store(0x4000, Pattern(64, 1));
         w.GpuRead(0x0, 0x10000);
         w.Store(0x4020, Pattern(64, 2));
         w.GpuRead(0x4000, 256);
         w.Bulk(0x4040, Pattern(64, 3));
         w.GpuRead(0x0, 0x10000);
     }},
    {"27 a guest write while a copy from the GPU is under way",
     [](World& w) {
         w.GpuRead(0x0, 0x10000);
         w.GpuWrite(0x4000, Pattern(64, 1));
         w.GpuWrite(0x6000, Pattern(64, 2));
         w.Submit();
         w.while_waiting = [&w] { w.Store(0x5000, Pattern(64, 3)); };
         w.Store(0x4020, Pattern(8, 4));
         w.Bulk(0x6020, Pattern(8, 5));
         w.GpuRead(0x4000, 3 * Page);
     }},
    {"28 a guest write after a copy from the GPU has landed",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(64, 1));
         w.Submit();
         w.RunGpu();
         w.Poll();
         w.Store(0x4020, Pattern(8, 2));
         w.GpuRead(0x4000, 64);
         w.Bulk(0x4030, Pattern(8, 3));
     }},
    {"29 an old copy from the GPU",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(256, 1));
         w.Submit();
         w.GpuWrite(0x4040, Pattern(64, 2));
         w.RunGpu(1);
         w.Poll();
         w.SyncRead(0x4000, 256);
     }},
    {"30 memory used again for something else",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(2 * Page, 1));
         w.Submit();
         w.Remap(0x4000, 2 * Page, 7);
         w.RunGpu();
         w.Poll();
         w.Store(0x4100, Pattern(8, 2));
         w.GpuRead(0x4000, 2 * Page);
         w.GpuWrite(0x4200, Pattern(8, 3));
     }},
    {"31 unmapped with everything under way and mapped again",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(256, 1));
         w.GpuWriteArgs(0x5000, {1, 2, 3});
         w.Submit();
         w.Bulk(0x4040, Pattern(64, 2));
         w.GpuWrite(0x4800, Pattern(64, 3));
         w.Remap(0x4000, 2 * Page, 9);
         w.RunGpu();
         w.RunPriorityOperations();
         w.CheckGuest();
         w.GpuRead(0x4000, 2 * Page);
     }},
    {"32 the same bytes through overlapping bindings",
     [](World& w) {
         w.GpuWrite(0x4100, Pattern(16, 1), {0x4000, 0x800});
         w.GpuWrite(0x4200, Pattern(16, 2), {0x4180, 0x2000});
         w.Submit();
         w.Bulk(0x4140, Pattern(0x100, 3));
         w.GpuWrite(0x4150, Pattern(16, 4), {0x4100, 0x100});
         w.Store(0x4160, Pattern(16, 5));
         w.GpuRead(0x4000, 0x800);
     }},
    {"33 bytes on both sides of an arena's end",
     [](World& w) {
         w.GpuWrite(Border - 0x100, Pattern(0x200, 1));
         w.Submit();
         w.Store(Border - 4, Pattern(8, 2));
         w.GpuWrite(Border - 0x40, Pattern(0x80, 3));
         w.Bulk(Border - 0x20, Pattern(0x40, 4));
         w.GpuRead(Border - 0x100, 0x200);
         w.SyncRead(Border - 0x100, 0x200);
     }},
    {"34 arenas that become one while copies are under way",
     [](World& w) {
         w.GpuWrite(Border - Page, Pattern(256, 1));
         w.GpuWrite(Border, Pattern(256, 2));
         w.Submit();
         w.Bulk(Border + 0x40, Pattern(64, 3));
         w.GpuRead(Border - 0x8000, 0x10000);
         w.GpuWrite(Border + 0x80, Pattern(64, 4));
         w.RunGpu(1);
         w.Poll();
         w.Store(Border - Page + 16, Pattern(8, 5));
         w.SyncRead(Border - Page, 2 * Page);
     }},
    {"35 and 36 the same bytes through arenas of every kind",
     [](World& w) {
         w.GpuWrite(Border - 0x40, Pattern(64, 1));
         w.GpuRead(Border - 0x8000, 0x10000);
         w.GpuWrite(Border - 0x20, Pattern(64, 2));
         w.Submit();
         w.GpuWrite(Border + 0x80000, Pattern(64, 3));
         w.GpuWrite(Border - 0x80000, Pattern(64, 4));
         w.Bulk(Border - 0x10, Pattern(32, 5));
         w.GpuRead(Border - 0x40, 0x100);
         w.Store(Border + 0x80010, Pattern(8, 6));
     }},
    {"37 no memory for a copy",
     [](World& w) {
         w.staging_pool.refuse_deferred = true;
         w.GpuWrite(0x4000, Pattern(256, 1));
         w.Submit();
         w.Store(0x4040, Pattern(8, 2));
         w.GpuWrite(0x4000, Pattern(32, 3));
         w.Bulk(0x4060, Pattern(8, 4));
         w.SyncRead(0x4000, 256);
         w.staging_pool.refuse_deferred = false;
         w.GpuWrite(0x4080, Pattern(32, 5));
         w.memory.refuse_next = w.options.ahead;
         w.Bulk(0x4090, Pattern(32, 6));
     }},
    {"38 ranges without a byte",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(64, 1));
         w.Submit();
         w.Expect(!w.renderer->GuestBulkWrite(w.At(0x4000), nullptr, 1, 0), "an empty write is taken");
         w.Expect(!w.renderer->ReadMemory(w.At(0x4000), 0), "an empty read is taken");
         w.Expect(!w.renderer->IsGpuModified(w.At(0x4000), 0), "an empty range is the GPU's");
         w.SyncRead(0x4000, 64);
     }},
    {"39 ranges past the end of all addresses",
     [](World& w) {
         constexpr u64 Last = ~u64{0};
         w.GpuWrite(0x4000, Pattern(64, 1));
         w.Expect(!w.renderer->GuestBulkWrite(Last - 100, nullptr, 1, 4096), "a write past the end is taken");
         w.Expect(!w.renderer->OnWriteFault(Last - 3), "a fault past the end is taken");
         w.Expect(!w.renderer->ReadMemory(Last - 100, 4096), "a read past the end is taken");
         w.Expect(!w.renderer->OnWriteFault(8), "a fault outside the game's memory is taken");
     }},
    {"40 the device is lost",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(256, 1));
         w.GpuWriteArgs(0x6000, {1, 2, 3});
         w.Submit();
         w.device_lost = true;
         w.Store(0x4800, Pattern(8, 2));
         w.Bulk(0x4900, Pattern(64, 3));
         w.Submit();
         w.Bulk(0x4940, Pattern(64, 4));
         w.Poll();
         w.RunPriorityOperations();
     }},
    {"40 the game is closed with everything under way",
     [](World& w) {
         w.GpuWrite(0x4000, Pattern(256, 1));
         w.GpuWriteArgs(0x6000, {1, 2, 3});
         w.Submit();
         w.GpuWrite(0x4000, Pattern(16, 2));
         w.Bulk(0x4800, Pattern(8, 3));
         w.closing = true;
     }},

    // The change a player proposed for this issue forgets a page's GPU data when the guest writes to the page.
    {"a guest write next to GPU data leaves that data alone",
     [](World& w) {
         w.GpuWrite(0x3100, Pattern(64, 1));
         w.Submit();
         w.Store(0x3800, Pattern(8, 2));
         w.SyncRead(0x3100, 64);
         w.GpuRead(0x3000, Page);
     }},
    {"dispatch arguments, a counter and plain data in one page",
     [](World& w) {
         w.Store(0x5100, BytesOf(u32{10}));
         w.GpuWriteArgs(0x5000, {4, 1, 1});
         w.GpuAdd(0x5100, 1);
         w.Submit();
         w.Store(0x5200, Pattern(8, 1));
         w.GpuAdd(0x5100, 1);
         w.GpuRead(0x5000, Page);
         w.SyncRead(0x5000, Page);
         w.Expect(w.Peek(0x5100) == 12, "the counter misses an increment");
         w.Expect(w.Peek(0x5000) == 4, "the arguments are gone");
     }},

    // What keeps the particle effects right (issues #11, #23, #25 and #26).
    {"a GPU counter beside a field the game keeps writing",
     [](World& w) {
         w.Store(0x5000, BytesOf(u32{0}));
         for (u32 i = 0; i < 30; ++i) {
             w.GpuAdd(0x5000, 1);
             w.Bulk(0x5010, Pattern(48, i));
             w.Store(0x5040, BytesOf(i));
             w.Submit();
             w.RunGpu(i % 3);
             w.Poll();
         }
         w.SyncRead(0x5000, 4);
         w.Expect(w.Peek(0x5000) == 30, "the counter misses an increment");
     }},
    {"the game reads the arguments the GPU wrote without telling anyone",
     [](World& w) {
         w.GpuWriteArgs(0x7000, {9, 1, 1});
         w.Submit();
         w.RunGpu();
         w.RunPriorityOperations();
         w.Expect(w.Peek(0x7000) == 9, "the game never sees the arguments");
     }},
    {"a guest memcpy over arguments on their way back",
     [](World& w) {
         w.GpuWriteArgs(0x7000, {9, 1, 1});
         w.Submit();
         w.Bulk(0x7000, Pattern(12, 1));
         w.RunGpu();
         w.RunPriorityOperations();
         w.CheckGuest();
     }},
    {"a guest store over arguments on their way back",
     [](World& w) {
         w.GpuWriteArgs(0x7000, {9, 1, 1});
         w.Submit();
         w.RunGpu();
         w.Poll();
         w.Store(0x7000, Pattern(12, 1));
         w.RunPriorityOperations();
         w.CheckGuest();
     }},
    {"DMA over memory an upload has yet to read",
     [](World& w) {
         w.Store(0x9000, Pattern(64, 1));
         w.GpuRead(0x9000, 64);
         w.DmaFill(0x9000, 0x11223344, 64);
         w.GpuRead(0x9000, 64);
         w.DmaCopy(0x9000, 0xA000, 64);
         w.GpuRead(0x9000, 64);
     }},
    {"a small buffer with a GPU write recorded before it is bound",
     [](World& w) {
         w.Store(0x9000, Pattern(128, 1));
         w.GpuRead(0x9000, 128);
         w.GpuWrite(0x9020, Pattern(32, 2));
         w.GpuRead(0x9000, 128);
         w.Bulk(0x9040, Pattern(16, 3));
         w.GpuRead(0x9000, 128);
     }},

    // Several GPU ranges behind one page, one download, one mapping: each of them counts.
    {"several GPU ranges in every page one read brings back",
     [](World& w) {
         for (u32 i = 0; i < 45; ++i) {
             w.GpuWrite(0x10000 + i * 7 % 9 * Page + i * 3 % 5 * 0x200, Pattern(16, i));
         }
         w.Submit();
         w.SyncRead(0x10000, 9 * Page);
         w.GpuRead(0x10000, 9 * Page);
     }},
    {"one GPU write over many others",
     [](World& w) {
         for (u32 i = 0; i < 20; ++i) {
             w.GpuWrite(0x10000 + i * 7 % 20 * 0x200, Pattern(32, i));
         }
         w.GpuWrite(0x10110, Pattern(0x2000, 30));
         w.Submit();
         w.Store(0x10100, Pattern(8, 31));
         w.SyncRead(0x10000, 4 * Page);
         w.Bulk(0x10200, Pattern(0x1800, 32));
         w.GpuRead(0x10000, 4 * Page);
     }},
    {"pages at the ends of the tracker's words and regions",
     [](World& w) {
         for (const u32 page : {0, 1, 30, 31, 32, 33, 62, 63, 64, 65, 127, 128}) {
             w.GpuWrite(Border + page * Page, Pattern(64, page));
             w.GpuWrite(Border - (page + 1) * Page + 0xF00, Pattern(256, page + 1));
             w.GpuWrite(Border + page * Page + 0x800, Pattern(64, page + 2));
         }
         w.Submit();
         for (const u32 page : {0, 31, 32, 63, 64, 128}) {
             w.Store(Border + page * Page + 0x400, Pattern(8, page));
             w.Bulk(Border - (page + 1) * Page + 0x100, Pattern(48, page));
         }
         w.GpuRead(Border - 130 * Page, 260 * Page);
         w.SyncRead(Border - 130 * Page, 260 * Page);
     }},
    {"memory mapped in several pieces and unmapped in one",
     [](World& w) {
         w.OnGpuThread([&] {
             for (const u64 hole : {0x10000, 0x30000, 0x50000}) {
                 w.renderer->Unmap(w.At(hole), 0x10000);
             }
             w.renderer->Unmap(w.At(0x8000), 0x60000);
             for (const u64 at : {0x8000, 0x20000, 0x40000, 0x60000}) {
                 w.Expect(!w.renderer->IsMapped(w.At(at), Page), "unmapped memory stays mapped");
             }
             w.Expect(w.renderer->IsMapped(w.At(0x0), 0x8000), "memory before the range is unmapped");
             w.Expect(w.renderer->IsMapped(w.At(0x68000), 0x10000), "memory after the range is unmapped");
             w.renderer->Map(w.At(0x8000), 0x60000);
         });
     }},
    {"memory mapped in one piece over several",
     [](World& w) {
         w.OnGpuThread([&] {
             for (const u64 hole : {0x10000, 0x30000, 0x50000}) {
                 w.renderer->Unmap(w.At(hole), 0x10000);
             }
             w.renderer->Map(w.At(0x18000), 0x48000);
             w.renderer->Map(w.At(0x10000), 0x8000);
             w.Expect(w.renderer->IsMapped(w.At(0x0), w.options.bytes), "mapped memory is not mapped");
         });
     }},

    // What the copies made ahead could get wrong, each on its own.
    {"a guest memcpy beside GPU data reaches the GPU before it reads",
     [](World& w) {
         w.GpuWrite(0x3000, Pattern(64, 1));
         w.Submit();
         w.Bulk(0x3800, Pattern(64, 2));
         w.GpuRead(0x3800, 64);
     }},
    {"a guest memcpy beside GPU data nobody copied yet",
     [](World& w) {
         w.GpuWrite(0x3000, Pattern(64, 1));
         w.Bulk(0x3800, Pattern(64, 2));
         w.GpuRead(0x3800, 64);
         w.SyncRead(0x3000, 64);
     }},
    {"a guest memcpy over GPU data that is being copied",
     [](World& w) {
         w.GpuWrite(0x3000, Pattern(256, 1));
         w.Submit();
         w.Bulk(0x3010, Pattern(16, 2));
         w.RunGpu();
         w.Poll();
         w.CheckGuest();
     }},
    {"a guest memcpy over a whole page that is being copied",
     [](World& w) {
         w.GpuWrite(0x3000, Pattern(Page, 1));
         w.Submit();
         w.Bulk(0x3000, Pattern(Page, 2));
         w.RunGpu();
         w.Poll();
         w.CheckGuest();
     }},
    {"a guest store after a big read brought the page back",
     [](World& w) {
         w.GpuWrite(0x3000, Pattern(256, 1));
         w.Submit();
         w.SyncRead(0x0, w.options.bytes);
         w.Store(0x3010, Pattern(16, 2));
         w.Poll();
         w.CheckGuest();
     }},
    {"a guest store in the page after GPU data that is being copied",
     [](World& w) {
         w.GpuRead(0x0, 0x10000);
         w.GpuWrite(0x3000, Pattern(64, 1));
         w.Submit();
         w.Store(0x4000, Pattern(64, 2));
         w.RunGpu();
         w.Poll();
         w.CheckGuest();
     }},
    {"the GPU writes again before its first copy lands",
     [](World& w) {
         w.GpuWrite(0x3000, Pattern(64, 1));
         w.Submit();
         w.GpuWrite(0x3000, Pattern(64, 2));
         w.RunGpu(1);
         w.Poll();
         w.SyncRead(0x3000, 64);
     }},
    {"a copy lands on a page with newer GPU data elsewhere",
     [](World& w) {
         w.GpuWrite(0x3000, Pattern(64, 1));
         w.Submit();
         w.GpuWrite(0x3400, Pattern(64, 2));
         w.RunGpu(1);
         w.Poll();
         w.Store(0x3800, Pattern(8, 3));
         w.GpuRead(0x3000, Page);
     }},
    {"a guest store that opens the pages around it",
     [](World& w) {
         w.GpuRead(0x0, 0x10000);
         w.GpuWrite(0x3000, Pattern(64, 1));
         w.Store(0x5000, Pattern(8, 2));
         w.GpuRead(0x3000, 64);
     }},
};

const CounterProof Proofs[] = {
    {"guest-write-discards-the-page", "a guest write next to GPU data leaves that data alone", "at 0x3100"},
    {"guest-write-never-uploaded", "a guest memcpy beside GPU data reaches the GPU before it reads", "the GPU reads"},
    {"guest-write-uploaded-after-the-gpu-read", "a guest memcpy beside GPU data reaches the GPU before it reads",
     "the GPU reads"},
    {"last-byte-not-uploaded", "a guest memcpy beside GPU data reaches the GPU before it reads",
     "at 0x383f, 1 wrong bytes"},
    {"small-write-taken-for-a-whole-page", "a guest memcpy beside GPU data nobody copied yet", "the guest reads"},
    {"copy-lands-over-a-guest-write", "a guest memcpy over GPU data that is being copied", "the guest has"},
    {"copy-lands-over-a-replaced-page", "a guest memcpy over a whole page that is being copied", "the guest has"},
    {"copy-lands-over-a-downloaded-page", "a guest store after a big read brought the page back", "the guest has"},
    {"neighbour-page-copied-too", "a guest store in the page after GPU data that is being copied", "at 0x4000"},
    {"bytes-like-the-guests-own-taken-for-no-write", "22 a guest write of the bytes it wrote before the GPU",
     "the GPU reads"},
    {"arguments-copy-lands-over-a-guest-memcpy", "a guest memcpy over arguments on their way back", "at 0x7000"},
    {"arguments-copy-lands-over-a-guest-store", "a guest store over arguments on their way back", "at 0x7000"},
    {"arguments-never-reach-the-guest", "the game reads the arguments the GPU wrote without telling anyone",
     "the game never sees the arguments"},
    {"dma-does-not-wait-for-uploads", "DMA over memory an upload has yet to read", "the GPU reads"},
    {"gpu-write-leaves-older-copies", "the GPU writes again before its first copy lands", "the guest reads"},
    {"page-given-back-with-gpu-bytes", "a copy lands on a page with newer GPU data elsewhere", "at 0x3400"},
    {"fault-window-takes-gpu-pages", "a guest store that opens the pages around it", "at 0x3000"},
    {"range-search-stops-at-the-first-one", "several GPU ranges in every page one read brings back", "the guest reads"},
    {"range-removal-stops-at-the-first-one", "memory mapped in several pieces and unmapped in one",
     "unmapped memory stays mapped"},
    {"added-range-leaves-others-under-it", "memory mapped in one piece over several", "mapped memory is not mapped"},
};

const Options Worlds[] = {
    {.sparse = true, .ahead = false},  {.sparse = true, .ahead = true},  {.sparse = true, .ahead = true, .hot = true},
    {.sparse = false, .ahead = false}, {.sparse = false, .ahead = true}, {.sparse = false, .ahead = true, .hot = true},
};

std::string Describe(const Options& options) {
    return std::string{options.sparse ? "sparse" : "fully resident"} + " arenas, " +
           (options.ahead ? "copies made ahead" : "the way before issue #13") +
           (options.hot ? " in windows guest writes used before" : "");
}

// ---- the address ranges and page bits all of it rests on

using Runs = std::vector<std::pair<u64, u64>>;

Runs RunsOf(const std::vector<bool>& bits, u64 from, u64 to) {
    Runs runs;
    for (u64 at = from; at < to; ++at) {
        if (bits[at] && (runs.empty() || runs.back().second != at)) {
            runs.push_back({at, at + 1});
        } else if (bits[at]) {
            runs.back().second = at + 1;
        }
    }
    return runs;
}

// A RangeSet next to one bit for each byte. The first difference is kept.
struct CheckedRanges {
    static constexpr u64 Bytes = 0x800;
    VAddr base;
    VideoCore::RangeSet set{};
    std::vector<bool> bits = std::vector<bool>(Bytes);
    std::string wrong;

    void Add(u64 at, u64 size) {
        set.Add(base + at, size);
        std::fill_n(bits.begin() + at, size, true);
        Compare("Add", at, size);
    }
    void Subtract(u64 at, u64 size) {
        set.Subtract(base + at, size);
        std::fill_n(bits.begin() + at, size, false);
        Compare("Subtract", at, size);
    }
    void Compare(const char* after, u64 at, u64 size) {
        Runs all;
        Runs part;
        Runs gaps;
        set.ForEach([&](VAddr start, VAddr end) { all.push_back({start - base, end - base}); });
        set.ForEachInRange(base + at, size, [&](VAddr start, VAddr end) { part.push_back({start - base, end - base}); });
        set.ForEachNotInRange(base + at, size,
                              [&](VAddr start, u64 bytes) { gaps.push_back({start - base, start - base + bytes}); });
        std::vector<bool> inverse = bits;
        inverse.flip();
        const Runs expected = RunsOf(bits, at, at + size);
        const bool whole = size == 0 || expected == Runs{{at, at + size}};
        if (wrong.empty() && (all != RunsOf(bits, 0, Bytes) || part != expected || gaps != RunsOf(inverse, at, at + size) ||
                              set.Contains(base + at, size) != whole || set.Intersects(base + at, size) == expected.empty())) {
            wrong = std::string{after} + " " + std::to_string(at) + "+" + std::to_string(size) + ": " +
                    std::to_string(all.size()) + " ranges, " + std::to_string(part.size()) + " of them there";
        }
    }
};

void TestRangeSet() {
    // Below 4 GiB, across it and at the end of the addresses the page tracker covers.
    for (const VAddr base : {u64{0x10000}, (u64{1} << 32) - CheckedRanges::Bytes / 2, (u64{1} << 40) - CheckedRanges::Bytes}) {
        const CheckedInput input{"ranges from address " + std::to_string(base)};
        // Every run of neighbours, whatever order they came in: a search may meet any of them first.
        for (const u32 step : {1u, 12u, 5u, 7u}) {
            constexpr u32 Count = 13;
            std::string wrong;
            for (u32 first = 0; first < Count; ++first) {
                for (u32 last = first; last < Count; ++last) {
                    for (const bool add : {false, true}) {
                        CheckedRanges ranges{base};
                        for (u32 i = 0; i < Count; ++i) {
                            ranges.Add(i * step % Count * 64 + 32, 16);
                        }
                        const u64 at = first * 64 + 40;
                        const u64 size = (last - first) * 64 + 4;
                        ranges.Compare("Add", at, size);
                        add ? ranges.Add(at, size) : ranges.Subtract(at, size);
                        wrong = wrong.empty() ? ranges.wrong : wrong;
                    }
                }
            }
            CHECK_SEEN(wrong.empty(), wrong);
        }
        for (u32 seed = 0; seed < 8; ++seed) {
            Random random{seed};
            CheckedRanges ranges{base};
            for (u32 i = 0; i < 1500; ++i) {
                const u64 at = random.Below(CheckedRanges::Bytes);
                const u64 size = std::min<u64>(random.Below(random.Below(8) == 0 ? 700 : 40), CheckedRanges::Bytes - at);
                const u32 what = random.Below(8);
                what < 5 ? ranges.Add(at, size) : what < 7 ? ranges.Subtract(at, size) : ranges.Compare("a look", at, size);
            }
            CHECK_SEEN(ranges.wrong.empty(), ranges.wrong);
        }
    }
    VideoCore::RangeSet set;
    set.Add(0x1000, 0x1000);
    set.Add(~u64{0} - 0xF, 0x20);
    set.Clear();
    CHECK(!set.Intersects(0, ~u64{0}) && !set.Contains(0x1000, 1) && set.Contains(0x1000, 0));
}

void TestPageBits() {
    constexpr u64 Pages = VideoCore::NUM_PAGES_PER_REGION;
    static_assert(Pages == 1024 && sizeof(VAddr) == 8 && sizeof(size_t) == 8);
    std::vector<u64> edges;
    for (const u64 word : {u64{0}, u64{64}, u64{128}, u64{320}, Pages - 64}) {
        for (const u64 bit : {0, 1, 30, 31, 32, 33, 62, 63}) {
            edges.push_back(word + bit);
        }
    }
    edges.push_back(Pages);
    std::string wrong;
    u32 looked_at = 0;
    for (const u64 start : edges) {
        for (const u64 end : edges) {
            if (start >= end) {
                continue;
            }
            VideoCore::RegionBits full;
            full.Fill();
            VideoCore::RegionBits set{};
            set.SetRange(start, end);
            VideoCore::RegionBits hole = full;
            hole.UnsetRange(start, end);
            const VideoCore::RegionBits part{full, start, end};
            std::vector<bool> expected(Pages);
            std::fill(expected.begin() + start, expected.begin() + end, true);
            std::vector<bool> rest = expected;
            rest.flip();
            const auto runs = [](const VideoCore::RegionBits& bits) {
                Runs found;
                for (const auto& [first, last] : bits) {
                    found.push_back({first, last});
                }
                return found;
            };
            const bool right = runs(set) == RunsOf(expected, 0, Pages) && runs(hole) == RunsOf(rest, 0, Pages) &&
                               runs(part) == runs(set) && runs(~hole) == runs(set) && set.LastRange().second == end &&
                               set.AnyInRange(start, start + 1) && set.AnyInRange(end - 1, end) && set.Get(start) &&
                               set.Get(end - 1) && (start == 0 || !set.AnyInRange(0, start)) &&
                               (end == Pages || !set.AnyInRange(end, Pages)) && !hole.AnyInRange(start, end) &&
                               (set | hole) == full && (set & hole).None() && (set ^ full) == hole;
            if (!right && wrong.empty()) {
                wrong = "bits " + std::to_string(start) + " to " + std::to_string(end);
            }
            ++looked_at;
        }
    }
    CHECK_SEEN(wrong.empty(), wrong);
    CHECK(looked_at == edges.size() * (edges.size() - 1) / 2);
}

} // namespace

int main() {
    static_assert(VideoCore::TRACKER_BYTES_PER_PAGE == Page && World::PageBytes == Page);
    TestRangeSet();
    TestPageBits();
    for (const Options& options : Worlds) {
        for (const Scenario& scenario : Scenarios) {
            const CheckedInput input{std::string{scenario.text} + ", " + Describe(options)};
            const std::string wrong = Play(Production, scenario, options);
            CHECK_SEEN(wrong.empty(), wrong);
        }
        for (u32 seed = 0; seed < 40; ++seed) {
            const CheckedInput input{"random events " + std::to_string(seed) + ", " + Describe(options)};
            World world{Production, options};
            if (options.hot) {
                UseWindows(world);
            }
            RandomPlay(world, seed, 400);
            world.Settle();
            CHECK_SEEN(world.Seen().empty(), world.Seen());
        }
    }
    CheckMutants(Scenarios, Proofs);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
