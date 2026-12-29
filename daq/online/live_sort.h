// The sort of one run: XIA2tree's pipeline, filled while the run is recorded.
#pragma once

#include "format/run_file.h"

#include <PhysicalParam/ConfigManager.h>
#include <PhysicalParam/ParticleRange.h>
#include <Tasks/Pipeline.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace ocldaq {

// The same choices as XIA2tree has, with the same default values.
struct SortOptions {
    std::string calibration; // YAML file with the detectors and their calibration
    std::string range;       // file from zrange; empty for the one XIA2tree has
    std::string userSort;    // library with a user sort plugin; empty for none
    DetectorType trigger = DetectorType::eDet;
    CLI::sort_type sortType = CLI::sort_type::coincidence;
    double coincidenceTime = 1500; // ns
    double splitTime = 1500;       // ns
};

class LiveSort {
public:
    // Reads the calibration file. Throws an exception with an explanation if it
    // cannot be used.
    LiveSort(const SortOptions &options, const RunFileHeader &run);
    ~LiveSort();
    LiveSort(const LiveSort &) = delete;
    LiveSort &operator=(const LiveSort &) = delete;

    // Whole events in time order. Waits if the sort is too slow.
    void add(std::span<const uint32_t> events);
    // Sorts what is left. The histograms can still be read.
    void finish();

    // These can be called from any thread. Filling waits while `reader` works.
    void read(const std::function<void(Histograms &)> &reader);
    uint64_t hits() const { return hitCount; }
    uint64_t ignoredHits() const { return ignoredCount; } // from channels without a detector
    // Where the calibration file does not fit the modules.
    const std::vector<std::string> &warnings() const { return problems; }

private:
    void compareWithModules(const YAML::Node &setup, const std::vector<ModuleInfo> &modules);

    OCL::ConfigManager calibration;
    ParticleRange range;
    OCL::UserConfiguration configuration;
    std::vector<bool> known; // which addresses XIA2tree can read
    Task::EntryQueue_t input;
    std::optional<Task::Pipeline> pipeline;
    std::vector<std::string> problems;
    std::atomic<uint64_t> hitCount = 0;
    std::atomic<uint64_t> ignoredCount = 0;
    std::vector<std::thread> threads; // empty when finished
};

} // namespace ocldaq
