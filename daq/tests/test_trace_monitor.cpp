#include "hardware/simulated_crate.h"
#include "helpers.h"
#include "readout/trace_monitor.h"

#include <doctest.h>

using namespace ocldaq;

namespace {

void add(std::vector<uint32_t> &data, const std::vector<uint32_t> &event)
{
    data.insert(data.end(), event.begin(), event.end());
}

} // namespace

TEST_SUITE_BEGIN("trace_monitor");

TEST_CASE("the newest trace of a channel is given once")
{
    const auto modules = SimulatedCrate::defaultModules();
    TraceMonitor monitor;
    monitor.start(modules);

    auto event = makeEvent(modules[0], 3, 1000, 4);
    event[0] |= 1u << 31; // pile-up
    event[4] = 11 | (22 << 16);
    event[5] = 33 | (44 << 16);
    std::vector<uint32_t> data;
    add(data, makeEvent(modules[0], 3, 500, 4));
    add(data, event);
    add(data, makeEvent(modules[0], 3, 1500)); // has no trace
    add(data, makeEvent(modules[1], 3, 2000, 8));
    add(data, makeEvent(modules[3], 31, 3000, 6)); // Rev H has another address layout

    monitor.look(data); // nobody has asked yet
    CHECK_FALSE(monitor.next(0, 3));
    CHECK_FALSE(monitor.next(3, 31));
    monitor.look(data);
    const auto trace = monitor.next(0, 3);
    REQUIRE(trace);
    CHECK(trace->samples == std::vector<uint16_t>{11, 22, 33, 44});
    CHECK(trace->seconds == doctest::Approx(8e-6)); // 8 ns per tick
    CHECK(trace->step == doctest::Approx(0.004));
    CHECK(trace->energy == 1000);
    CHECK(trace->pileUp);
    CHECK_FALSE(trace->outOfRange);
    CHECK_FALSE(monitor.next(0, 3));
    CHECK(monitor.next(3, 31)->samples.size() == 6);
    CHECK_FALSE(monitor.next(1, 3)); // was not watched

    monitor.look(data);
    monitor.start(modules);
    CHECK_FALSE(monitor.next(0, 3)); // from the previous run
}

TEST_SUITE_END();
