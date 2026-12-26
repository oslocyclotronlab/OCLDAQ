// Merges the data from all modules into one stream sorted by time.
//
// Each module sends its events nearly in time order, but the modules are read
// one after the other. An event can be passed on once no earlier event can
// arrive from any module. For one module that is the case for everything older
// than the newest event it has sent, minus `disorder`.
//
// A module that sees no events would block the others forever. So a module is
// also assumed to have delivered everything that is more than `maximumDelay`
// older than the newest event in the crate.
//
// If one of these assumptions is wrong, events come out too late in the
// stream. They are still kept, and counted in lateEvents().
#pragma once

#include "hardware/crate.h"

#include <cstdint>
#include <span>
#include <vector>

namespace ocldaq {

class TimeSorter {
public:
    struct Limits {
        int64_t disorderNs = 100'000;         // 0.1 ms
        int64_t maximumDelayNs = 200'000'000; // 0.2 s
    };

    explicit TimeSorter(const std::vector<ModuleInfo> &infos) : TimeSorter(infos, Limits{}) {}
    TimeSorter(const std::vector<ModuleInfo> &infos, Limits limits_);

    // Adds data from a module. It may start and end in the middle of an event.
    void add(int module, std::span<const uint32_t> words);

    // Appends the events that are ready to `out`, as whole events.
    void takeReady(std::vector<uint32_t> &out);

    // Appends everything that is left. Use this when the run has ended.
    void takeAll(std::vector<uint32_t> &out);

    uint64_t events() const { return eventCount; }
    uint64_t lateEvents() const { return lateCount; }
    // Words thrown away because they were not part of a valid event.
    uint64_t badWords() const { return badWordCount; }
    size_t waitingEvents() const { return waiting.size() - firstWaiting; }

private:
    struct Module {
        ModuleInfo info;
        std::vector<uint32_t> incomplete; // start of an event, waiting for the rest
        int64_t newest = -1;
    };
    struct Event {
        int64_t time;
        size_t position; // in `storage`
        uint32_t words;
    };

    bool isHeader(const Module &module, const uint32_t *words) const;
    size_t addEvents(Module &module, std::span<const uint32_t> words);
    void sortNewEvents();
    void take(size_t end, std::vector<uint32_t> &out);

    Limits limits;
    std::vector<Module> modules;

    std::vector<uint32_t> storage; // the words of all waiting events
    std::vector<Event> waiting;    // sorted by time from firstWaiting to sortedEnd
    size_t firstWaiting = 0;
    size_t sortedEnd = 0;

    int64_t newest = -1;    // over all modules
    int64_t lastTaken = -1; // time of the last event passed on
    uint64_t eventCount = 0;
    uint64_t lateCount = 0;
    uint64_t badWordCount = 0;
};

} // namespace ocldaq
