// The list-mode words produced by the Pixie-16 modules.
//
// Every event starts with four 32-bit words:
//
//   word 0   bits 0-11   module/channel address (see Address below)
//            bits 12-16  header length in words (4, 6, 8, 10, 12, 14, 16 or 18)
//            bits 17-30  event length in words (header + trace)
//            bit  31     finish code (1 = pile-up)
//   word 1               timestamp, low 32 bits
//   word 2   bits 0-15   timestamp, high 16 bits
//            bits 16-31  CFD result (layout depends on ADC speed and firmware)
//   word 3   bits 0-15   energy
//            bits 16-30  trace length in ADC samples (two samples per word)
//            bit  31     trace out of range
//
// This is the layout for firmware 34688 and newer. Older firmware moves some
// bits in words 2 and 3, but everything the readout uses (address, lengths and
// timestamp) is the same from firmware 29432.
#pragma once

#include <cstdint>

namespace ocldaq {

inline constexpr uint32_t minimumFirmware = 29432;
inline constexpr uint32_t minimumEventWords = 4;
inline constexpr uint32_t maximumHeaderWords = 18;

// Pixie-16 board revisions are numbered from Rev A = 10, so Rev F = 15.
inline constexpr int revisionB = 11;
inline constexpr int revisionF = 15;
inline constexpr int revisionH = 17;

struct Address {
    uint32_t crate = 0;
    uint32_t slot = 0;
    uint32_t channel = 0;
    bool operator==(const Address &) const = default;
};

// Rev H modules have more than 16 channels, so they use the 12 address bits
// differently:
//             crate       slot       channel
//   B to G    bits 8-11   bits 4-7   bits 0-3
//   H         bits 10-11  bits 6-9   bits 0-5
constexpr bool hasWideChannelField(int revision) { return revision >= revisionH; }

constexpr Address decodeAddress(uint32_t word0, int revision)
{
    if (hasWideChannelField(revision))
        return {(word0 >> 10) & 0x3, (word0 >> 6) & 0xF, word0 & 0x3F};
    return {(word0 >> 8) & 0xF, (word0 >> 4) & 0xF, word0 & 0xF};
}

constexpr uint32_t encodeAddress(const Address &a, int revision)
{
    if (hasWideChannelField(revision))
        return ((a.crate & 0x3) << 10) | ((a.slot & 0xF) << 6) | (a.channel & 0x3F);
    return ((a.crate & 0xF) << 8) | ((a.slot & 0xF) << 4) | (a.channel & 0xF);
}

constexpr uint32_t headerWords(uint32_t word0) { return (word0 >> 12) & 0x1F; }
constexpr uint32_t eventWords(uint32_t word0) { return (word0 >> 17) & 0x3FFF; }
constexpr uint32_t traceSamples(uint32_t word3) { return (word3 >> 16) & 0x7FFF; }

constexpr uint64_t timestampTicks(uint32_t word1, uint32_t word2)
{
    return (uint64_t(word2 & 0xFFFF) << 32) | word1;
}

// Length of one timestamp tick. The timestamp counts FPGA clock cycles:
// 125 MHz for the 250 MSPS modules and 100 MHz for the others.
constexpr int64_t nanosecondsPerTick(int adcMsps) { return adcMsps == 250 ? 8 : 10; }

// True if the first four words are consistent with each other.
constexpr bool isPlausibleHeader(const uint32_t *w)
{
    const uint32_t header = headerWords(w[0]);
    return header >= minimumEventWords && header <= maximumHeaderWords && header % 2 == 0 &&
           eventWords(w[0]) == header + traceSamples(w[3]) / 2;
}

} // namespace ocldaq
