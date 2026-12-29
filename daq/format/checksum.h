// Checksums, to find data that was damaged on the way or on a disk.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace ocldaq {

// SHA-256 (FIPS 180-4), as given by sha256sum and shasum -a 256.
class Sha256 {
public:
    void add(std::span<const char> data);
    std::string hex() const; // of everything until now; more can be added later

private:
    void addBlock(const unsigned char *block);

    std::array<uint32_t, 8> state = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                     0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::array<unsigned char, 64> rest{}; // less than a block
    uint64_t bytes = 0;
};

std::string sha256(std::span<const char> data);

// CRC-32, as in zip files. Much faster, and good enough for a part of a file.
uint32_t crc32(std::span<const char> data);

} // namespace ocldaq
