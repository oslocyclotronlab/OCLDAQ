#include "readout/run.h"

#include "format/run_file.h"
#include "hardware/parameters.h"
#include "readout/file_thread.h"
#include "readout/time_sorter.h"

#include <yaml-cpp/yaml.h>

#include <ctime>
#include <fstream>
#include <stdexcept>
#include <thread>

namespace ocldaq {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

std::string utcTime(std::chrono::system_clock::time_point time)
{
    const std::time_t seconds = std::chrono::system_clock::to_time_t(time);
    std::tm parts{};
    gmtime_r(&seconds, &parts);
    char text[32];
    std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &parts);
    return text;
}

// The YAML file is written when the run starts, so that it exists even if the
// program or computer fails, and again with the results when it ends.
void writeRunFile(const std::filesystem::path &path, const RunOptions &options,
                  const std::vector<ModuleInfo> &modules, const CrateSettings &settings,
                  const RunResult &result, const std::string &state)
{
    YAML::Emitter out;
    out << YAML::BeginMap;

    out << YAML::Key << "run" << YAML::Value << YAML::BeginMap;
    out << YAML::Key << "name" << YAML::Value << options.name;
    if (!options.comment.empty())
        out << YAML::Key << "comment" << YAML::Value << options.comment;
    out << YAML::Key << "state" << YAML::Value << state;
    out << YAML::Key << "start" << YAML::Value << result.startTime;
    if (state != "running") {
        out << YAML::Key << "stop" << YAML::Value << result.stopTime;
        if (!result.error.empty())
            out << YAML::Key << "error" << YAML::Value << result.error;
        out << YAML::Key << "events" << YAML::Value << result.events;
        out << YAML::Key << "late_events" << YAML::Value << result.lateEvents;
        out << YAML::Key << "bad_words" << YAML::Value << result.badWords;
        out << YAML::Key << "files" << YAML::Value << YAML::BeginSeq;
        for (const auto &file : result.files)
            out << file.filename().string();
        out << YAML::EndSeq;
    }
    out << YAML::EndMap;

    out << YAML::Key << "hardware" << YAML::Value << YAML::BeginSeq;
    for (const auto &module : modules) {
        out << YAML::BeginMap;
        out << YAML::Key << "slot" << YAML::Value << module.slot;
        out << YAML::Key << "revision" << YAML::Value << module.revision;
        out << YAML::Key << "adc_msps" << YAML::Value << module.adcMsps;
        out << YAML::Key << "adc_bits" << YAML::Value << module.adcBits;
        out << YAML::Key << "channels" << YAML::Value << module.channels;
        out << YAML::Key << "serial" << YAML::Value << module.serial;
        out << YAML::Key << "firmware" << YAML::Value << module.firmware;
        if (size_t(module.number) < result.statistics.size()) {
            const auto &statistics = result.statistics[size_t(module.number)];
            out << YAML::Key << "real_time" << YAML::Value << numberToText(statistics.realTime);
            const auto list = [&](const char *key, double ChannelStatistics::*member) {
                out << YAML::Key << key << YAML::Value << YAML::Flow << YAML::BeginSeq;
                for (const auto &channel : statistics.channels)
                    out << numberToText(channel.*member);
                out << YAML::EndSeq;
            };
            list("live_time", &ChannelStatistics::liveTime);
            list("input_count_rate", &ChannelStatistics::inputCountRate);
            list("output_count_rate", &ChannelStatistics::outputCountRate);
            out << YAML::Key << "fifo_overflows" << YAML::Value << statistics.fifoOverflows;
            out << YAML::Key << "fifo_dropped" << YAML::Value << statistics.fifoDropped;
            out << YAML::Key << "hardware_fifo_overflows" << YAML::Value
                << statistics.hardwareFifoOverflows;
        }
        out << YAML::EndMap;
    }
    out << YAML::EndSeq;

    out << YAML::Key << "xia" << YAML::Value;
    emitCrateSettings(out, settings);
    out << YAML::EndMap;

    // Replace the file in one step, so that it is never half written.
    const std::filesystem::path temporary = path.string() + ".tmp";
    std::ofstream file(temporary);
    file << out.c_str() << '\n';
    file.close();
    if (!file)
        throw std::runtime_error("could not write " + temporary.string());
    std::filesystem::rename(temporary, path);
}

// Moves the data that is ready from all modules to the sorter.
size_t readModules(Crate &crate, const std::vector<ModuleInfo> &modules, TimeSorter &sorter,
                   std::vector<uint32_t> &buffer)
{
    size_t words = 0;
    for (const auto &module : modules) {
        buffer.clear();
        words += crate.readFifo(module.number, buffer);
        sorter.add(module.number, buffer);
    }
    return words;
}

