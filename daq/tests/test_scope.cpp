#include "readout/scope.h"

#include <doctest.h>

#include <cmath>
#include <random>

using namespace ocldaq;

TEST_SUITE_BEGIN("scope");

TEST_CASE("a pulse is told from noise")
{
    std::mt19937 engine(1);
    std::normal_distribution<double> noise(1000, 5);
    std::vector<uint16_t> trace(8192);
    for (auto &sample : trace)
        sample = uint16_t(noise(engine));
    CHECK_FALSE(hasPulse(trace));
    CHECK_FALSE(hasPulse(std::vector<uint16_t>(8192, 1000)));
    CHECK_FALSE(hasPulse({}));

    auto up = trace, down = trace;
    for (size_t i = 0; i < 2000; ++i) {
        const double height = 200 * std::exp(-double(i) / 500);
        up[4000 + i] = uint16_t(up[4000 + i] + height);
        down[4000 + i] = uint16_t(down[4000 + i] - height); // wrong polarity
    }
    CHECK(hasPulse(up));
    CHECK(hasPulse(down));
}

TEST_CASE("a short pulse is still there in the small plot")
{
    std::vector<uint16_t> trace(8192, 10);
    trace[5000] = 900;
    trace[5001] = 3;
    const auto small = envelope(trace, 400);
    REQUIRE(small.size() == 800);
    size_t high = 0;
    while (high < small.size() && small[high] != 900)
        ++high;
    REQUIRE(high + 1 < small.size());
    CHECK(small[high + 1] == 3); // comes after the high one in the trace
    CHECK(envelope(std::vector<uint16_t>{1, 2}, 400).size() == 4);
    CHECK(envelope({}, 400).empty());
}

TEST_CASE("no counts are lost when bins are added up")
{
    std::vector<uint32_t> histogram(32768, 1);
    histogram[32767] = 7;
    const auto small = rebin(histogram, 512);
    REQUIRE(small.size() == 512);
    CHECK(small[0] == 64);
    CHECK(small[511] == 70);
    CHECK(rebin({}, 512).empty());
}

TEST_SUITE_END();
