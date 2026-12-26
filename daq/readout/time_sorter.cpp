#include "readout/time_sorter.h"

#include "format/list_mode.h"

#include <algorithm>
#include <limits>

namespace ocldaq {

TimeSorter::TimeSorter(const std::vector<ModuleInfo> &infos, Limits limits_) : limits(limits_)
{
    for (const auto &info : infos)
        modules.push_back({info, {}, -1});
}

bool TimeSorter::isHeader(const Module &module, const uint32_t *words) const
{
    const Address address = decodeAddress(words[0], module.info.revision);
    return isPlausibleHeader(words) && address.crate == module.info.crateId &&
           address.slot == uint32_t(module.info.slot) &&
           address.channel < uint32_t(module.info.channels);
}

void TimeSorter::add(int number, std::span<const uint32_t> words)
{
    Module &module = modules.at(size_t(number));
    if (module.incomplete.empty()) {
        const size_t used = addEvents(module, words);
        module.incomplete.assign(words.begin() + std::ptrdiff_t(used), words.end());
    } else {
        module.incomplete.insert(module.incomplete.end(), words.begin(), words.end());
        const size_t used = addEvents(module, module.incomplete);
        module.incomplete.erase(module.incomplete.begin(),
                                module.incomplete.begin() + std::ptrdiff_t(used));
    }
}

// Stores all complete events and returns the number of words used.
size_t TimeSorter::addEvents(Module &module, std::span<const uint32_t> words)
{
    size_t at = 0;
    while (words.size() - at >= minimumEventWords) {
        const uint32_t *event = words.data() + at;
        if (!isHeader(module, event)) {
            // We have lost track of where events start. Move one word at a
            // time until something looks like an event again.
            ++badWordCount;
            ++at;
            continue;
        }
        const uint32_t length = eventWords(event[0]);
        if (words.size() - at < length)
            break;

        const int64_t time = int64_t(timestampTicks(event[1], event[2])) *
                             nanosecondsPerTick(module.info.adcMsps);
        waiting.push_back({time, storage.size(), length});
        storage.insert(storage.end(), event, event + length);
        module.newest = std::max(module.newest, time);
        newest = std::max(newest, time);
        if (time < lastTaken)
            ++lateCount;
        ++eventCount;
        at += length;
    }
    return at;
}

void TimeSorter::sortNewEvents()
{
    const auto earlier = [](const Event &a, const Event &b) { return a.time < b.time; };
    const auto first = waiting.begin() + std::ptrdiff_t(firstWaiting);
    const auto middle = waiting.begin() + std::ptrdiff_t(sortedEnd);
    if (middle != waiting.end()) {
        std::stable_sort(middle, waiting.end(), earlier);
        // Only the part that overlaps the new events has to be merged.
        const auto overlap = std::upper_bound(first, middle, *middle, earlier);
        std::inplace_merge(overlap, middle, waiting.end(), earlier);
    }
    sortedEnd = waiting.size();
}

void TimeSorter::takeReady(std::vector<uint32_t> &out)
{
    sortNewEvents();
    int64_t safe = std::numeric_limits<int64_t>::max();
    for (const auto &module : modules)
        safe = std::min(safe, std::max(module.newest - limits.disorderNs,
                                       newest - limits.maximumDelayNs));
    const auto end =
        std::partition_point(waiting.begin() + std::ptrdiff_t(firstWaiting), waiting.end(),
                             [safe](const Event &event) { return event.time <= safe; });
    take(size_t(end - waiting.begin()), out);
}

void TimeSorter::takeAll(std::vector<uint32_t> &out)
{
    sortNewEvents();
    take(waiting.size(), out);
    for (auto &module : modules) {
        badWordCount += module.incomplete.size();
        module.incomplete.clear();
    }
}

void TimeSorter::take(size_t end, std::vector<uint32_t> &out)
{
    for (; firstWaiting < end; ++firstWaiting) {
        const Event &event = waiting[firstWaiting];
        const auto start = storage.begin() + std::ptrdiff_t(event.position);
        out.insert(out.end(), start, start + event.words);
        lastTaken = std::max(lastTaken, event.time);
    }

    // Free the memory of events that have been passed on, but only when they
    // are more than half of the total, to avoid copying the rest every time.
    if (firstWaiting * 2 < waiting.size() || firstWaiting == 0)
        return;
    std::vector<uint32_t> remaining;
    for (size_t i = firstWaiting; i < waiting.size(); ++i) {
        Event &event = waiting[i];
        const auto start = storage.begin() + std::ptrdiff_t(event.position);
        event.position = remaining.size();
        remaining.insert(remaining.end(), start, start + event.words);
    }
    storage.swap(remaining);
    waiting.erase(waiting.begin(), waiting.begin() + std::ptrdiff_t(firstWaiting));
    sortedEnd = waiting.size();
    firstWaiting = 0;
}

} // namespace ocldaq
