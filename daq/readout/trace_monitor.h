// Shows traces from the events of a run, while they are saved.
//
// Looking through all events takes time, so it is only done for channels that
// somebody has asked for in the last seconds.
#pragma once

#include "hardware/crate.h"

#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace ocldaq {

struct EventTrace {
    double seconds = 0; // since the start of the run
    uint32_t energy = 0;
    bool pileUp = false;
    bool outOfRange = false;
    double step = 0; // us between samples
    std::vector<uint16_t> samples;
};

class TraceMonitor {
public:
    // Forgets everything. Call this before a run starts.
    void start(const std::vector<ModuleInfo> &modules);

    // The newest event with a trace that has not been given before. Empty if
    // there is none yet; ask again later.
    std::optional<EventTrace> next(int module, int channel);

    // Looks through whole events. Called by the run, from another thread.
    void look(std::span<const uint32_t> events);

private:
    using Clock = std::chrono::steady_clock;
    struct Channel {
        Clock::time_point asked;
        std::optional<EventTrace> trace;
    };

    std::mutex mutex;
    std::vector<ModuleInfo> modules;
    std::map<std::pair<int, int>, Channel> watched; // module and channel
};

} // namespace ocldaq
