// Takes one run: from starting the modules to finished files.
#pragma once

#include "config/settings.h"
#include "hardware/crate.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace ocldaq {

struct RunOptions {
    std::string name; // e.g. sirius-20261226-120000
    std::string comment; // only stored
    std::filesystem::path directory = ".";
    std::optional<std::chrono::duration<double>> duration; // empty = until stopped
    uint64_t maximumFileBytes = uint64_t(2) << 30;
};

struct RunProgress {
    double seconds = 0;
    uint64_t events = 0;
    uint64_t bytes = 0; // queued for writing
};

struct RunResult {
    std::string startTime; // UTC
    std::string stopTime;
    double seconds = 0;
    uint64_t events = 0;
    uint64_t lateEvents = 0; // see TimeSorter
    uint64_t badWords = 0;   // see TimeSorter
    uint64_t bytes = 0;
    std::vector<std::filesystem::path> files;
    std::vector<ModuleStatistics> statistics;
    std::string error; // why the run ended early, if it did
};

// "sirius-yyyymmdd-HHMMSS", in local time.
std::string makeRunName(const std::string &prefix);

// Called while the run is active.
struct RunObservers {
    // Before the first events, with the header of the first data file.
    std::function<void(std::span<const char>)> start;
    std::function<void(const RunProgress &)> progress; // once per second
    // All data that is saved, as whole events in time order. Must be fast, and
    // must not throw: it is called between reading and writing.
    std::function<void(std::span<const uint32_t>)> events;
};

// Runs until `stop` becomes true or the time is up. The files are written to
// <directory>/<name>/, together with <name>.yml, which has all settings.
//
// If something fails after the run has started, the data taken so far is saved
// and the reason is in RunResult::error.
RunResult takeRun(Crate &crate, const CrateSettings &settings, const RunOptions &options,
                  const std::atomic<bool> &stop,
                  const RunObservers &observers = {});

} // namespace ocldaq
