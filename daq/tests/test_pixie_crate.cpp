// Tests against XIA's simulated modules: slots 2 to 5, where slot 5 is a Rev H
// with 32 channels. This checks our use of the SDK, but not real hardware.
//
// The SDK can open the crate only once per program, so CTest runs every test
// here separately. Test names are listed in CMakeLists.txt.
#include "config/settings.h"
#include "hardware/parameters.h"
#include "hardware/pixie_crate.h"
#include "helpers.h"
#include "readout/run.h"
#include "readout/service.h"

#include <doctest.h>

#include <atomic>
#include <thread>

using namespace ocldaq;

TEST_CASE("the simulated modules are found and booted")
{
    PixieCrate crate(true);
    crate.boot({});
    const auto modules = crate.modules();
    REQUIRE(modules.size() == 4);
    CHECK(modules[0].slot == 2);
    CHECK(modules[0].revision == 15);
    CHECK(modules[0].adcMsps == 250);
    CHECK(modules[1].adcMsps == 500);
    CHECK(modules[3].revision == 17);
    CHECK(modules[3].channels == 32);
}

TEST_CASE("a second crate is refused")
{
    {
        PixieCrate crate(true);
        crate.boot({});
        CHECK_NOTHROW(crate.boot({}));
    }
    PixieCrate second(true);
    CHECK_THROWS_WITH_AS(second.boot({}), doctest::Contains("only once"), HardwareError);
}

TEST_CASE("SDK errors become exceptions with an explanation")
{
    PixieCrate crate(true);
    crate.boot({});
    CHECK_THROWS_WITH_AS(crate.readChannelParameter(0, 0, "NO_SUCH_PARAMETER"),
                         doctest::Contains("NO_SUCH_PARAMETER"), HardwareError);
    CHECK_THROWS_AS(crate.readModuleParameter(17, "MODULE_CSRB"), HardwareError);
}

// Trace length and delay are not tested: the SDK limits them to the size of a
// memory that the simulated modules report as 0.
TEST_CASE("parameters give the same result when they are read and written again")
{
    CrateSettings wanted;
    for (const int slot : {2, 3, 4, 5})
        wanted.modules.push_back({slot,
                                  {{"SLOW_FILTER_RANGE", 3}, {"FAST_FILTER_RANGE", 0}},
                                  {{"TRIGGER_RISETIME", {0.104}},
                                   {"TRIGGER_FLATTOP", {0.048}},
                                   {"TRIGGER_THRESHOLD", {37}},
                                   {"ENERGY_RISETIME", {4.2}},
                                   {"ENERGY_FLATTOP", {1.1}},
                                   {"TAU", {47.3}},
                                   {"CFDDelay", {0.08}},
                                   {"QDCLen0", {0.4}},
                                   {"CHANNEL_CSRA", {260}},
                                   {"MultiplicityMaskL", {4294967295.0}}}});
    // Only in one module, because offsets are slow to write.
    wanted.modules[0].channels["VOFFSET"] = {-0.31};

    PixieCrate crate(true);
    crate.boot(wanted);
    for (const auto &change : applyParameters(crate, wanted))
        if (change.channel <= 0)
            MESSAGE("slot ", change.slot, " ", change.name, ": ", change.requested, " -> ",
                    change.actual);
    CrateSettings first;
    first.modules = readParameters(crate);
    CHECK(first.modules[0].channels["TAU"][0] == doctest::Approx(47.3));
    CHECK(first.modules[0].channels["VOFFSET"][5] == doctest::Approx(-0.31).epsilon(0.001));
    CHECK(first.modules[3].channels["ENERGY_RISETIME"][31] == doctest::Approx(4.2).epsilon(0.02));

    // The defaults of a few parameters are values that cannot be written. They
    // become valid the first time.
    applyParameters(crate, first);
    first.modules = readParameters(crate);

    crate.boot(first); // back to the defaults
    CHECK(crate.readChannelParameter(0, 0, "TAU") != doctest::Approx(47.3));
    applyParameters(crate, first);
    const auto second = readParameters(crate);
    REQUIRE(second.size() == first.modules.size());
    for (size_t i = 0; i < second.size(); ++i) {
        CHECK(second[i].parameters == first.modules[i].parameters);
        for (const auto &[name, values] : second[i].channels) {
            INFO("slot ", second[i].slot, " ", name);
            CHECK(values == first.modules[i].channels[name]);
        }
    }
}

