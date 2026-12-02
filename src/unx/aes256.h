// AES-256 in counter mode, as the original UNX client's connection layer uses it (docs/UNX.md). Not a security boundary:
// the key ships inside the game executable.
#pragma once

#include <cstddef>
#include <cstdint>

namespace aln::unx {

class AesCtr {
public:
    // `iv` is the first 16-byte counter block; the counter is incremented as a 128-bit big-endian integer.
    AesCtr(const uint8_t key[32], const uint8_t iv[16]);
    // XORs the keystream over `data` in place; the stream continues across calls.
    void apply(uint8_t* data, size_t size);

private:
    void refill();

    uint32_t round_keys_[60];
    uint8_t counter_[16];
    uint8_t block_[16];
    size_t used_ = 16;
};

// One block, for the known-answer test.
void aes256_encrypt_block(const uint8_t key[32], const uint8_t in[16], uint8_t out[16]);

} // namespace aln::unx
