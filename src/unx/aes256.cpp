#include "unx/aes256.h"

#include <cstring>

namespace aln::unx {
namespace {

uint8_t g_sbox[256];
bool g_ready = false;

uint8_t Xtime(uint8_t x) { return uint8_t((x << 1) ^ ((x >> 7) * 0x1b)); }

uint8_t Multiply(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    while (b) {
        if (b & 1) r ^= a;
        a = Xtime(a);
        b >>= 1;
    }
    return r;
}

void BuildSbox() {
    if (g_ready) return;
    uint8_t p = 1, q = 1;
    do {
        p = uint8_t(p ^ (p << 1) ^ ((p & 0x80) ? 0x1b : 0));
        q ^= uint8_t(q << 1);
        q ^= uint8_t(q << 2);
        q ^= uint8_t(q << 4);
        if (q & 0x80) q ^= 0x09;
        const uint8_t x = uint8_t(q ^ (q << 1 | q >> 7) ^ (q << 2 | q >> 6) ^ (q << 3 | q >> 5) ^ (q << 4 | q >> 4));
        g_sbox[p] = uint8_t(x ^ 0x63);
    } while (p != 1);
    g_sbox[0] = 0x63;
    g_ready = true;
}

uint32_t SubWord(uint32_t w) {
    return uint32_t(g_sbox[w >> 24]) << 24 | uint32_t(g_sbox[(w >> 16) & 255]) << 16 | uint32_t(g_sbox[(w >> 8) & 255]) << 8 |
           g_sbox[w & 255];
}

void Expand(const uint8_t key[32], uint32_t out[60]) {
    BuildSbox();
    for (int i = 0; i < 8; ++i)
        out[i] = uint32_t(key[4 * i]) << 24 | uint32_t(key[4 * i + 1]) << 16 | uint32_t(key[4 * i + 2]) << 8 | key[4 * i + 3];
    uint8_t rcon = 1;
    for (int i = 8; i < 60; ++i) {
        uint32_t t = out[i - 1];
        if (i % 8 == 0) {
            t = SubWord(t << 8 | t >> 24) ^ uint32_t(rcon) << 24;
            rcon = Xtime(rcon);
        } else if (i % 8 == 4) {
            t = SubWord(t);
        }
        out[i] = out[i - 8] ^ t;
    }
}

void AddKey(uint8_t s[16], const uint32_t* rk) {
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r) s[4 * c + r] ^= uint8_t(rk[c] >> (24 - 8 * r));
}

void Encrypt(const uint32_t rk[60], const uint8_t in[16], uint8_t out[16]) {
    uint8_t s[16];
    std::memcpy(s, in, 16);
    AddKey(s, rk);
    for (int round = 1; round <= 14; ++round) {
        uint8_t t[16];
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r) t[4 * c + r] = g_sbox[s[4 * ((c + r) % 4) + r]];
        if (round != 14) {
            for (int c = 0; c < 4; ++c) {
                const uint8_t* a = t + 4 * c;
                s[4 * c] = uint8_t(Multiply(a[0], 2) ^ Multiply(a[1], 3) ^ a[2] ^ a[3]);
                s[4 * c + 1] = uint8_t(a[0] ^ Multiply(a[1], 2) ^ Multiply(a[2], 3) ^ a[3]);
                s[4 * c + 2] = uint8_t(a[0] ^ a[1] ^ Multiply(a[2], 2) ^ Multiply(a[3], 3));
                s[4 * c + 3] = uint8_t(Multiply(a[0], 3) ^ a[1] ^ a[2] ^ Multiply(a[3], 2));
            }
        } else {
            std::memcpy(s, t, 16);
        }
        AddKey(s, rk + 4 * round);
    }
    std::memcpy(out, s, 16);
}

} // namespace

void aes256_encrypt_block(const uint8_t key[32], const uint8_t in[16], uint8_t out[16]) {
    uint32_t rk[60];
    Expand(key, rk);
    Encrypt(rk, in, out);
}

AesCtr::AesCtr(const uint8_t key[32], const uint8_t iv[16]) {
    Expand(key, round_keys_);
    std::memcpy(counter_, iv, 16);
}

void AesCtr::refill() {
    Encrypt(round_keys_, counter_, block_);
    for (int i = 15; i >= 0; --i)
        if (++counter_[i]) break;
    used_ = 0;
}

void AesCtr::apply(uint8_t* data, size_t size) {
    for (size_t i = 0; i < size; ++i) {
        if (used_ == 16) refill();
        data[i] ^= block_[used_++];
    }
}

} // namespace aln::unx
