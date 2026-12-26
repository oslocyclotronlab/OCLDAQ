#include "config/settings.h"
#include "hardware/parameters.h"
#include "hardware/simulated_crate.h"
#include "helpers.h"

#include <doctest.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>

using namespace ocldaq;

TEST_SUITE_BEGIN("settings");

TEST_CASE("settings survive being saved and loaded")
{
    CrateSettings settings;
    settings.firmware.push_back({35921, 15, 250, 16, "sys.bin", "fippi.bin", "dsp.ldr", "dsp.var"});
    settings.fifo = FifoSettings{};
    settings.fifo->buffers = 500;
    settings.modules.push_back({2, {{"SLOW_FILTER_RANGE", 3}, {"MODULE_CSRB", 4294967295u}},
                                {{"TAU", {50.1, 1.0 / 3.0}}, {"VOFFSET", {-0.25}}}});

    const TemporaryDirectory directory;
    const auto path = (directory.path / "crate.yml").string();
    saveCrateSettings(path, settings);
    const auto copy = loadCrateSettings(path);
    REQUIRE(copy.firmware.size() == 1);
    CHECK(copy.firmware[0].version == 35921);
    CHECK(copy.firmware[0].var == "dsp.var");
    CHECK(copy.fifo->buffers == 500);
    REQUIRE(copy.modules.size() == 1);
    CHECK(copy.modules[0].slot == 2);
    CHECK(copy.modules[0].parameters == settings.modules[0].parameters);
    CHECK(copy.modules[0].channels == settings.modules[0].channels); // exactly equal
}

TEST_CASE("mistakes in the file are reported")
{
    const auto parse = [](const char *text) { return parseCrateSettings(YAML::Load(text)); };
    CHECK_NOTHROW(parse("modules: [{slot: 2, channels: {TAU: 50}}]"));
    CHECK_THROWS(parse("modulse: []"));
    CHECK_THROWS(parse("modules: [{channels: {TAU: 50}}]"));          // no slot
    CHECK_THROWS(parse("modules: [{slot: 2, channels: {TAU: abc}}]")); // not a number
    CHECK_THROWS(parse("modules: [{slot: 2, parameters: {CrateID: -1}}]"));
    CHECK_THROWS(loadCrateSettings("/does/not/exist.yml"));
}

TEST_CASE("values that the SDK would misinterpret are refused")
{
    SimulatedCrate crate(SimulatedCrate::Options{});
    const auto apply = [&crate](ModuleSettings module) {
        applyParameters(crate, {{}, {}, {std::move(module)}});
    };
    CHECK_NOTHROW(apply({2, {}, {{"TAU", {40}}}}));
    CHECK(crate.readChannelParameter(0, 15, "TAU") == doctest::Approx(40));
    CHECK_NOTHROW(apply({2, {}, {{"VOFFSET", {-1}}}}));

    CHECK_THROWS(apply({2, {}, {{"TAU", {-1}}}}));
    CHECK_THROWS(apply({2, {}, {{"VOFFSET", {-2}}}}));
    CHECK_THROWS(apply({2, {}, {{"TAU", {std::nan("")}}}}));
    CHECK_THROWS(apply({2, {}, {{"TAUU", {1}}}}));
    CHECK_THROWS(apply({2, {}, {{"TAU", {1, 2, 3}}}})); // 16 channels
    CHECK_THROWS(apply({2, {{"IN_SYNCH", 1}}, {}}));     // set by the DAQ
    CHECK_THROWS(apply({9, {}, {}}));                    // empty slot
}

TEST_CASE("exactly one module must lead the runs")
{
    SimulatedCrate crate(SimulatedCrate::Options{});
    CHECK_NOTHROW(checkRunLeader(crate));
    crate.writeModuleParameter(1, "MODULE_CSRB", 64);
    CHECK_THROWS(checkRunLeader(crate));
    crate.writeModuleParameter(0, "MODULE_CSRB", 1);
    CHECK_NOTHROW(checkRunLeader(crate));
    crate.writeModuleParameter(1, "MODULE_CSRB", 0);
    CHECK_THROWS(checkRunLeader(crate));
}

TEST_CASE("modules whose addresses overlap are refused")
{
    auto modules = SimulatedCrate::defaultModules();
    CHECK_NOTHROW(checkAddresses(modules));
    modules[3].crateId = 0; // Rev H in slot 5 now looks like slots 20 and 21
    CHECK_NOTHROW(checkAddresses(modules));
    modules[3].slot = 2; // Rev H slot 2 looks like Rev F slot 8 or 9
    modules[0].slot = 8;
    CHECK_THROWS(checkAddresses(modules));
    modules[3].crateId = 1;
    CHECK_NOTHROW(checkAddresses(modules));
}

TEST_SUITE_END();
