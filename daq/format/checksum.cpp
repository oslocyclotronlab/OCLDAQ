#include "format/checksum.h"

#include <algorithm>
#include <bit>
#include <cstring>

namespace ocldaq {
namespace {

constexpr uint32_t constants[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

// tables[n][b]: what the byte b does to the sum, n bytes later.
constexpr auto crcTables = [] {
    std::array<std::array<uint32_t, 256>, 8> tables{};
    for (uint32_t byte = 0; byte < 256; ++byte) {
        uint32_t sum = byte;
        for (int bit = 0; bit < 8; ++bit)
            sum = (sum >> 1) ^ (sum & 1 ? 0xedb88320 : 0);
        tables[0][byte] = sum;
    }
    for (size_t n = 1; n < 8; ++n)
        for (size_t byte = 0; byte < 256; ++byte)
            tables[n][byte] = (tables[n - 1][byte] >> 8) ^ tables[0][tables[n - 1][byte] & 255];
    return tables;
}();

} // namespace

void Sha256::addBlock(const unsigned char *block)
{
    uint32_t w[64];
    for (size_t i = 0; i < 16; ++i)
        w[i] = uint32_t(block[4 * i]) << 24 | uint32_t(block[4 * i + 1]) << 16 |
               uint32_t(block[4 * i + 2]) << 8 | uint32_t(block[4 * i + 3]);
    for (size_t i = 16; i < 64; ++i)
        w[i] = w[i - 16] + w[i - 7] +
               (std::rotr(w[i - 15], 7) ^ std::rotr(w[i - 15], 18) ^ (w[i - 15] >> 3)) +
               (std::rotr(w[i - 2], 17) ^ std::rotr(w[i - 2], 19) ^ (w[i - 2] >> 10));
    auto [a, b, c, d, e, f, g, h] = state;
    for (size_t i = 0; i < 64; ++i) {
        const uint32_t t1 = h + (std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25)) +
                            ((e & f) ^ (~e & g)) + constants[i] + w[i];
        const uint32_t t2 = (std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22)) +
                            ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    const uint32_t result[8] = {a, b, c, d, e, f, g, h};
    for (size_t i = 0; i < 8; ++i)
        state[i] += result[i];
}

void Sha256::add(std::span<const char> data)
{
    const auto *next = reinterpret_cast<const unsigned char *>(data.data());
    size_t size = data.size();
    const size_t waiting = bytes % 64;
    bytes += size;
    if (waiting > 0) {
        const size_t part = std::min(size, 64 - waiting);
        std::copy_n(next, part, rest.data() + waiting);
        next += part;
        size -= part;
        if (waiting + part < 64)
            return;
        addBlock(rest.data());
    }
    for (; size >= 64; next += 64, size -= 64)
        addBlock(next);
    std::copy_n(next, size, rest.data());
}

std::string Sha256::hex() const
{
    Sha256 end = *this;
    const uint64_t bits = bytes * 8;
    char padding[72] = {char(0x80)};
    const size_t size = 1 + (119 - bytes % 64) % 64; // until 8 bytes are left in the block
    for (size_t i = 0; i < 8; ++i)
        padding[size + i] = char(bits >> (56 - 8 * i));
    end.add({padding, size + 8});
    std::string text;
    for (const uint32_t word : end.state)
        for (int shift = 28; shift >= 0; shift -= 4)
            text += "0123456789abcdef"[word >> shift & 15];
    return text;
}

std::string sha256(std::span<const char> data)
{
    Sha256 sum;
    sum.add(data);
    return sum.hex();
}

uint32_t crc32(std::span<const char> data)
{
    static_assert(std::endian::native == std::endian::little);
    uint32_t sum = 0xffffffff;
    size_t at = 0;
    for (; at + 8 <= data.size(); at += 8) {
        uint32_t words[2];
        std::memcpy(words, data.data() + at, 8);
        words[0] ^= sum;
        sum = 0;
        for (size_t i = 0; i < 8; ++i)
            sum ^= crcTables[7 - i][words[i / 4] >> (8 * (i % 4)) & 255];
    }
    for (; at < data.size(); ++at)
        sum = (sum >> 8) ^ crcTables[0][(sum ^ uint32_t(data[at])) & 255];
    return ~sum;
}

} // namespace ocldaq
