#pragma once

#include "format/list_mode.h"
#include "hardware/crate.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <unistd.h>

// A folder that is removed at the end of the test.
class TemporaryDirectory {
public:
    TemporaryDirectory()
    {
        std::string name = (std::filesystem::temp_directory_path() / "ocldaq-XXXXXX").string();
        path = mkdtemp(name.data());
    }
    ~TemporaryDirectory()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
    std::filesystem::path path;
};

inline std::vector<uint32_t> makeEvent(const ocldaq::ModuleInfo &module, int channel,
                                       uint64_t ticks, uint32_t samples = 0)
{
    const uint32_t words = 4 + samples / 2;
    std::vector<uint32_t> event(words, 0xFFFFFFFF); // trace words that are not valid headers
    event[0] = ocldaq::encodeAddress({module.crateId, uint32_t(module.slot), uint32_t(channel)},
                                     module.revision) |
               (4u << 12) | (words << 17);
    event[1] = uint32_t(ticks);
    event[2] = uint32_t(ticks >> 32) & 0xFFFF;
    event[3] = 1000 | (samples << 16);
    return event;
}

struct FoundEvent {
    int64_t time;
    int module;
    size_t words;
};

// Splits a stream into events. Throws if it is not a series of whole events.
inline std::vector<FoundEvent> findEvents(const std::vector<uint32_t> &words,
                                          const std::vector<ocldaq::ModuleInfo> &modules)
{
    std::vector<FoundEvent> events;
    for (size_t at = 0; at < words.size();) {
        const uint32_t *event = words.data() + at;
        if (words.size() - at < 4 || !ocldaq::isPlausibleHeader(event) ||
            words.size() - at < ocldaq::eventWords(event[0]))
            throw std::runtime_error("no valid event at word " + std::to_string(at));
        int found = -1;
        for (const auto &module : modules) {
            const auto address = ocldaq::decodeAddress(event[0], module.revision);
            if (address.crate == module.crateId && address.slot == uint32_t(module.slot) &&
                address.channel < uint32_t(module.channels))
                found = module.number;
        }
        if (found < 0)
            throw std::runtime_error("unknown module at word " + std::to_string(at));
        const auto ticks = ocldaq::timestampTicks(event[1], event[2]);
        events.push_back(
            {int64_t(ticks) * ocldaq::nanosecondsPerTick(modules[size_t(found)].adcMsps), found,
             ocldaq::eventWords(event[0])});
        at += ocldaq::eventWords(event[0]);
    }
    return events;
}
