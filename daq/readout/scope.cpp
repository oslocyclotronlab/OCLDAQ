#include "readout/scope.h"

#include <algorithm>
#include <cmath>

namespace ocldaq {
namespace {

double median(std::vector<double> values)
{
    const auto middle = values.begin() + std::ptrdiff_t(values.size() / 2);
    std::nth_element(values.begin(), middle, values.end());
    return *middle;
}

} // namespace

bool hasPulse(std::span<const uint16_t> trace)
{
    if (trace.empty())
        return false;
    // The median is a good baseline also if part of the trace is a slow decay.
    const double baseline = median({trace.begin(), trace.end()});
    std::vector<double> deviations;
    deviations.reserve(trace.size());
    for (const uint16_t sample : trace)
        deviations.push_back(std::abs(sample - baseline));
    const double largest = *std::max_element(deviations.begin(), deviations.end());
    // This factor gives the standard deviation, for Gaussian noise.
    const double noise = 1.4826 * median(std::move(deviations));
    return largest > std::max(10 * noise, 20.0);
}

std::vector<uint16_t> envelope(std::span<const uint16_t> trace, size_t parts)
{
    std::vector<uint16_t> result;
    parts = std::min(parts, trace.size());
    for (size_t i = 0; i < parts; ++i) {
        const size_t from = i * trace.size() / parts;
        const size_t to = (i + 1) * trace.size() / parts;
        const auto part = trace.subspan(from, to - from);
        const auto [low, high] = std::minmax_element(part.begin(), part.end());
        // In the order they came, so that the line does not jump back.
        result.push_back(low < high ? *low : *high);
        result.push_back(low < high ? *high : *low);
    }
    return result;
}

std::vector<uint64_t> rebin(std::span<const uint32_t> histogram, size_t bins)
{
    std::vector<uint64_t> result(std::min(bins, histogram.size()), 0);
    for (size_t i = 0; i < histogram.size(); ++i)
        result[i * result.size() / histogram.size()] += histogram[i];
    return result;
}

} // namespace ocldaq
