// ocldaq-inspect: shows what is in a data file, and checks that it is valid.

#include "format/list_mode.h"
#include "format/run_file.h"

#include <ctime>
#include <fstream>
#include <iostream>
#include <map>
#include <vector>

using namespace ocldaq;

namespace {

int inspect(const char *path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        std::cerr << path << ": could not open the file\n";
        return 1;
    }
    const RunFileHeader header = readHeader(file);
    const std::time_t start = std::time_t(header.startTimeNs / 1'000'000'000);
    std::cout << path << "\n  run " << header.runName << ", file " << header.fileNumber
              << ", started " << std::ctime(&start);

    std::map<uint32_t, const ModuleInfo *> modules; // by event address
    for (const auto &module : header.modules)
        for (int channel = 0; channel < module.channels; ++channel)
            modules[encodeAddress({module.crateId, uint32_t(module.slot), uint32_t(channel)},
                                  module.revision)] = &module;

    std::map<int, uint64_t> eventsPerModule;
    uint64_t events = 0, traces = 0, unordered = 0;
    int64_t first = 0, previous = 0;
    std::vector<uint32_t> event;
    std::string problem;
    while (true) {
        event.resize(minimumEventWords);
        file.read(reinterpret_cast<char *>(event.data()), minimumEventWords * 4);
        if (file.gcount() == 0)
            break;
        const auto module = modules.find(event[0] & 0xFFF);
        if (!file || !isPlausibleHeader(event.data()) || module == modules.end()) {
            problem = "the data is damaged";
            break;
        }
        const size_t words = eventWords(event[0]);
        event.resize(words);
        if (words > minimumEventWords &&
            !file.read(reinterpret_cast<char *>(event.data() + minimumEventWords),
                       std::streamsize((words - minimumEventWords) * 4))) {
            problem = "the file ends in the middle of an event";
            break;
        }
        const int64_t time = int64_t(timestampTicks(event[1], event[2])) *
                             nanosecondsPerTick(module->second->adcMsps);
        if (events == 0)
            first = time;
        else if (time < previous)
            ++unordered;
        previous = time;
        ++events;
        traces += traceSamples(event[3]) > 0;
        ++eventsPerModule[module->second->number];
    }

    for (const auto &module : header.modules)
        std::cout << "  slot " << module.slot << ": Rev " << char('A' + module.revision - 10)
                  << ", " << module.adcMsps << " MSPS, " << module.adcBits << " bits, "
                  << module.channels << " channels, " << eventsPerModule[module.number]
                  << " events\n";
    std::cout << "  " << events << " events over " << double(previous - first) * 1e-9 << " s, "
              << traces << " with a trace, " << unordered << " not in time order\n";
    if (!problem.empty()) {
        std::cout << "  ERROR after event " << events << ": " << problem << '\n';
        return 1;
    }
    return 0;
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 2) {
        std::cerr << "Usage: ocldaq-inspect FILE...\n";
        return 1;
    }
    int result = 0;
    for (int i = 1; i < argc; ++i) {
        try {
            result |= inspect(argv[i]);
        } catch (const std::exception &error) {
            std::cerr << argv[i] << ": " << error.what() << '\n';
            result = 1;
        }
    }
    return result;
}
