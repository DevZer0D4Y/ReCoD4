#pragma once
// Portable AES-128 (FIPS-197) in CBC mode without padding.
//
// The Apple build encrypts the CoD4x statistics upload with CommonCrypto's
// CCCrypt(kCCAlgorithmAES, options 0) - CBC, no padding. Android and Linux have
// no system equivalent reachable from native code, so this header supplies the
// same transform. It is only used for that one 8 KiB block per connection, so a
// compact table-free implementation is plenty fast.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace kisak::crypto {

namespace detail {

inline uint8_t XTime(uint8_t x) { return static_cast<uint8_t>((x << 1) ^ ((x & 0x80) ? 0x1B : 0x00)); }

inline uint8_t Multiply(uint8_t a, uint8_t b)
{
    uint8_t result = 0;
    while (b)
    {
        if (b & 1)
            result ^= a;
        a = XTime(a);
        b >>= 1;
    }
    return result;
}

// The S-box is derived at first use (multiplicative inverse in GF(2^8) followed
// by the affine transform) rather than spelled out as a table.
struct SBox
{
    uint8_t forward[256];
    SBox()
    {
        for (int i = 0; i < 256; ++i)
        {
            uint8_t inverse = 0;
            if (i)
            {
                for (int j = 1; j < 256; ++j)
                {
                    if (Multiply(static_cast<uint8_t>(i), static_cast<uint8_t>(j)) == 1)
                    {
                        inverse = static_cast<uint8_t>(j);
                        break;
                    }
                }
            }
            uint8_t s = inverse;
            uint8_t x = inverse;
            for (int k = 0; k < 4; ++k)
            {
                x = static_cast<uint8_t>((x << 1) | (x >> 7));
                s ^= x;
            }
            forward[i] = static_cast<uint8_t>(s ^ 0x63);
        }
    }
};

inline const uint8_t *SubstitutionTable()
{
    static const SBox box;
    return box.forward;
}

inline void ExpandKey(const uint8_t key[16], uint8_t roundKeys[176])
{
    const uint8_t *sbox = SubstitutionTable();
    memcpy(roundKeys, key, 16);
    uint8_t rcon = 1;
    for (int i = 16; i < 176; i += 4)
    {
        uint8_t t[4] = {roundKeys[i - 4], roundKeys[i - 3], roundKeys[i - 2], roundKeys[i - 1]};
        if (i % 16 == 0)
        {
            const uint8_t first = t[0];
            t[0] = static_cast<uint8_t>(sbox[t[1]] ^ rcon);
            t[1] = sbox[t[2]];
            t[2] = sbox[t[3]];
            t[3] = sbox[first];
            rcon = XTime(rcon);
        }
        for (int k = 0; k < 4; ++k)
            roundKeys[i + k] = static_cast<uint8_t>(roundKeys[i - 16 + k] ^ t[k]);
    }
}

inline void EncryptBlock(const uint8_t roundKeys[176], uint8_t state[16])
{
    const uint8_t *sbox = SubstitutionTable();
    for (int i = 0; i < 16; ++i)
        state[i] ^= roundKeys[i];
    for (int round = 1; round <= 10; ++round)
    {
        // SubBytes + ShiftRows (state is column-major: byte r + 4c).
        uint8_t shifted[16];
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
                shifted[r + 4 * c] = sbox[state[r + 4 * ((c + r) & 3)]];
        if (round != 10)
        {
            for (int c = 0; c < 4; ++c)
            {
                uint8_t *col = shifted + 4 * c;
                const uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                const uint8_t all = static_cast<uint8_t>(a0 ^ a1 ^ a2 ^ a3);
                col[0] = static_cast<uint8_t>(a0 ^ all ^ XTime(static_cast<uint8_t>(a0 ^ a1)));
                col[1] = static_cast<uint8_t>(a1 ^ all ^ XTime(static_cast<uint8_t>(a1 ^ a2)));
                col[2] = static_cast<uint8_t>(a2 ^ all ^ XTime(static_cast<uint8_t>(a2 ^ a3)));
                col[3] = static_cast<uint8_t>(a3 ^ all ^ XTime(static_cast<uint8_t>(a3 ^ a0)));
            }
        }
        for (int i = 0; i < 16; ++i)
            state[i] = static_cast<uint8_t>(shifted[i] ^ roundKeys[16 * round + i]);
    }
}

} // namespace detail

// Encrypts `size` bytes (a multiple of 16) from `input` into `output`.
inline bool Aes128CbcEncrypt(const uint8_t key[16], const uint8_t iv[16], const uint8_t *input, size_t size, uint8_t *output)
{
    if (!key || !iv || !input || !output || (size % 16) != 0)
        return false;
    uint8_t roundKeys[176];
    detail::ExpandKey(key, roundKeys);
    uint8_t chain[16];
    memcpy(chain, iv, 16);
    for (size_t offset = 0; offset < size; offset += 16)
    {
        uint8_t block[16];
        for (int i = 0; i < 16; ++i)
            block[i] = static_cast<uint8_t>(input[offset + i] ^ chain[i]);
        detail::EncryptBlock(roundKeys, block);
        memcpy(output + offset, block, 16);
        memcpy(chain, block, 16);
    }
    return true;
}

} // namespace kisak::crypto
