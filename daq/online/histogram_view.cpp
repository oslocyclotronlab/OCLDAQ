#include "online/histogram_view.h"

#include <histogram/Histogram1D.h>
#include <histogram/Histogram2D.h>
#include <histogram/RootWriter.h>
#include <norooto/File.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace ocldaq {
namespace {

std::string idOf(const Named &histogram)
{
    const auto path = histogram.GetPath();
    return path.empty() ? histogram.GetName() : path + "/" + histogram.GetName();
}

AxisInfo describe(const Axis &axis)
{
    return {axis.GetTitle(), axis.GetBinCount(), axis.GetLeft(), axis.GetRight()};
}

HistogramInfo describe(const Histogram1D &h)
{
    return {idOf(h), h.GetTitle(), describe(h.GetAxisX()), {}, uint32_t(h.GetEntries())};
}

HistogramInfo describe(const Histogram2D &h)
{
    return {idOf(h), h.GetTitle(), describe(h.GetAxisX()), describe(h.GetAxisY()),
            uint32_t(h.GetEntries())};
}

// Detector types without detectors get histograms without bins.
template <typename Histogram> bool hasBins(const Histogram &h)
{
    if constexpr (requires { h.GetAxisY(); })
        return h.GetAxisX().GetBinCount() > 0 && h.GetAxisY().GetBinCount() > 0;
    else
        return h.GetAxisX().GetBinCount() > 0;
}

// Some of the bins of an axis, numbered from 1 as in the histogram, in groups.
struct Part {
    size_t first = 1, count = 0, together = 1, groups = 0;

    Part(const Axis &axis, std::optional<double> from, std::optional<double> to, size_t maximum)
    {
        const double bins = double(axis.GetBinCount());
        const auto bin = [&](double value) {
            return std::clamp((value - axis.GetLeft()) / axis.GetBinWidth(), 0.0, bins);
        };
        // The small number is for values that are at the edge of a bin.
        const double low = from ? std::floor(bin(*from) + 1e-6) : 0;
        const double high = to ? std::ceil(bin(*to) - 1e-6) : bins;
        first = size_t(std::min(low, bins - 1)) + 1;
        count = size_t(std::max(high - double(first - 1), 1.0));
        together = (count + maximum - 1) / maximum;
        groups = (count + together - 1) / together;
    }
    AxisInfo describe(const Axis &axis) const
    {
        const double left = axis.GetLeft() + double(first - 1) * axis.GetBinWidth();
        return {axis.GetTitle(), groups, left,
                left + double(groups * together) * axis.GetBinWidth()};
    }
};

HistogramView view(Histogram1D &h, const ViewRequest &request)
{
    const Part x(h.GetAxisX(), request.xFrom, request.xTo, request.xBins);
    HistogramView result;
    result.info = describe(h);
    result.x = x.describe(h.GetAxisX());
    result.xTogether = x.together;
    result.counts.resize(x.groups);
    for (size_t i = 0; i < x.count; ++i)
        result.counts[i / x.together] += h.GetBinContent(x.first + i);
    return result;
}

HistogramView view(Histogram2D &h, const ViewRequest &request)
{
    const size_t all = size_t(1) << 40; // so that everything ends up in one group
    const auto maximum = [&](char axis, size_t wanted) {
        return request.project == 0 || request.project == axis ? wanted : 1;
    };
    const Part x(h.GetAxisX(), request.xFrom, request.xTo,
                 std::min(maximum('x', request.xBins), all));
    const Part y(h.GetAxisY(), request.yFrom, request.yTo,
                 std::min(maximum('y', request.yBins), all));
    HistogramView result;
    result.info = describe(h);
    result.twoDimensions = request.project == 0;
    result.counts.resize(x.groups * y.groups);
    for (size_t j = 0; j < y.count; ++j) {
        const auto *row = h.GetRow(y.first + j) + x.first;
        auto *out = result.counts.data() + j / y.together * x.groups;
        for (size_t i = 0; i < x.count; ++i)
            out[i / x.together] += row[i];
    }
    result.x = x.describe(h.GetAxisX());
    result.xTogether = x.together;
    result.y = y.describe(h.GetAxisY());
    result.yTogether = y.together;
    if (request.project == 'y') { // the one axis that is left is always x
        std::swap(result.x, result.y);
        std::swap(result.xTogether, result.yTogether);
    }
    return result;
}

} // namespace

std::vector<HistogramInfo> listHistograms(LiveSort &sort)
{
    std::vector<HistogramInfo> list;
    sort.read([&](Histograms &histograms) {
        for (const auto *h : histograms.GetAll1D())
            if (hasBins(*h))
                list.push_back(describe(*h));
        for (const auto *h : histograms.GetAll2D())
            if (hasBins(*h))
                list.push_back(describe(*h));
    });
    std::sort(list.begin(), list.end(),
              [](const auto &a, const auto &b) { return a.id < b.id; });
    return list;
}

HistogramView viewHistogram(LiveSort &sort, const ViewRequest &request)
{
    if (request.xBins == 0 || request.yBins == 0)
        throw std::invalid_argument("the number of bins must be more than 0");
    std::optional<HistogramView> result;
    sort.read([&](Histograms &histograms) {
        for (auto *h : histograms.GetAll1D())
            if (!result && hasBins(*h) && idOf(*h) == request.id)
                result = view(*h, request);
        for (auto *h : histograms.GetAll2D())
            if (!result && hasBins(*h) && idOf(*h) == request.id)
                result = view(*h, request);
    });
    if (!result)
        throw std::invalid_argument("there is no histogram " + request.id);
    return *result;
}

void writeRootFile(LiveSort &sort, const std::filesystem::path &path)
{
    norooto::FileOptions options;
    options.title = "OCLDAQ online histograms";
    // As XIA2tree does. zlib is much slower for histograms that are mostly empty.
    options.compression =
        norooto::Compression::Available(norooto::Compression::Algorithm::kZSTD)
            ? norooto::Compression::ZSTD(1)
            : norooto::Compression::Default();
    norooto::File file(path.string(), options);
    sort.read([&](Histograms &histograms) { RootWriter::Write(histograms, file.Root()); });
    file.Close();
}

} // namespace ocldaq
