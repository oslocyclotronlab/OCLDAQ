#include "online/live_sort.h"

#include "format/list_mode.h"

#include <cstdlib>
#include <iostream>
#include <map>
#include <stdexcept>

namespace ocldaq {
namespace {

constexpr uint32_t addressMask = 0xFFF; // crate, slot and channel
constexpr uint32_t maximumCrates = 2;   // in XIA2tree

YAML::Node load(const std::string &path)
{
    try {
        return YAML::LoadFile(path);
    } catch (const std::exception &error) {
        throw std::runtime_error("cannot read the calibration file " + path + ": " + error.what());
    }
}

OCL::ConfigManager makeCalibration(const std::string &path)
{
    const auto file = load(path);
    try {
        return OCL::ConfigManager(file);
    } catch (const std::exception &error) {
        throw std::runtime_error("there is something wrong in the calibration file " + path +
                                 ": " + error.what());
    }
}

} // namespace

LiveSort::LiveSort(const SortOptions &options, const RunFileHeader &run)
    : calibration(makeCalibration(options.calibration)), range(options.range),
      configuration(load(options.calibration), options.trigger, options.sortType, range),
      known(addressMask + 1, false)
{
    compareWithModules(load(options.calibration), run.modules);

    Task::PipelineOptions choices;
    choices.coincidence_time = options.coincidenceTime;
    choices.split_time = options.splitTime;
    choices.user_sort = options.userSort;
    choices.histograms_3d = false; // 12 GB of memory
    pipeline.emplace(input, calibration, configuration, choices);
    for (auto *task : pipeline->GetTasks())
        threads.emplace_back([task] {
            try {
                task->Run();
            } catch (const std::exception &error) {
                // The other tasks would wait for this one forever.
                std::cerr << "The sort failed: " << error.what() << std::endl;
                std::_Exit(1);
            }
        });
}

LiveSort::~LiveSort() { finish(); }

void LiveSort::compareWithModules(const YAML::Node &setup, const std::vector<ModuleInfo> &modules)
{
    std::map<std::pair<uint32_t, int>, int> speeds; // of crate and slot, in the file
    for (const auto &crate : setup["setup"]["crates"])
        for (const auto &slot : crate["slots"])
            speeds[{crate["crate"].as<uint32_t>(), slot["slot"].as<int>()}] =
                slot["speed"].as<int>();

    for (const auto &module : modules) {
        const std::string name = "Slot " + std::to_string(module.slot);
        if (hasWideChannelField(module.revision)) {
            problems.push_back(name + " is not sorted: XIA2tree cannot read data from Rev H.");
            continue;
        }
        const auto found = speeds.find({module.crateId, module.slot});
        if (module.crateId >= maximumCrates || found == speeds.end()) {
            problems.push_back(name + " is not sorted: it is not in the calibration file (crate " +
                               std::to_string(module.crateId) + ").");
            continue;
        }
        if (found->second != module.adcMsps) // the time unit depends on it
            problems.push_back(name + " has " + std::to_string(module.adcMsps) +
                               " MSPS, but the calibration file says " +
                               std::to_string(found->second) + ". All its times are wrong.");
        for (uint32_t channel = 0; channel < uint32_t(module.channels); ++channel)
            known[encodeAddress({module.crateId, uint32_t(module.slot), channel},
                                module.revision)] = true;
    }
}

void LiveSort::add(std::span<const uint32_t> events)
{
    uint64_t used = 0, ignored = 0;
    for (size_t at = 0; at < events.size(); at += eventWords(events[at])) {
        const auto *hit = reinterpret_cast<const XIA_base_t *>(events.data() + at);
        if (known[events[at] & addressMask] && calibration.keep(hit)) {
            input.push(calibration(hit));
            ++used;
        } else {
            ++ignored;
        }
    }
    input.flush();
    hitCount += used;
    ignoredCount += ignored;
}

void LiveSort::finish()
{
    if (threads.empty())
        return;
    input.mark_as_finish();
    for (auto &thread : threads)
        thread.join();
    threads.clear();
}

void LiveSort::read(const std::function<void(Histograms &)> &reader)
{
    pipeline->ReadHistograms(reader);
}

} // namespace ocldaq
