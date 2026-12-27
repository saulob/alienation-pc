// What the logs of six reports of version 0.3.0 say of the draw ticks the GPU had not finished: the compute pipelines
// each tick recorded and the newest 32 of its dispatches, all that version kept. Nothing else of the logs is here.
#pragma once

#include <span>

#include "common/types.h"

namespace BugReports01 {

struct Dispatch {
    u32 cs;
    u16 x, y, z; ///< 0 where the groups came from a buffer: the log does not hold them
};

struct Tick {
    u64 tick;
    u32 compute;
    u32 graphics;
    u32 dispatches;
    std::span<const u32> listed;      ///< in the order of their first use; empty where the log only counts them
    std::span<const Dispatch> newest; ///< in order; what came before them is unknown
};

struct Report {
    const char* id;
    u64 completed; ///< as the wait that met the loss knew it when it began
    u64 waited;
    std::span<const Tick> ticks;
};

inline constexpr u32 Listed_G88X4L_1034667[] = {
    0x91f34366, 0x96ef0032, 0x0f4f28d9, 0x2ece81fc, 0xb0f6c420, 0x99dc323f, 0x70c48c47, 0x4f070cf0, 0xc1505534,
    0x1f91fd43, 0xac5cc9fe, 0x28460670, 0x38a81d4d, 0xd59a98e1, 0x33cee6a1, 0xa54f2e7f, 0x2d04be9f, 0x4855a58e,
    0x3687b8c5, 0x925a52cd,
};
inline constexpr Dispatch Newest_G88X4L_1034667[] = {
    {0x91f34366, 0, 0, 0}, {0x96ef0032, 0, 0, 0}, {0x0f4f28d9, 0, 0, 0}, {0x2ece81fc, 0, 0, 0}, {0xb0f6c420, 0, 0, 0},
    {0x99dc323f, 0, 0, 0}, {0x70c48c47, 0, 0, 0}, {0x4f070cf0, 0, 0, 0}, {0xc1505534, 0, 0, 0}, {0x1f91fd43, 0, 0, 0},
    {0xac5cc9fe, 0, 0, 0}, {0x28460670, 0, 0, 0}, {0x38a81d4d, 0, 0, 0}, {0xd59a98e1, 0, 0, 0}, {0x33cee6a1, 0, 0, 0},
    {0xa54f2e7f, 0, 0, 0}, {0x2d04be9f, 0, 0, 0}, {0x4855a58e, 0, 0, 0}, {0x3687b8c5, 0, 0, 0}, {0x925a52cd, 0, 0, 0},
};
inline constexpr Tick Ticks_G88X4L[] = {
    {1034663, 0, 57, 0, {}, {}},
    {1034664, 0, 0, 0, {}, {}},
    {1034665, 3, 6, 4, {}, {}},
    {1034666, 15, 4, 21, {}, {}},
    {1034667, 20, 0, 20, Listed_G88X4L_1034667, Newest_G88X4L_1034667},
};

inline constexpr u32 Listed_MQ2MMS_94264[] = {
    0x99dc323f, 0x70c48c47, 0x4f070cf0, 0xc1505534, 0x1f91fd43, 0xac5cc9fe, 0x3af9bf92, 0xd4555d2b, 0x752efa32,
    0x28460670, 0x38a81d4d, 0xd59a98e1, 0x33cee6a1, 0xa54f2e7f, 0x2d04be9f, 0x4855a58e,
};
inline constexpr Dispatch Newest_MQ2MMS_94264[] = {
    {0x99dc323f, 0, 0, 0}, {0x70c48c47, 0, 0, 0}, {0x4f070cf0, 0, 0, 0}, {0xc1505534, 0, 0, 0}, {0x1f91fd43, 0, 0, 0},
    {0xac5cc9fe, 0, 0, 0}, {0x3af9bf92, 0, 0, 0}, {0xd4555d2b, 0, 0, 0}, {0x752efa32, 4, 1, 1}, {0x28460670, 0, 0, 0},
    {0x38a81d4d, 0, 0, 0}, {0xd59a98e1, 0, 0, 0}, {0x33cee6a1, 0, 0, 0}, {0xa54f2e7f, 0, 0, 0}, {0x2d04be9f, 0, 0, 0},
    {0x4855a58e, 0, 0, 0},
};
inline constexpr u32 Listed_MQ2MMS_94265[] = {
    0x3687b8c5, 0xc56951eb, 0xc221ffa9, 0x0fbce462, 0xdcb656ec, 0x6609289a, 0x8f454411, 0xe223c94d, 0xfed1ee35,
    0xbccfd160, 0xdfece4bd, 0x49b93f93, 0x04e37d10, 0x81c06f68, 0x64583ba8, 0xab23fca4, 0xfca3a4be, 0xc556e2eb,
    0x475e6361, 0x055d680e, 0xb9e7c3d9, 0x7f5bec6c, 0x39496bff, 0x8c0c9537, 0x2206e97c, 0x3b2a8eaa, 0xc81ff471,
    0x953904f2, 0x43cc381c, 0xe584d546, 0xbc3e6bfd, 0x0c058358, 0x33edd759, 0x7d39f28a, 0x0d17f243, 0x2ec69ddc,
    0xbc42b3b1, 0x2f8831af, 0x75b5dfe2, 0xa7016546, 0xdce0e4cc, 0x808cde2c, 0x4058707d, 0xca67bdea, 0xe63edcc9,
    0x6fea5bcd, 0x2d8c3094, 0x67cb349b, 0xef9e164c, 0xb891e6be, 0x60a4ec9a, 0x1accf5d0, 0x906b74eb, 0xeada5509,
    0xe104cffb, 0x878fd566, 0x5083a5e7, 0x8339f0e9, 0xea920f87, 0xc604e967, 0xab80e7bc, 0xf05de2d5, 0x71a55369,
};
inline constexpr Dispatch Newest_MQ2MMS_94265[] = {
    {0x0c058358, 8, 1, 1}, {0x33edd759, 0, 0, 0}, {0x7d39f28a, 0, 0, 0}, {0x0d17f243, 4, 1, 1}, {0x2ec69ddc, 0, 0, 0},
    {0xbc42b3b1, 0, 0, 0}, {0x2f8831af, 0, 0, 0}, {0x75b5dfe2, 0, 0, 0}, {0xa7016546, 0, 0, 0}, {0xdce0e4cc, 1, 1, 1},
    {0x808cde2c, 0, 0, 0}, {0x4058707d, 0, 0, 0}, {0xca67bdea, 0, 0, 0}, {0xe63edcc9, 16, 1, 1}, {0x6fea5bcd, 0, 0, 0},
    {0x2d8c3094, 0, 0, 0}, {0x67cb349b, 0, 0, 0}, {0xef9e164c, 1, 1, 1}, {0xb891e6be, 0, 0, 0}, {0x60a4ec9a, 0, 0, 0},
    {0x1accf5d0, 0, 0, 0}, {0x906b74eb, 0, 0, 0}, {0xeada5509, 0, 0, 0}, {0xe104cffb, 0, 0, 0}, {0x878fd566, 0, 0, 0},
    {0x5083a5e7, 0, 0, 0}, {0x8339f0e9, 0, 0, 0}, {0xea920f87, 4, 1, 1}, {0xc604e967, 0, 0, 0}, {0xab80e7bc, 0, 0, 0},
    {0xf05de2d5, 0, 0, 0}, {0x71a55369, 1, 1, 1},
};
inline constexpr u32 Listed_MQ2MMS_94266[] = {
    0x341721f8, 0x4836cb72, 0x3c2598f9, 0xd58c6ac9, 0x0efe23b9, 0x6666d476, 0xfe4472eb, 0x24fbfe60, 0xb662691b,
    0x025f2694, 0x82bc38b5, 0xf4b870a4, 0xbe2b001c, 0x87a0da4d, 0x4f5bcce2, 0xfdde2b6e, 0x82db6dc2, 0x77aeb1ae,
    0x774735f8, 0x544bce2c, 0x52dca996, 0x7bc8e177, 0xbcad40d6, 0x7c6165eb,
};
inline constexpr Dispatch Newest_MQ2MMS_94266[] = {
    {0x341721f8, 0, 0, 0}, {0x4836cb72, 16, 1, 1}, {0x3c2598f9, 0, 0, 0}, {0xd58c6ac9, 4, 1, 1}, {0x0efe23b9, 0, 0, 0},
    {0x6666d476, 0, 0, 0}, {0xfe4472eb, 1, 1, 1}, {0x24fbfe60, 0, 0, 0}, {0xb662691b, 0, 0, 0}, {0x025f2694, 1, 1, 1},
    {0x82bc38b5, 4, 1, 1}, {0xf4b870a4, 1, 1, 1}, {0xbe2b001c, 17, 1, 1}, {0x87a0da4d, 1, 1, 1}, {0x4f5bcce2, 64, 1, 1},
    {0xfdde2b6e, 1, 1, 1}, {0x82db6dc2, 1, 1, 1}, {0xfdde2b6e, 1, 1, 1}, {0x77aeb1ae, 1, 1, 1}, {0x774735f8, 1, 1, 1},
    {0x544bce2c, 1, 1, 1}, {0x52dca996, 1, 1, 1}, {0x7bc8e177, 1, 1, 1}, {0xbcad40d6, 1, 1, 1}, {0x7c6165eb, 1, 1, 1},
};
inline constexpr Tick Ticks_MQ2MMS[] = {
    {94264, 16, 0, 16, Listed_MQ2MMS_94264, Newest_MQ2MMS_94264},
    {94265, 63, 0, 64, Listed_MQ2MMS_94265, Newest_MQ2MMS_94265},
    {94266, 24, 0, 25, Listed_MQ2MMS_94266, Newest_MQ2MMS_94266},
};

inline constexpr u32 Listed_UT46H3_1063377[] = {
    0xe688ee6e, 0x2ece81fc, 0x99dc323f, 0x70c48c47, 0x4f070cf0, 0xc1505534, 0x1f91fd43, 0xac5cc9fe, 0x86938184,
    0x3af9bf92, 0xd4555d2b, 0x752efa32, 0x28460670, 0x38a81d4d, 0x6c68a23f, 0xf7fa3ade, 0xd59a98e1, 0x33cee6a1,
    0xa54f2e7f, 0x2d04be9f, 0x4855a58e, 0x3687b8c5, 0x925a52cd, 0x90ed2d0e, 0x6609289a, 0x8f454411, 0xe223c94d,
    0x0b762202, 0xd3a7c64f, 0xfed1ee35, 0xbccfd160, 0xdfece4bd, 0xf1024b45, 0x9fd5ba08, 0x391a9c0b, 0x49b93f93,
    0x04e37d10, 0x81c06f68, 0xab23fca4, 0xfca3a4be, 0xc377afaf, 0x9399c75f, 0x4881466f, 0xc556e2eb, 0x475e6361,
    0x055d680e, 0xb9e7c3d9, 0x793b9aca, 0x02e7cef6, 0x7f5bec6c, 0x39496bff, 0x8c0c9537, 0xc221ffa9, 0x2206e97c,
    0x9e325f12, 0x3b2a8eaa, 0xc81ff471, 0x953904f2, 0x43cc381c, 0xe584d546, 0xbc3e6bfd, 0xdf38e2c4, 0x33edd759,
    0x7d39f28a, 0x0d17f243, 0x2ec69ddc, 0xbc42b3b1, 0x2f8831af, 0x75b5dfe2, 0xa7016546, 0xdce0e4cc, 0x808cde2c,
    0x4058707d, 0xca67bdea, 0xe63edcc9, 0x983cb9a0, 0xb891e6be, 0x60a4ec9a, 0x1accf5d0, 0x906b74eb, 0xeada5509,
    0x199a0f6e, 0xe104cffb, 0x878fd566, 0xa3efa18c, 0xfeeebc9b, 0x5083a5e7, 0x8339f0e9,
};
inline constexpr Dispatch Newest_UT46H3_1063377[] = {
    {0xc81ff471, 0, 0, 0}, {0x953904f2, 4, 1, 1}, {0x43cc381c, 0, 0, 0}, {0xe584d546, 0, 0, 0}, {0xbc3e6bfd, 4, 1, 1},
    {0xdf38e2c4, 0, 0, 0}, {0x33edd759, 0, 0, 0}, {0x7d39f28a, 0, 0, 0}, {0x0d17f243, 4, 1, 1}, {0x2ec69ddc, 0, 0, 0},
    {0xbc42b3b1, 0, 0, 0}, {0x2f8831af, 0, 0, 0}, {0x75b5dfe2, 0, 0, 0}, {0xa7016546, 0, 0, 0}, {0xdce0e4cc, 1, 1, 1},
    {0x808cde2c, 0, 0, 0}, {0x4058707d, 0, 0, 0}, {0xca67bdea, 0, 0, 0}, {0xe63edcc9, 16, 1, 1}, {0x983cb9a0, 0, 0, 0},
    {0xb891e6be, 0, 0, 0}, {0x60a4ec9a, 0, 0, 0}, {0x1accf5d0, 0, 0, 0}, {0x906b74eb, 0, 0, 0}, {0xeada5509, 0, 0, 0},
    {0x199a0f6e, 4, 1, 1}, {0xe104cffb, 0, 0, 0}, {0x878fd566, 0, 0, 0}, {0xa3efa18c, 0, 0, 0}, {0xfeeebc9b, 4, 1, 1},
    {0x5083a5e7, 0, 0, 0}, {0x8339f0e9, 0, 0, 0},
};
inline constexpr Tick Ticks_UT46H3[] = {
    {1063377, 88, 0, 88, Listed_UT46H3_1063377, Newest_UT46H3_1063377},
    {1063378, 0, 0, 0, {}, {}},
};

inline constexpr u32 Listed_Q9NHM3_1687826[] = {
    0x270d4380, 0xc8858dc3, 0x74ddbdec,
};
inline constexpr Dispatch Newest_Q9NHM3_1687826[] = {
    {0x270d4380, 16, 8, 8}, {0xc8858dc3, 30, 17, 2}, {0x74ddbdec, 8, 2, 8}, {0x74ddbdec, 8, 2, 8},
};
inline constexpr u32 Listed_Q9NHM3_1687827[] = {
    0xd900c692, 0x3631c25b, 0x928f58ef, 0xfd50f8af, 0x2ab0f613, 0x88d27873, 0xc98ad844, 0xe23b5f2e, 0x76aae28d,
    0x33bff841, 0x5bad0302, 0xbdf1225e, 0x21704553, 0x91f34366, 0x96ef0032, 0x2ece81fc, 0xb0f6c420, 0x70c48c47,
    0x4f070cf0, 0xc1505534, 0x1f91fd43, 0xac5cc9fe, 0xe1bcafaa, 0x28460670, 0x38a81d4d, 0x6c68a23f, 0x50478daf,
    0xd59a98e1, 0x33cee6a1, 0xa54f2e7f, 0x2d04be9f, 0x4855a58e, 0x3687b8c5, 0x6609289a, 0xd2a1f015, 0xf945c4a7,
    0xfed1ee35, 0xbccfd160, 0x43ca7873, 0xc29e49b3, 0x0007dd62, 0xbc5d0b46, 0x391a9c0b, 0x49b93f93, 0x04e37d10,
    0x81c06f68, 0x4ac5c7ed, 0x0a3da7c0, 0x277ca01b, 0xd6b61a09, 0x6bcfd2f3, 0xde5cc361, 0xc556e2eb, 0x475e6361,
    0x055d680e, 0xb9e7c3d9, 0x4e7a822e, 0x7f5bec6c, 0x7d8068e7, 0xb83bb6b0, 0x7fb14e33, 0x181528b2, 0x00ef4d71,
    0x39496bff,
};
inline constexpr Dispatch Newest_Q9NHM3_1687827[] = {
    {0x3687b8c5, 0, 0, 0}, {0x6609289a, 0, 0, 0}, {0xd2a1f015, 0, 0, 0}, {0xf945c4a7, 260, 1, 1}, {0xfed1ee35, 0, 0, 0},
    {0xbccfd160, 0, 0, 0}, {0x43ca7873, 0, 0, 0}, {0xc29e49b3, 0, 0, 0}, {0x0007dd62, 0, 0, 0}, {0xbc5d0b46, 1, 1, 1},
    {0x391a9c0b, 0, 0, 0}, {0x49b93f93, 0, 0, 0}, {0x04e37d10, 0, 0, 0}, {0x81c06f68, 1, 1, 1}, {0x4ac5c7ed, 0, 0, 0},
    {0x0a3da7c0, 0, 0, 0}, {0x277ca01b, 0, 0, 0}, {0xd6b61a09, 0, 0, 0}, {0x6bcfd2f3, 0, 0, 0}, {0xde5cc361, 6, 1, 1},
    {0xc556e2eb, 0, 0, 0}, {0x475e6361, 2, 1, 1}, {0x055d680e, 0, 0, 0}, {0xb9e7c3d9, 0, 0, 0}, {0x4e7a822e, 0, 0, 0},
    {0x7f5bec6c, 0, 0, 0}, {0x7d8068e7, 0, 0, 0}, {0xb83bb6b0, 0, 0, 0}, {0x7fb14e33, 0, 0, 0}, {0x181528b2, 0, 0, 0},
    {0x00ef4d71, 32, 1, 1}, {0x39496bff, 0, 0, 0},
};
inline constexpr u32 Listed_Q9NHM3_1687828[] = {
    0x8c0c9537, 0x6c1f2b3a, 0xa9e48f3d, 0x6e4a7d3d, 0x9779a5c5, 0x482780a6, 0x72d6a333, 0xdf38e2c4, 0xaa52dfad,
    0xe14052dc, 0x0920c003, 0x33edd759, 0x2ec69ddc, 0xbc42b3b1, 0x2f8831af, 0x75e46378, 0xd662150d, 0x75b5dfe2,
    0xc4516b50, 0xdce0e4cc, 0x808cde2c, 0x4058707d, 0xca67bdea, 0xe63edcc9, 0x7aa1f9b3, 0xb891e6be, 0x60a4ec9a,
    0xc3c1fbc2, 0x1accf5d0, 0x906b74eb, 0xeada5509, 0x4c64fca9, 0x199a0f6e, 0x04aa816b, 0xdc0ad396, 0x4cfe7d42,
    0xd820e2b7, 0x852c8af0, 0xa21b678e, 0xf05c07bd, 0x4cc56f97, 0x8b67fcac, 0x3299ae24, 0x8339f0e9, 0xea920f87,
    0x07e70d8b, 0xa36edf85, 0xb9c6c99a, 0x9fb59d74,
};
inline constexpr Dispatch Newest_Q9NHM3_1687828[] = {
    {0x75b5dfe2, 0, 0, 0}, {0xc4516b50, 0, 0, 0}, {0xdce0e4cc, 1, 1, 1}, {0x808cde2c, 0, 0, 0}, {0x4058707d, 0, 0, 0},
    {0xca67bdea, 0, 0, 0}, {0xe63edcc9, 16, 1, 1}, {0x7aa1f9b3, 0, 0, 0}, {0xb891e6be, 0, 0, 0}, {0x60a4ec9a, 0, 0, 0},
    {0xc3c1fbc2, 0, 0, 0}, {0x1accf5d0, 0, 0, 0}, {0x906b74eb, 0, 0, 0}, {0xeada5509, 0, 0, 0}, {0x4c64fca9, 1, 1, 1},
    {0x199a0f6e, 4, 1, 1}, {0x04aa816b, 0, 0, 0}, {0xdc0ad396, 0, 0, 0}, {0x4cfe7d42, 1, 1, 1}, {0xd820e2b7, 0, 0, 0},
    {0x852c8af0, 0, 0, 0}, {0xa21b678e, 0, 0, 0}, {0xf05c07bd, 64, 1, 1}, {0x4cc56f97, 0, 0, 0}, {0x8b67fcac, 0, 0, 0},
    {0x3299ae24, 4, 1, 1}, {0x8339f0e9, 0, 0, 0}, {0xea920f87, 4, 1, 1}, {0x07e70d8b, 4, 1, 1}, {0xa36edf85, 0, 0, 0},
    {0xb9c6c99a, 1, 1, 1}, {0x9fb59d74, 0, 0, 0},
};
inline constexpr Tick Ticks_Q9NHM3[] = {
    {1687826, 3, 8, 4, Listed_Q9NHM3_1687826, Newest_Q9NHM3_1687826},
    {1687827, 64, 2, 69, Listed_Q9NHM3_1687827, Newest_Q9NHM3_1687827},
    {1687828, 49, 0, 49, Listed_Q9NHM3_1687828, Newest_Q9NHM3_1687828},
};

inline constexpr u32 Listed_Z4QR4W_394955[] = {
    0xd900c692, 0x3631c25b, 0x928f58ef, 0x8d77958b, 0xfd50f8af, 0x2ab0f613, 0x88d27873, 0xc98ad844, 0xe23b5f2e,
    0x76aae28d, 0x33bff841, 0x5bad0302, 0xbdf1225e, 0x21704553, 0x91f34366, 0x96ef0032, 0x816eaca1, 0x2ece81fc,
    0xb0f6c420, 0x99dc323f, 0x70c48c47, 0x4f070cf0, 0xc1505534, 0x1f91fd43, 0xac5cc9fe, 0x28460670, 0x38a81d4d,
    0xd59a98e1, 0x33cee6a1, 0xa54f2e7f, 0x2d04be9f, 0x4855a58e, 0x3687b8c5, 0x6609289a, 0x8f454411, 0xd2a1f015,
    0xf945c4a7, 0xac070426, 0xd3226023, 0xfed1ee35, 0xbccfd160, 0xb02f6596, 0x43ca7873, 0x391a9c0b, 0x49b93f93,
    0x04e37d10, 0x81c06f68, 0x64583ba8, 0xd6b61a09, 0x6bcfd2f3,
};
inline constexpr Dispatch Newest_Z4QR4W_394955[] = {
    {0xb0f6c420, 0, 0, 0}, {0x99dc323f, 0, 0, 0}, {0x70c48c47, 0, 0, 0}, {0x4f070cf0, 0, 0, 0}, {0xc1505534, 0, 0, 0},
    {0x1f91fd43, 0, 0, 0}, {0xac5cc9fe, 0, 0, 0}, {0x28460670, 0, 0, 0}, {0x38a81d4d, 0, 0, 0}, {0xd59a98e1, 0, 0, 0},
    {0x33cee6a1, 0, 0, 0}, {0xa54f2e7f, 0, 0, 0}, {0x2d04be9f, 0, 0, 0}, {0x4855a58e, 0, 0, 0}, {0x3687b8c5, 0, 0, 0},
    {0x6609289a, 0, 0, 0}, {0x8f454411, 0, 0, 0}, {0xd2a1f015, 0, 0, 0}, {0xf945c4a7, 260, 1, 1}, {0xac070426, 0, 0, 0},
    {0xd3226023, 1, 1, 1}, {0xfed1ee35, 0, 0, 0}, {0xbccfd160, 0, 0, 0}, {0xb02f6596, 0, 0, 0}, {0x43ca7873, 0, 0, 0},
    {0x391a9c0b, 0, 0, 0}, {0x49b93f93, 0, 0, 0}, {0x04e37d10, 0, 0, 0}, {0x81c06f68, 1, 1, 1}, {0x64583ba8, 0, 0, 0},
    {0xd6b61a09, 0, 0, 0}, {0x6bcfd2f3, 0, 0, 0},
};
inline constexpr u32 Listed_Z4QR4W_394956[] = {
    0xde5cc361, 0xc556e2eb, 0x475e6361, 0xb2757698, 0x055d680e, 0x7f5bec6c, 0x7d8068e7, 0xb83bb6b0, 0x7fb14e33,
    0x181528b2, 0x00ef4d71, 0x39496bff, 0x8c0c9537, 0x6c1f2b3a, 0xa9e48f3d, 0x6e4a7d3d, 0x9779a5c5, 0x482780a6,
    0x0920c003, 0x0c058358, 0x33edd759, 0x7d39f28a, 0x0d17f243, 0x2ec69ddc, 0xbc42b3b1, 0x2f8831af, 0xd662150d,
    0x75b5dfe2, 0xc4516b50, 0xdce0e4cc, 0x808cde2c, 0x4058707d,
};
inline constexpr Dispatch Newest_Z4QR4W_394956[] = {
    {0xde5cc361, 6, 1, 1}, {0xc556e2eb, 0, 0, 0}, {0x475e6361, 2, 1, 1}, {0xb2757698, 0, 0, 0}, {0x055d680e, 0, 0, 0},
    {0x7f5bec6c, 0, 0, 0}, {0x7d8068e7, 0, 0, 0}, {0xb83bb6b0, 0, 0, 0}, {0x7fb14e33, 0, 0, 0}, {0x181528b2, 0, 0, 0},
    {0x00ef4d71, 32, 1, 1}, {0x39496bff, 0, 0, 0}, {0x8c0c9537, 0, 0, 0}, {0x6c1f2b3a, 0, 0, 0}, {0xa9e48f3d, 0, 0, 0},
    {0x6e4a7d3d, 0, 0, 0}, {0x9779a5c5, 4, 1, 1}, {0x482780a6, 0, 0, 0}, {0x0920c003, 0, 0, 0}, {0x0c058358, 8, 1, 1},
    {0x33edd759, 0, 0, 0}, {0x7d39f28a, 0, 0, 0}, {0x0d17f243, 4, 1, 1}, {0x2ec69ddc, 0, 0, 0}, {0xbc42b3b1, 0, 0, 0},
    {0x2f8831af, 0, 0, 0}, {0xd662150d, 0, 0, 0}, {0x75b5dfe2, 0, 0, 0}, {0xc4516b50, 0, 0, 0}, {0xdce0e4cc, 1, 1, 1},
    {0x808cde2c, 0, 0, 0}, {0x4058707d, 0, 0, 0},
};
inline constexpr Tick Ticks_Z4QR4W[] = {
    {394955, 50, 1, 56, Listed_Z4QR4W_394955, Newest_Z4QR4W_394955},
    {394956, 32, 0, 32, Listed_Z4QR4W_394956, Newest_Z4QR4W_394956},
};

inline constexpr u32 Listed_92UYZJ_861710[] = {
    0xd900c692, 0x3631c25b, 0x928f58ef, 0x8d77958b, 0xfd50f8af, 0x2ab0f613, 0x88d27873, 0xc98ad844, 0xe23b5f2e,
    0xe9b5e6a1, 0x76aae28d, 0x24b9ddd3, 0x4d803fee, 0x33bff841, 0x5bad0302, 0xbdf1225e, 0x21704553, 0x91f34366,
    0x96ef0032, 0x2ece81fc, 0xb0f6c420, 0x99dc323f, 0x70c48c47, 0x4f070cf0, 0xc1505534, 0x1f91fd43, 0xac5cc9fe,
    0xe1bcafaa, 0x28460670, 0x38a81d4d, 0x6c68a23f, 0xd59a98e1, 0x33cee6a1, 0xa54f2e7f, 0x2d04be9f, 0x4855a58e,
    0x3687b8c5, 0x6609289a, 0x8f454411, 0xe223c94d, 0xd2a1f015, 0xf945c4a7, 0xfed1ee35, 0xbccfd160, 0x43ca7873,
    0xc29e49b3, 0x0007dd62, 0xbc5d0b46, 0x391a9c0b, 0x49b93f93, 0x04e37d10, 0x81c06f68, 0x4ac5c7ed, 0x0a3da7c0,
    0x64583ba8, 0x6bcfd2f3, 0xde5cc361, 0xc556e2eb, 0x475e6361, 0xb2757698, 0x055d680e, 0xb9e7c3d9, 0x4e7a822e,
};
inline constexpr Dispatch Newest_92UYZJ_861710[] = {
    {0xd59a98e1, 0, 0, 0}, {0x33cee6a1, 0, 0, 0}, {0xa54f2e7f, 0, 0, 0}, {0x2d04be9f, 0, 0, 0}, {0x4855a58e, 0, 0, 0},
    {0x3687b8c5, 0, 0, 0}, {0x6609289a, 0, 0, 0}, {0x8f454411, 0, 0, 0}, {0xe223c94d, 0, 0, 0}, {0xd2a1f015, 0, 0, 0},
    {0xf945c4a7, 260, 1, 1}, {0xfed1ee35, 0, 0, 0}, {0xbccfd160, 0, 0, 0}, {0x43ca7873, 0, 0, 0}, {0xc29e49b3, 0, 0, 0},
    {0x0007dd62, 0, 0, 0}, {0xbc5d0b46, 1, 1, 1}, {0x391a9c0b, 0, 0, 0}, {0x49b93f93, 0, 0, 0}, {0x04e37d10, 0, 0, 0},
    {0x81c06f68, 1, 1, 1}, {0x4ac5c7ed, 0, 0, 0}, {0x0a3da7c0, 0, 0, 0}, {0x64583ba8, 0, 0, 0}, {0x6bcfd2f3, 0, 0, 0},
    {0xde5cc361, 6, 1, 1}, {0xc556e2eb, 0, 0, 0}, {0x475e6361, 2, 1, 1}, {0xb2757698, 0, 0, 0}, {0x055d680e, 0, 0, 0},
    {0xb9e7c3d9, 0, 0, 0}, {0x4e7a822e, 0, 0, 0},
};
inline constexpr u32 Listed_92UYZJ_861711[] = {
    0x7f5bec6c, 0x7d8068e7, 0xb83bb6b0, 0x7fb14e33, 0x181528b2, 0x00ef4d71, 0x39496bff, 0x8c0c9537, 0x6c1f2b3a,
    0xa9e48f3d, 0x6e4a7d3d, 0x9779a5c5, 0x482780a6, 0x72d6a333, 0xdf38e2c4, 0xaa52dfad, 0xe14052dc, 0x0920c003,
    0x0c058358, 0x33edd759, 0xbc42b3b1, 0x2f8831af, 0xd662150d, 0x75b5dfe2, 0xdce0e4cc, 0x808cde2c, 0x4058707d,
    0xca67bdea, 0xe63edcc9, 0x7aa1f9b3, 0xb891e6be, 0x60a4ec9a, 0x1accf5d0, 0x906b74eb, 0xeada5509, 0x4c64fca9,
    0x199a0f6e, 0x04aa816b, 0xdc0ad396, 0xde1bf4e9, 0xd820e2b7, 0x852c8af0, 0xa21b678e, 0xf05c07bd, 0xa3efa18c,
    0xfeeebc9b, 0xc604e967, 0x07e70d8b, 0xa36edf85, 0xb9c6c99a, 0x9fb59d74, 0x31f41dfe, 0x502ce5c8, 0xa06c80dd,
    0xf05de2d5, 0x56a7dc5c, 0x2e24f6fa, 0x341721f8, 0x4836cb72, 0x4498fe8e, 0x3c2598f9, 0x0efe23b9, 0xb102a703,
    0x7005427a, 0x6666d476, 0xfe4472eb, 0xb662691b, 0x025f2694, 0x82bc38b5, 0xcb3a572e, 0xbe2b001c, 0x4f5bcce2,
    0x93c6d043, 0xfdde2b6e, 0x82db6dc2, 0xb08814bc, 0x77aeb1ae, 0x774735f8, 0x544bce2c, 0x52dca996, 0x26e1b463,
    0xbcad40d6, 0xb20a8161, 0x983b06b6, 0x7c6165eb, 0xe55d7323, 0xfa1c6085, 0x0464ef33, 0x763fffc9, 0x0221bab8,
    0x9ad55e67, 0x80d08ed6, 0x630209d6, 0xc61fca4a, 0x2e02decd, 0x9889a571, 0xba2b4511, 0xfb5f3fdc, 0x238044eb,
    0x38eab81d,
};
inline constexpr Dispatch Newest_92UYZJ_861711[] = {
    {0x93c6d043, 4, 1, 1}, {0xfdde2b6e, 1, 1, 1}, {0x82db6dc2, 1, 1, 1}, {0xb08814bc, 1, 1, 1}, {0xfdde2b6e, 1, 1, 1},
    {0x77aeb1ae, 1, 1, 1}, {0x774735f8, 1, 1, 1}, {0x544bce2c, 1, 1, 1}, {0x52dca996, 1, 1, 1}, {0x26e1b463, 1, 1, 1},
    {0xbcad40d6, 1, 1, 1}, {0xb20a8161, 1, 1, 1}, {0x983b06b6, 1, 1, 1}, {0x7c6165eb, 1, 1, 1}, {0x774735f8, 1, 1, 1},
    {0xe55d7323, 1, 1, 1}, {0xfa1c6085, 1, 1, 1}, {0x52dca996, 1, 1, 1}, {0xfdde2b6e, 1, 1, 1}, {0x0464ef33, 1, 1, 1},
    {0x763fffc9, 1, 1, 1}, {0x0221bab8, 1, 1, 1}, {0x9ad55e67, 1, 1, 1}, {0x80d08ed6, 1, 1, 1}, {0x630209d6, 1, 1, 1},
    {0xc61fca4a, 1, 1, 1}, {0x2e02decd, 1, 1, 1}, {0x9889a571, 1, 1, 1}, {0xba2b4511, 1, 1, 1}, {0xfb5f3fdc, 1, 1, 1},
    {0x238044eb, 1, 1, 1}, {0x38eab81d, 1, 1, 1},
};
inline constexpr u32 Listed_92UYZJ_861712[] = {
    0x9d9b4d0e, 0x1a5f2115, 0x00b8ea01, 0x82db6dc2, 0xea64a651, 0x005eab51, 0x115b9d96, 0x319fff0d,
};
inline constexpr Dispatch Newest_92UYZJ_861712[] = {
    {0x9d9b4d0e, 1, 1, 1}, {0x1a5f2115, 1, 1, 1}, {0x00b8ea01, 1, 1, 1}, {0x82db6dc2, 1, 1, 1}, {0xea64a651, 1, 1, 1},
    {0x005eab51, 1, 1, 1}, {0x115b9d96, 1, 1, 1}, {0x319fff0d, 1, 1, 1},
};
inline constexpr Tick Ticks_92UYZJ[] = {
    {861710, 63, 1, 69, Listed_92UYZJ_861710, Newest_92UYZJ_861710},
    {861711, 100, 0, 104, Listed_92UYZJ_861711, Newest_92UYZJ_861711},
    {861712, 8, 0, 8, Listed_92UYZJ_861712, Newest_92UYZJ_861712},
};

inline constexpr Report Reports[] = {
    {"ALN-G88X4L", 1034662, 1034667, Ticks_G88X4L},
    {"ALN-MQ2MMS", 94263, 94266, Ticks_MQ2MMS},
    {"ALN-UT46H3", 1063376, 1063378, Ticks_UT46H3},
    {"ALN-Q9NHM3", 1687825, 1687828, Ticks_Q9NHM3},
    {"ALN-Z4QR4W", 394954, 394956, Ticks_Z4QR4W},
    {"ALN-92UYZJ", 861709, 861712, Ticks_92UYZJ},
};

} // namespace BugReports01
