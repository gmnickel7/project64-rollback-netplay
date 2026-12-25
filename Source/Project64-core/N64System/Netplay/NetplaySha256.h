#pragma once
// Self-contained SHA-256 and HMAC-SHA-256 (FIPS 180-4, RFC 2104), header
// only, so the connect-code server still builds with nothing but a compiler
// and the app and the server share one implementation. Used for leaderboard
// tickets, the match id, the same-match tie order and journal checksums.
// Not written for speed: the inputs are a few hundred bytes.
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <string>

class CNetSha256
{
public:
    enum
    {
        HashSize = 32,
        BlockSize = 64
    };

    CNetSha256()
    {
        Reset();
    }

    void Reset()
    {
        static const uint32_t Start[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
        memcpy(m_State, Start, sizeof(m_State));
        m_Length = 0;
        m_Used = 0;
    }

    void Update(const void * Data, size_t Size)
    {
        const uint8_t * p = (const uint8_t *)Data;
        m_Length += Size;
        while (Size > 0)
        {
            size_t Take = BlockSize - m_Used;
            if (Take > Size)
            {
                Take = Size;
            }
            memcpy(m_Block + m_Used, p, Take);
            m_Used += Take;
            p += Take;
            Size -= Take;
            if (m_Used == BlockSize)
            {
                Compress(m_Block);
                m_Used = 0;
            }
        }
    }

    // Writes the 32-byte hash; the object must be Reset before it is used again
    void Final(uint8_t Out[HashSize])
    {
        uint64_t Bits = m_Length * 8;
        uint8_t Pad = 0x80;
        Update(&Pad, 1);
        Pad = 0;
        while (m_Used != BlockSize - 8)
        {
            Update(&Pad, 1);
        }
        uint8_t Len[8];
        for (int i = 0; i < 8; i++)
        {
            Len[i] = (uint8_t)(Bits >> (56 - 8 * i));
        }
        Update(Len, 8);
        for (int i = 0; i < 8; i++)
        {
            Out[i * 4] = (uint8_t)(m_State[i] >> 24);
            Out[i * 4 + 1] = (uint8_t)(m_State[i] >> 16);
            Out[i * 4 + 2] = (uint8_t)(m_State[i] >> 8);
            Out[i * 4 + 3] = (uint8_t)m_State[i];
        }
    }

    static void Hash(const void * Data, size_t Size, uint8_t Out[HashSize])
    {
        CNetSha256 Sha;
        Sha.Update(Data, Size);
        Sha.Final(Out);
    }

    // HMAC-SHA-256 with a key of any length
    static void Hmac(const void * Key, size_t KeySize, const void * Data, size_t Size, uint8_t Out[HashSize])
    {
        uint8_t Block[BlockSize];
        memset(Block, 0, sizeof(Block));
        if (KeySize > BlockSize)
        {
            Hash(Key, KeySize, Block); // long keys are hashed first; 32 bytes fit
        }
        else if (KeySize > 0)
        {
            memcpy(Block, Key, KeySize);
        }
        uint8_t Inner[BlockSize], Outer[BlockSize];
        for (int i = 0; i < BlockSize; i++)
        {
            Inner[i] = (uint8_t)(Block[i] ^ 0x36);
            Outer[i] = (uint8_t)(Block[i] ^ 0x5c);
        }
        uint8_t InnerHash[HashSize];
        CNetSha256 Sha;
        Sha.Update(Inner, BlockSize);
        Sha.Update(Data, Size);
        Sha.Final(InnerHash);
        Sha.Reset();
        Sha.Update(Outer, BlockSize);
        Sha.Update(InnerHash, HashSize);
        Sha.Final(Out);
    }

    // Lower-case hex of any bytes ("ab12cd34")
    static std::string Hex(const uint8_t * Data, size_t Size)
    {
        static const char Digits[] = "0123456789abcdef";
        std::string Text;
        Text.reserve(Size * 2);
        for (size_t i = 0; i < Size; i++)
        {
            Text += Digits[Data[i] >> 4];
            Text += Digits[Data[i] & 15];
        }
        return Text;
    }

    // True when the two byte runs are equal; takes the same time whether
    // they differ early or late, so a ticket can't be guessed byte by byte
    static bool SameBytes(const uint8_t * a, const uint8_t * b, size_t Size)
    {
        uint8_t Diff = 0;
        for (size_t i = 0; i < Size; i++)
        {
            Diff = (uint8_t)(Diff | (a[i] ^ b[i]));
        }
        return Diff == 0;
    }

private:
    static uint32_t Rotr(uint32_t v, int n)
    {
        return (v >> n) | (v << (32 - n));
    }

    void Compress(const uint8_t * Block)
    {
        static const uint32_t K[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
            0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
            0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
            0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
            0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
            0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64];
        for (int i = 0; i < 16; i++)
        {
            w[i] = ((uint32_t)Block[i * 4] << 24) | ((uint32_t)Block[i * 4 + 1] << 16) | ((uint32_t)Block[i * 4 + 2] << 8) | Block[i * 4 + 3];
        }
        for (int i = 16; i < 64; i++)
        {
            uint32_t s0 = Rotr(w[i - 15], 7) ^ Rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = Rotr(w[i - 2], 17) ^ Rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = m_State[0], b = m_State[1], c = m_State[2], d = m_State[3];
        uint32_t e = m_State[4], f = m_State[5], g = m_State[6], h = m_State[7];
        for (int i = 0; i < 64; i++)
        {
            uint32_t t1 = h + (Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
            uint32_t t2 = (Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            h = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        m_State[0] += a;
        m_State[1] += b;
        m_State[2] += c;
        m_State[3] += d;
        m_State[4] += e;
        m_State[5] += f;
        m_State[6] += g;
        m_State[7] += h;
    }

    uint32_t m_State[8];
    uint64_t m_Length;
    uint8_t m_Block[BlockSize];
    size_t m_Used;
};