// After a run has ended there can still be data on its way from the hardware.
void readRemaining(Crate &crate, const std::vector<ModuleInfo> &modules, TimeSorter &sorter,
                   std::vector<uint32_t> &buffer)
{
    const auto giveUp = Clock::now() + 10s;
    auto lastData = Clock::now();
    while (Clock::now() - lastData < 500ms && Clock::now() < giveUp) {
        if (readModules(crate, modules, sorter, buffer) > 0)
            lastData = Clock::now();
        else
            std::this_thread::sleep_for(5ms);
    }
}

} // namespace

std::string makeRunName(const std::string &prefix)
{
    const std::time_t now = std::time(nullptr);
    std::tm parts{};
    localtime_r(&now, &parts);
    char text[32];
    std::strftime(text, sizeof(text), "-%Y%m%d-%H%M%S", &parts);
    return prefix + text;
}

RunResult takeRun(Crate &crate, const CrateSettings &settings, const RunOptions &options,
                  const std::atomic<bool> &stop,
                  const RunObservers &observers)
{
    const auto modules = crate.modules();
    checkAddresses(modules);
    checkRunLeader(crate);

    // Save the parameters the modules really use, not the ones asked for.
    CrateSettings used = settings;
    used.modules = readParameters(crate);

    const auto directory = options.directory / options.name;
    std::filesystem::create_directories(directory);
    const auto yamlPath = directory / (options.name + ".yml");

    const auto wallStart = std::chrono::system_clock::now();
    RunResult result;
    result.startTime = utcTime(wallStart);

    RunFileHeader header;
    header.startTimeNs = uint64_t(
        std::chrono::duration_cast<std::chrono::nanoseconds>(wallStart.time_since_epoch()).count());
    header.runName = options.name;
    header.modules = modules;
    RunFileWriter writer(directory, header, options.maximumFileBytes);
    writeRunFile(yamlPath, options, modules, used, result, "running");

    TimeSorter sorter(modules);
    FileThread files(writer);
    std::vector<uint32_t> buffer;
    uint64_t queuedBytes = 0;
    const auto save = [&](std::vector<uint32_t> events) {
        queuedBytes += events.size() * sizeof(uint32_t);
        files.write(std::move(events));
    };
    // Keeps the first error, which is normally the cause of the others.
    const auto attempt = [&result](const auto &action) {
        try {
            action();
        } catch (const std::exception &error) {
            if (result.error.empty())
                result.error = error.what();
        }
    };

    const auto start = Clock::now();
    const auto elapsed = [start] {
        return std::chrono::duration<double>(Clock::now() - start).count();
    };

    attempt([&] {
        if (observers.start)
            observers.start(encodeHeader(header));
        crate.startRun();
        auto lastCheck = Clock::now();
        while (!stop && !(options.duration && elapsed() >= options.duration->count())) {
            const size_t words = readModules(crate, modules, sorter, buffer);
            std::vector<uint32_t> ready;
            sorter.takeReady(ready);
            if (observers.events)
                observers.events(ready);
            save(std::move(ready));

            if (Clock::now() - lastCheck >= 1s) {
                lastCheck = Clock::now();
                if (!crate.runActive())
                    throw HardwareError("the modules stopped by themselves");
                if (observers.progress)
                    observers.progress({elapsed(), sorter.events(), queuedBytes});
            }
            if (words == 0)
                std::this_thread::sleep_for(1ms);
        }
    });

    // Every step below is tried even if an earlier one failed, to save as much
    // as possible.
    attempt([&] { crate.endRun(); });
    result.seconds = elapsed();
    result.stopTime = utcTime(std::chrono::system_clock::now());
    attempt([&] { readRemaining(crate, modules, sorter, buffer); });
    attempt([&] {
        std::vector<uint32_t> rest;
        sorter.takeAll(rest);
        if (observers.events)
            observers.events(rest);
        save(std::move(rest));
    });
    attempt([&] { files.finish(); });
    attempt([&] { writer.close(); });
    attempt([&] {
        for (const auto &module : modules)
            result.statistics.push_back(crate.statistics(module.number));
    });

    result.events = sorter.events();
    result.lateEvents = sorter.lateEvents();
    result.badWords = sorter.badWords();
    result.bytes = writer.bytesWritten();
    result.files = writer.files();
    attempt([&] {
        writeRunFile(yamlPath, options, modules, used, result,
                     result.error.empty() ? "finished" : "failed");
    });
    return result;
}

} // namespace ocldaq
