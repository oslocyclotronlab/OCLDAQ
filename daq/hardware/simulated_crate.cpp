#include "hardware/simulated_crate.h"

#include "config/settings.h"
#include "format/list_mode.h"
#include "hardware/parameters.h"

#include <algorithm>
#include <cmath>

namespace ocldaq {
namespace {

// Bits of CHANNEL_CSRA that decide what is recorded.
constexpr uint32_t fillHistogram = 1u << 7;
constexpr uint32_t recordTrace = 1u << 8;
constexpr uint32_t recordQdc = 1u << 9;
constexpr uint32_t recordEnergySums = 1u << 12;

ModuleInfo makeModule(int number, int slot, int revision, int bits, int msps, int channels,
                      uint32_t crateId)
{
    ModuleInfo module;
    module.number = number;
    module.slot = slot;
    module.revision = revision;
    module.adcBits = bits;
    module.adcMsps = msps;
    module.channels = channels;
    module.serial = uint32_t(1000 + number);
    module.firmware = hasWideChannelField(revision) ? 46540 : 35921;
    module.crateId = crateId;
    return module;
}

// A fast rise and a slow decay. Both arguments are in the same unit.
double pulseShape(double since, double rise, double decay)
{
    return since > 0 ? (1 - std::exp(-since / rise)) * std::exp(-since / decay) : 0;
}

} // namespace

std::vector<ModuleInfo> SimulatedCrate::defaultModules()
{
    return {makeModule(0, 2, 15, 16, 250, 16, 0), makeModule(1, 3, 15, 14, 500, 16, 0),
            makeModule(2, 4, 13, 12, 100, 16, 0), makeModule(3, 5, 17, 14, 250, 32, 1)};
}

SimulatedCrate::SimulatedCrate(Options options_, std::vector<ModuleInfo> modules_)
    : options(options_), moduleList(std::move(modules_)), engine(options_.seed)
{
    for (const auto &module : moduleList) {
        auto &values = moduleValues.emplace_back();
        for (const auto &name : moduleParameterNames())
            values[name] = 0;
        values["CrateID"] = module.crateId;
        values["MODULE_CSRB"] = module.number == 0 ? 1u << 6 : 0; // the run leader

        std::map<std::string, double> channel;
        for (const auto &name : channelParameterNames())
            channel[name] = 0;
        channel["TRACE_LENGTH"] = 1.0; // us
        channel["TAU"] = 50.0;         // us
        channel["XDT"] = 0.08;         // us
        channel["BASELINE_PERCENT"] = 10;
        channel["TRIGGER_RISETIME"] = 0.24;
        channel["TRIGGER_FLATTOP"] = 0.08;
        channel["TRIGGER_THRESHOLD"] = 50;
        channel["ENERGY_RISETIME"] = 6;
        channel["ENERGY_FLATTOP"] = 1;
        channel["CFDDelay"] = 0.08;
        channelValues.emplace_back(size_t(module.channels), channel);
    }
}

void SimulatedCrate::boot(const CrateSettings &) { running = false; }

uint32_t SimulatedCrate::readModuleParameter(int module, const std::string &name)
{
    const auto &values = moduleValues.at(size_t(module));
    const auto it = values.find(name);
    if (it == values.end())
        throw HardwareError("unknown module parameter " + name);
    return it->second;
}

void SimulatedCrate::writeModuleParameter(int module, const std::string &name, uint32_t value)
{
    readModuleParameter(module, name); // checks the name
    moduleValues.at(size_t(module))[name] = value;
    if (name == "CrateID")
        moduleList.at(size_t(module)).crateId = value;
}

double SimulatedCrate::readChannelParameter(int module, int channel, const std::string &name)
{
    const auto &values = channelValues.at(size_t(module)).at(size_t(channel));
    const auto it = values.find(name);
    if (it == values.end())
        throw HardwareError("unknown channel parameter " + name);
    return it->second;
}

void SimulatedCrate::writeChannelParameter(int module, int channel, const std::string &name,
                                           double value)
{
    readChannelParameter(module, channel, name); // checks the name
    channelValues.at(size_t(module)).at(size_t(channel))[name] = value;
}

void SimulatedCrate::startRun()
{
    fifos.assign(moduleList.size(), {});
    wordsTaken.assign(moduleList.size(), 0);
    counts.clear();
    for (const auto &module : moduleList)
        counts.emplace_back(size_t(module.channels), 0);
    now = nextEvent = 0;
    histogramModule = -1;
    generated = 0;
    started = std::chrono::steady_clock::now();
    running = true;
}

void SimulatedCrate::endRun() { running = false; }

void SimulatedCrate::advance(double seconds)
{
    if (running)
        generateUntil(now + seconds);
}

void SimulatedCrate::generateUntil(double seconds)
{
    std::exponential_distribution<double> gap(options.eventsPerSecond);
    while (nextEvent < seconds) {
        // Two gamma lines on a background that falls with energy.
        const double kind = random();
        std::normal_distribution<double> line(kind < 0.2 ? 5866 : 6662, 10);
        const double energy =
            kind < 0.4 ? line(engine) : std::exponential_distribution<double>(1 / 1500.0)(engine);

        const int hits = random() < options.coincidenceFraction ? 2 : 1;
        for (int i = 0; i < hits; ++i) {
            const int module = int(random() * double(moduleList.size()));
            const int channel = int(random() * moduleList[size_t(module)].channels);
            addEvent(module, channel, nextEvent + 100e-9 * random(), energy);
        }
        nextEvent += gap(engine);
    }
    now = seconds;
}

void SimulatedCrate::addEvent(int number, int channel, double seconds, double energy)
{
    const ModuleInfo &module = moduleList[size_t(number)];
    const auto &values = channelValues[size_t(number)][size_t(channel)];
    const auto csra = uint32_t(values.at("CHANNEL_CSRA"));
    const auto energyBin = uint32_t(std::clamp(energy, 0.0, 65535.0));

    if (histogramModule >= 0) { // the other modules are not running
        if (number == histogramModule && (csra & fillHistogram)) {
            const uint32_t bin = energyBin >> uint32_t(values.at("BINFACTOR"));
            auto &histogram = histograms[size_t(channel)];
            if (bin < histogram.size())
                ++histogram[bin];
        }
        return;
    }

    uint32_t header = minimumEventWords;
    header += (csra & recordEnergySums) ? 4 : 0;
    header += (csra & recordQdc) ? 8 : 0;
    // The real modules also record an even number of samples.
    const uint32_t samples =
        (csra & recordTrace)
            ? std::min(uint32_t(values.at("TRACE_LENGTH") * module.adcMsps) / 2 * 2, 32000u)
            : 0;
    const uint32_t length = header + samples / 2;

    const double ticks = seconds * 1e9 / double(nanosecondsPerTick(module.adcMsps));
    const auto tick = uint64_t(ticks);
    // The position within the tick goes in the CFD field. 500 MSPS modules
    // have 13 bits for it, the others at least 14.
    const auto fraction = uint32_t((ticks - double(tick)) * 8192.0);

    std::vector<uint32_t> event(length, 0);
    event[0] = encodeAddress({module.crateId, uint32_t(module.slot), uint32_t(channel)},
                             module.revision) |
               (header << 12) | (length << 17);
    event[1] = uint32_t(tick);
    event[2] = (uint32_t(tick >> 32) & 0xFFFF) | (fraction << 16);
    event[3] = energyBin | (samples << 16);
    for (uint32_t i = minimumEventWords; i < header; ++i)
        event[i] = energyBin;

    if (samples > 0) {
        // The pulse starts a quarter into the trace.
        const double maximum = std::pow(2.0, module.adcBits) - 1;
        const double decay = std::max(values.at("TAU") * module.adcMsps, 1.0);
        const double start = samples / 4.0;
        const double baseline = baselineLevel(number, channel);
        std::normal_distribution<double> noise(0, 3);
        for (uint32_t i = 0; i < samples; ++i) {
            const double since = i - start;
            const double value = baseline + noise(engine) +
                                 maximum * energy / 20000.0 * pulseShape(since, 5.0, decay);
            event[header + i / 2] |= uint32_t(std::clamp(value, 0.0, maximum)) << (16 * (i % 2));
        }
    }

    auto &fifo = fifos[size_t(number)];
    fifo.insert(fifo.end(), event.begin(), event.end());
    ++counts[size_t(number)][size_t(channel)];
    ++generated;
}

size_t SimulatedCrate::readFifo(int module, std::vector<uint32_t> &data)
{
    if (running && !options.manualTime)
        generateUntil(
            std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());

    // While running, leave some words behind to cut an event in two. The real
    // modules do this as well.
    auto &fifo = fifos.at(size_t(module));
    const size_t keep = running ? std::min<size_t>(fifo.size(), size_t(random() * 7)) : 0;
    const size_t words = fifo.size() - keep;
    const auto end = fifo.begin() + std::ptrdiff_t(words);
    data.insert(data.end(), fifo.begin(), end);
    fifo.erase(fifo.begin(), end);
    wordsTaken[size_t(module)] += words;
    return words;
}

ModuleStatistics SimulatedCrate::statistics(int module)
{
    ModuleStatistics result;
    result.realTime = now;
    for (const uint64_t count : counts.at(size_t(module))) {
        const double rate = now > 0 ? double(count) / now : 0;
        result.channels.push_back({now, rate, rate});
    }
    result.bytesTaken = wordsTaken.at(size_t(module)) * sizeof(uint32_t);
    result.bytesFromModule =
        result.bytesTaken + fifos.at(size_t(module)).size() * sizeof(uint32_t);
    return result;
}

double SimulatedCrate::baselineLevel(int module, int channel)
{
    const double maximum = std::pow(2.0, moduleList.at(size_t(module)).adcBits) - 1;
    const double part = 0.1 + readChannelParameter(module, channel, "VOFFSET") / 3;
    return maximum * std::clamp(part, 0.0, 1.0);
}

std::vector<AdcTrace> SimulatedCrate::adcTraces(int module, const std::vector<int> &channels)
{
    if (running)
        throw HardwareError("no traces during a run");
    std::vector<AdcTrace> traces;
    for (const int channel : channels) {
        AdcTrace &trace = traces.emplace_back();
        trace.step = readChannelParameter(module, channel, "XDT");
        trace.samples.resize(8192);
        const double maximum = std::pow(2.0, moduleList[size_t(module)].adcBits) - 1;
        const double baseline = baselineLevel(module, channel);
        const double decay = std::max(readChannelParameter(module, channel, "TAU"), 0.1);
        // One pulse per trace on average, whatever the rate is, so that there
        // is something to see.
        const double length = double(trace.samples.size()) * trace.step;
        std::vector<std::pair<double, double>> pulses;
        for (int i = std::poisson_distribution<int>(1.0)(engine); i > 0; --i)
            pulses.emplace_back(random() * length, maximum * (0.1 + 0.3 * random()));
        std::normal_distribution<double> noise(0, 3);
        for (size_t i = 0; i < trace.samples.size(); ++i) {
            double value = baseline + noise(engine);
            for (const auto &[start, height] : pulses)
                value += height * pulseShape(double(i) * trace.step - start, 0.02, decay);
            trace.samples[i] = uint16_t(std::clamp(value, 0.0, maximum));
        }
    }
    return traces;
}

std::vector<Baselines> SimulatedCrate::baselines(int module, const std::vector<int> &channels)
{
    if (running)
        throw HardwareError("no baselines during a run");
    if (moduleList.at(size_t(module)).revision >= revisionH)
        throw HardwareError("the PixieSDK cannot measure baselines in Rev H modules");
    std::vector<Baselines> results;
    for (const int channel : channels) {
        readChannelParameter(module, channel, "TAU"); // checks the numbers
        Baselines &result = results.emplace_back();
        std::normal_distribution<double> value(500, 5);
        for (int i = 0; i < 3640; ++i) {
            result.times.push_back(i * 20e-6);
            result.values.push_back(value(engine));
        }
    }
    return results;
}

void SimulatedCrate::startHistogramRun(int module)
{
    startRun();
    histogramModule = module;
    histograms.assign(size_t(moduleList.at(size_t(module)).channels),
                      std::vector<uint32_t>(32768, 0));
}

std::vector<uint32_t> SimulatedCrate::energyHistogram(int module, int channel)
{
    if (module != histogramModule)
        throw HardwareError("there are no histograms from this module");
    if (running && !options.manualTime)
        generateUntil(
            std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
    return histograms.at(size_t(channel));
}

void SimulatedCrate::adjustOffsets(int module)
{
    for (int channel = 0; channel < moduleList.at(size_t(module)).channels; ++channel) {
        const double part = readChannelParameter(module, channel, "BASELINE_PERCENT") / 100;
        writeChannelParameter(module, channel, "VOFFSET", 3 * (part - 0.1));
    }
}

void SimulatedCrate::findBaselineCut(int module, int channel)
{
    if (moduleList.at(size_t(module)).revision >= revisionH)
        throw HardwareError("the PixieSDK cannot measure baselines in Rev H modules");
    writeChannelParameter(module, channel, "BLCUT", 40);
}

} // namespace ocldaq
