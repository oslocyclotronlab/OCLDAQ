#include "hardware/simulated_crate.h"
#include "helpers.h"
#include "readout/time_sorter.h"

#include <doctest.h>

#include <algorithm>
#include <chrono>
#include <random>

using namespace ocldaq;

namespace {

bool isSorted(const std::vector<FoundEvent> &events)
{
    return std::is_sorted(events.begin(), events.end(),
                          [](const auto &a, const auto &b) { return a.time < b.time; });
}

} // namespace

TEST_SUITE_BEGIN("time_sorter");

TEST_CASE("events from modules with different clocks are merged")
{
    const auto modules = SimulatedCrate::defaultModules();
    TimeSorter sorter(modules);
    sorter.add(1, makeEvent(modules[1], 0, 100)); // 1000 ns
    sorter.add(0, makeEvent(modules[0], 0, 124)); // 992 ns
    sorter.add(3, makeEvent(modules[3], 20, 126)); // 1008 ns
    std::vector<uint32_t> out;
    sorter.takeAll(out);
    const auto events = findEvents(out, modules);
    REQUIRE(events.size() == 3);
    CHECK(events[0].module == 0);
    CHECK(events[1].module == 1);
    CHECK(events[2].module == 3);
}

TEST_CASE("events wait until all modules have caught up")
{
    const auto modules = SimulatedCrate::defaultModules();
    TimeSorter sorter({modules[0], modules[1]});
    std::vector<uint32_t> out;
    sorter.add(0, makeEvent(modules[0], 0, 1'000'000)); // 8 ms
    sorter.takeReady(out);
    CHECK(out.empty()); // module 1 could still send something earlier
    sorter.add(1, makeEvent(modules[1], 0, 900'000)); // 9 ms
    sorter.takeReady(out);
    CHECK(out.empty()); // module 0 could still send something at 7.95 ms
    sorter.add(0, makeEvent(modules[0], 0, 1'200'000)); // 9.6 ms
    sorter.takeReady(out);
    CHECK(findEvents(out, modules).size() == 1);
}

TEST_CASE("a module without events does not block the others")
{
    const auto modules = SimulatedCrate::defaultModules();
    TimeSorter sorter(modules);
    std::vector<uint32_t> out;
    sorter.add(0, makeEvent(modules[0], 0, 0));
    sorter.add(0, makeEvent(modules[0], 0, 125'000'000)); // 1 s
    sorter.takeReady(out);
    CHECK(findEvents(out, modules).size() == 1);
}

TEST_CASE("late events are kept and counted")
{
    const auto modules = SimulatedCrate::defaultModules();
    TimeSorter sorter({modules[0]});
    std::vector<uint32_t> out;
    sorter.add(0, makeEvent(modules[0], 0, 1'000'000));
    sorter.add(0, makeEvent(modules[0], 0, 2'000'000));
    sorter.takeReady(out);
    sorter.add(0, makeEvent(modules[0], 0, 1));
    sorter.takeAll(out);
    CHECK(sorter.lateEvents() == 1);
    CHECK(findEvents(out, modules).size() == 3);
}

TEST_CASE("data that is cut anywhere is put together again")
{
    const auto modules = SimulatedCrate::defaultModules();
    std::vector<uint32_t> words;
    for (uint64_t i = 0; i < 200; ++i) {
        const auto event = makeEvent(modules[0], int(i % 16), i, uint32_t(i % 20) * 2);
        words.insert(words.end(), event.begin(), event.end());
    }
    std::mt19937 random(1);
    TimeSorter sorter({modules[0]});
    for (size_t at = 0; at < words.size();) {
        const size_t count = std::min<size_t>(random() % 9, words.size() - at);
        sorter.add(0, std::span(words).subspan(at, count));
        at += count;
    }
    std::vector<uint32_t> out;
    sorter.takeAll(out);
    CHECK(out == words);
    CHECK(sorter.badWords() == 0);
}

TEST_CASE("damaged data costs only the damaged part")
{
    const auto modules = SimulatedCrate::defaultModules();
    TimeSorter sorter({modules[0]});
    auto words = makeEvent(modules[0], 0, 1);
    words.insert(words.end(), {0xDEADBEEF, 0, 12345});
    const auto good = makeEvent(modules[0], 1, 2);
    words.insert(words.end(), good.begin(), good.end());
    sorter.add(0, words);
    std::vector<uint32_t> out;
    sorter.takeAll(out);
    CHECK(sorter.badWords() == 3);
    CHECK(findEvents(out, modules).size() == 2);
}

TEST_CASE("generated events come out complete and sorted")
{
    SimulatedCrate::Options options;
    options.eventsPerSecond = 100'000;
    options.manualTime = true;
    SimulatedCrate crate(options);
    // Traces in one module, charge integrals in another.
    for (int channel = 0; channel < 16; ++channel) {
        crate.writeChannelParameter(0, channel, "CHANNEL_CSRA", 1 << 8);
        crate.writeChannelParameter(1, channel, "CHANNEL_CSRA", (1 << 9) | (1 << 12));
    }
    TimeSorter sorter(crate.modules());
    crate.startRun();
    std::vector<uint32_t> out, buffer;
    for (int step = 0; step < 100; ++step) {
        crate.advance(0.01);
        for (int module = 0; module < 4; ++module) {
            buffer.clear();
            crate.readFifo(module, buffer);
            sorter.add(module, buffer);
        }
        sorter.takeReady(out);
    }
    crate.endRun();
    for (int module = 0; module < 4; ++module) {
        buffer.clear();
        crate.readFifo(module, buffer);
        sorter.add(module, buffer);
    }
    sorter.takeAll(out);

    const auto events = findEvents(out, crate.modules());
    CHECK(events.size() > 100'000);
    CHECK(events.size() == crate.eventsGenerated());
    CHECK(isSorted(events));
    CHECK(sorter.lateEvents() == 0);
    CHECK(sorter.badWords() == 0);
}

TEST_CASE("the sorter is faster than the PCI bus" * doctest::skip())
{
    // The smallest events are the hardest: 133 MB/s is 8.3 million per second.
    const auto modules = SimulatedCrate::defaultModules();
#ifdef NDEBUG
    constexpr uint64_t steps = 200; // 1 s of data
#else
    constexpr uint64_t steps = 60; // the speed means nothing here, so save time
#endif
    constexpr uint64_t eventsPerStep = 10'000;
    std::vector<std::vector<uint32_t>> chunks;
    for (uint64_t step = 0; step < steps; ++step)
        for (const auto &module : modules) {
            auto &chunk = chunks.emplace_back();
            for (uint64_t i = 0; i < eventsPerStep; ++i) {
                const uint64_t ns = (step * eventsPerStep + i) * 480;
                const auto event = makeEvent(
                    module, 0, ns / uint64_t(nanosecondsPerTick(module.adcMsps)));
                chunk.insert(chunk.end(), event.begin(), event.end());
            }
        }

    // With a silent module nothing leaves before the maximum delay, which is
    // the most expensive case.
    for (const bool silent : {false, true}) {
        TimeSorter sorter(modules);
        size_t bytes = 0;
        const auto start = std::chrono::steady_clock::now();
        for (size_t i = 0; i < chunks.size(); ++i) {
            if (!(silent && i % 4 == 3)) {
                sorter.add(int(i % 4), chunks[i]);
                bytes += chunks[i].size() * 4;
            }
            if (i % 4 == 3) {
                std::vector<uint32_t> out;
                sorter.takeReady(out);
            }
        }
        const std::chrono::duration<double> time = std::chrono::steady_clock::now() - start;
        const double speed = double(bytes) / 1e6 / time.count();
        MESSAGE(std::string(silent ? "one silent module: " : "all modules busy: "), speed, " MB/s");
#ifdef NDEBUG
        CHECK(speed > 133);
#endif
    }
}

TEST_SUITE_END();
