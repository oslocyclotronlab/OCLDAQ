// What the web interface can ask for about the histograms, as copies that are
// small enough to send.
#pragma once

#include "online/live_sort.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace ocldaq {

struct AxisInfo {
    std::string title;
    size_t bins = 0;
    double from = 0;
    double to = 0;
};

struct HistogramInfo {
    std::string id; // folder/name; in XIA2tree's output file it has the same place
    std::string title;
    AxisInfo x;
    std::optional<AxisInfo> y; // only if there are two dimensions
    uint64_t entries = 0;
};

std::vector<HistogramInfo> listHistograms(LiveSort &sort);

struct ViewRequest {
    std::string id;
    // Only this part, in the unit of the axes. Empty: everything.
    std::optional<double> xFrom, xTo, yFrom, yTo;
    // Add up bins, so that there are at most this many.
    size_t xBins = 4096, yBins = 256;
    // For two dimensions: add up all of the other axis. 'x', 'y' or 0 for neither.
    char project = 0;
};

struct HistogramView {
    HistogramInfo info;
    AxisInfo x, y; // the part that is in `counts`. `y` is only used for two dimensions
    size_t xTogether = 1, yTogether = 1; // number of bins of the histogram in one here
    bool twoDimensions = false;
    std::vector<int64_t> counts; // all x for the first y, all x for the next y, ...
};

// Throws std::invalid_argument if there is no such histogram.
HistogramView viewHistogram(LiveSort &sort, const ViewRequest &request);

// All histograms that have counts, as a ROOT file.
void writeRootFile(LiveSort &sort, const std::filesystem::path &path);

} // namespace ocldaq
