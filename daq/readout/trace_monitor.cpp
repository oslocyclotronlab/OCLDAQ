#include "readout/trace_monitor.h"

#include "format/list_mode.h"

namespace ocldaq {
namespace {

constexpr auto keepWatching = std::chrono::seconds(5);

EventTrace unpack(const uint32_t *event, const ModuleInfo &module)
{
    EventTrace trace;
    trace.seconds = double(timestampTicks(event[1], event[2])) *
                    double(nanosecondsPerTick(module.adcMsps)) * 1e-9;
    trace.energy = event[3] & 0xFFFF;
    trace.pileUp = event[0] >> 31;
    trace.outOfRange = event[3] >> 31;
    trace.step = 1.0 / module.adcMsps;
    const uint32_t *words = event + headerWords(event[0]);
    const uint32_t samples = traceSamples(event[3]);
    trace.samples.reserve(samples);
    for (uint32_t i = 0; i < samples; ++i)
        trace.samples.push_back(uint16_t(words[i / 2] >> (16 * (i % 2))));
    return trace;
}

} // namespace

void TraceMonitor::start(const std::vector<ModuleInfo> &modules_)
{
    const std::lock_guard lock(mutex);
    modules = modules_;
    watched.clear();
}

std::optional<EventTrace> TraceMonitor::next(int module, int channel)
{
    const std::lock_guard lock(mutex);
    auto &entry = watched[{module, channel}];
    entry.asked = Clock::now();
    return std::exchange(entry.trace, std::nullopt);
}

void TraceMonitor::look(std::span<const uint32_t> events)
{
    const std::lock_guard lock(mutex);
    if (watched.empty())
        return;
    const auto now = Clock::now();
    std::erase_if(watched, [&](const auto &item) { return now - item.second.asked > keepWatching; });

    // Find the last event of every channel first, and unpack only those.
    struct Wanted {
        const ModuleInfo *module;
        uint32_t address; // as in the first word of the events
        Channel *channel;
        const uint32_t *event;
    };
    std::vector<Wanted> wanted;
    for (auto &[key, channel] : watched)
        for (const auto &module : modules)
            if (module.number == key.first)
                wanted.push_back({&module,
                                  encodeAddress({module.crateId, uint32_t(module.slot),
                                                 uint32_t(key.second)},
                                                module.revision),
                                  &channel, nullptr});
    if (wanted.empty())
        return;
    for (size_t at = 0; at + minimumEventWords <= events.size();) {
        const uint32_t *event = events.data() + at;
        const uint32_t words = eventWords(event[0]);
        if (words < minimumEventWords || words > events.size() - at)
            return; // cannot happen: the events come from the TimeSorter
        if (traceSamples(event[3]) > 0)
            for (auto &entry : wanted)
                if ((event[0] & 0xFFF) == entry.address)
                    entry.event = event;
        at += words;
    }
    for (const auto &entry : wanted)
        if (entry.event)
            entry.channel->trace = unpack(entry.event, *entry.module);
}

} // namespace ocldaq