TEST_CASE("changing one parameter does not change the others")
{
    CrateSettings settings;
    settings.modules = {{2,
                         {{"SLOW_FILTER_RANGE", 2}},
                         {{"TRIGGER_RISETIME", {0.104}},
                          {"TRIGGER_THRESHOLD", {40}},
                          {"ENERGY_RISETIME", {2.0}},
                          {"ENERGY_FLATTOP", {0.96}}}}};
    const TemporaryDirectory directory;
    Service service(std::make_unique<PixieCrate>(true), directory.path);
    const auto isReady = [&] { return service.status().state == State::ready; };
    service.boot(settings);
    for (int i = 0; i < 3000 && !isReady(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(isReady());
    const auto value = [&](const char *name) {
        return service.settings().modules[0].channels.at(name)[3];
    };
    CHECK(value("TRIGGER_THRESHOLD") == doctest::Approx(40).epsilon(0.01));
    CHECK(value("ENERGY_RISETIME") == doctest::Approx(2.0).epsilon(0.02));

    // The SDK alone would give a threshold of 20 here.
    service.apply({{}, {}, {{2, {}, {{"TRIGGER_RISETIME", {0.208}}}}}});
    CHECK(value("TRIGGER_RISETIME") == doctest::Approx(0.208));
    CHECK(value("TRIGGER_THRESHOLD") == doctest::Approx(40).epsilon(0.01));

    // And here an energy rise time of 4.
    service.apply({{}, {}, {{2, {{"SLOW_FILTER_RANGE", 3}}, {}}}});
    CHECK(service.settings().modules[0].parameters.at("SLOW_FILTER_RANGE") == 3);
    CHECK(value("ENERGY_RISETIME") == doctest::Approx(2.0).epsilon(0.02));
    CHECK(value("TRIGGER_THRESHOLD") == doctest::Approx(40).epsilon(0.01));
}

TEST_CASE("a run can be started and stopped")
{
    // One of the modules must lead. The others can be left out of the settings.
    CrateSettings settings;
    settings.modules = {{3, {{"MODULE_CSRB", 64}}, {}}};
    const TemporaryDirectory directory;
    PixieCrate crate(true);
    crate.boot(settings);
    RunOptions options;
    options.name = "test";
    options.directory = directory.path;
    options.duration = std::chrono::duration<double>(1.2);
    const std::atomic<bool> stop = false;

    CHECK_THROWS_WITH(takeRun(crate, settings, options, stop), doctest::Contains("chassis master"));
    CHECK(std::filesystem::is_empty(directory.path)); // refused before making any files

    applyParameters(crate, settings);
    const auto result = takeRun(crate, settings, options, stop);
    CHECK(result.error == "");
    CHECK(result.statistics.size() == 4);
    CHECK_FALSE(crate.runActive());
}

// The simulated modules give no signal, so only the calls are tested.
TEST_CASE("traces and baselines can be read")
{
    PixieCrate crate(true);
    crate.boot({});
    crate.writeChannelParameter(0, 2, "XDT", 0.16);
    const auto trace = crate.adcTraces(0, {2}).front();
    CHECK(trace.samples.size() == 8192);
    CHECK(trace.step == doctest::Approx(0.16));
    CHECK(crate.adcTraces(3, {0, 31}).back().samples.size() == 8192); // Rev H
    const auto baselines = crate.baselines(0, {15}).front();
    CHECK(baselines.values.size() == 3640);
    CHECK(baselines.times.size() == 3640);
    CHECK_THROWS_WITH_AS(crate.baselines(3, {0}), doctest::Contains("Rev H"), HardwareError);
    CHECK_THROWS_AS(crate.adcTraces(0, {16}), HardwareError);
}

TEST_CASE("energy histograms and tuning")
{
    PixieCrate crate(true);
    crate.boot({});
    crate.startHistogramRun(1);
    CHECK(crate.runActive());
    CHECK(crate.energyHistogram(1, 3).size() == 32768);
    crate.endRun();
    CHECK_FALSE(crate.runActive());
    CHECK(crate.energyHistogram(1, 3).size() == 32768); // also after the run
    // Without a limit from us, the modules stop after 10 s.
    CHECK(crate.readModuleParameter(1, "HOST_RT_PRESET") == 0x47C34F80); // 99999 s
    CHECK(crate.readModuleParameter(1, "SYNCH_WAIT") == 0);

    CHECK_THROWS_WITH_AS(crate.findBaselineCut(3, 0), doctest::Contains("Rev H"), HardwareError);
    crate.findBaselineCut(0, 2);
}
