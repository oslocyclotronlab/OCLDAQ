// Small calculations for the scope. The analysis of traces is done in the web
// browser: see control/static/analysis.js.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ocldaq {

// True if something in the trace stands out from the noise, up or down.
bool hasPulse(std::span<const uint16_t> trace);

// A shorter version of a trace for a small plot: the lowest and highest value
// of every part, so that short pulses are still seen. Gives 2 * parts values.
std::vector<uint16_t> envelope(std::span<const uint16_t> trace, size_t parts);

// Adds up groups of bins, so that `bins` are left.
std::vector<uint64_t> rebin(std::span<const uint32_t> histogram, size_t bins);

} // namespace ocldaq
