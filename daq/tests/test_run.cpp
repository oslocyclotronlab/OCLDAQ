#include "format/run_file.h"
#include "hardware/simulated_crate.h"
#include "helpers.h"
#include "readout/run.h"

#include <doctest.h>
#include <yaml-cpp/yaml.h>

#include <fstream>

using namespace ocldaq;

namespace {

std::vector<uint32_t> readEvents(const std::vector<std::filesystem::path> &paths)
{
    std::vector<uint32_t> words;
    for (const auto &path : paths) {
        std::ifstream file(path, std::ios::binary);
        readHeader(file);
        uint32_t word;
        while (file.read(reinterpret_cast<char *>(&word), 4))
            words.push_back(word);
    }
    return words;
}

// Fails after a number of reads, like a crate that is switched off.
class FailingCrate : public SimulatedCrate {
public:
    using SimulatedCrate::SimulatedCrate;
    size_t readFifo(int module, std::vector<uint32_t> &data) override
    {
        if (++reads > 400)
            throw HardwareError("the crate is gone");
        return SimulatedCrate::readFifo(module, data);
    }
    int reads = 0;
};

} // namespace

TEST_SUITE_BEGIN("run");

TEST_CASE("a run gives complete files, and its YAML file can be used as settings")
{
    const TemporaryDirectory directory;
    SimulatedCrate::Options generator;
    generator.eventsPerSecond = 50'000;
    SimulatedCrate crate(generator);
    crate.writeChannelParameter(0, 3, "CHANNEL_CSRA", 1 << 8);

    RunOptions options;
    options.name = "test-20261226-120000";
    options.directory = directory.path;
    options.duration = std::chrono::duration<double>(1.0);
    options.maximumFileBytes = 300'000;
    const std::atomic<bool> stop = false;
    const auto result = takeRun(crate, {}, options, stop);

    CHECK(result.error == "");
    CHECK(result.events == crate.eventsGenerated());
    CHECK(result.events > 30'000);
    CHECK(result.lateEvents == 0);
    CHECK(result.badWords == 0);
    CHECK(result.files.size() > 1);
    const auto events = findEvents(readEvents(result.files), crate.modules());
    CHECK(events.size() == result.events);
    for (size_t i = 1; i < events.size(); ++i)
        REQUIRE(events[i - 1].time <= events[i].time);

    const auto path = directory.path / options.name / (options.name + ".yml");
    const auto yaml = YAML::LoadFile(path.string());
    CHECK(yaml["run"]["state"].as<std::string>() == "finished");
    CHECK(yaml["run"]["events"].as<uint64_t>() == result.events);
    CHECK(yaml["hardware"].size() == 4);
    CHECK(yaml["hardware"][3]["output_count_rate"].size() == 32);
    const auto settings = loadCrateSettings(path.string());
    REQUIRE(settings.modules.size() == 4);
    CHECK(settings.modules[0].channels.at("CHANNEL_CSRA")[3] == 256);
}

TEST_CASE("if the hardware fails, the data taken so far is saved")
{
    const TemporaryDirectory directory;
    FailingCrate crate(SimulatedCrate::Options{});
    RunOptions options;
    options.name = "test";
    options.directory = directory.path;
    const std::atomic<bool> stop = false;
    const auto result = takeRun(crate, {}, options, stop);

    CHECK(result.error == "the crate is gone");
    CHECK(result.events > 0);
    CHECK(findEvents(readEvents(result.files), crate.modules()).size() == result.events);
    const auto yaml = YAML::LoadFile((directory.path / "test" / "test.yml").string());
    CHECK(yaml["run"]["state"].as<std::string>() == "failed");
}

TEST_SUITE_END();
