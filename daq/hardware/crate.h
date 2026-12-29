// What the rest of the DAQ needs from a crate of Pixie-16 modules.
//
// There are two implementations:
//   PixieCrate      real modules (or XIA's own simulation), through the PixieSDK
//   SimulatedCrate  an event generator, for working without hardware
#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace ocldaq {

struct CrateSettings;

struct ModuleInfo {
    int number = 0; // index used in all calls below, counted from 0
    int slot = 0;
    int revision = 0; // Rev F = 15, Rev H = 17
    int adcBits = 0;
    int adcMsps = 0;
    int channels = 0;
    uint32_t serial = 0;
    uint32_t firmware = 0; // 0 if unknown
    uint32_t crateId = 0;  // the CrateID parameter; part of every event's address
};

struct ChannelStatistics {
    double liveTime = 0;        // s
    double inputCountRate = 0;  // 1/s
    double outputCountRate = 0; // 1/s
};

struct ModuleStatistics {
    double realTime = 0; // s
    std::vector<ChannelStatistics> channels;
    // The way of the list-mode data in this run: from the module to memory by a
    // thread of the PixieSDK, and from there to us by readFifo().
    uint64_t bytesFromModule = 0;
    uint64_t bytesTaken = 0;
    // Events or data may be missing from the file if any of these is not 0.
    // PixieSDK 5.3 never counts fifoOverflows; fifoDropped is in words.
    uint64_t fifoOverflows = 0;
    uint64_t fifoDropped = 0;
    uint64_t hardwareFifoOverflows = 0;
};

// Samples straight from the ADC of one channel, without a trigger.
struct AdcTrace {
    double step = 0; // us between samples; the XDT parameter
    std::vector<uint16_t> samples;
};

// Baselines of the energy filter, as measured by the module between pulses.
struct Baselines {
    std::vector<double> times; // s since the first one
    std::vector<double> values;
};

class HardwareError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Calls throw HardwareError if they fail. Not thread safe: use one thread.
class Crate {
public:
    virtual ~Crate() = default;

    // Finds the modules, loads their firmware and starts them with default
    // parameters. The parameters in `settings` are written by applyParameters().
    virtual void boot(const CrateSettings &settings) = 0;

    virtual std::vector<ModuleInfo> modules() const = 0;

    virtual uint32_t readModuleParameter(int module, const std::string &name) = 0;
    virtual void writeModuleParameter(int module, const std::string &name, uint32_t value) = 0;
    virtual double readChannelParameter(int module, int channel, const std::string &name) = 0;
    virtual void writeChannelParameter(int module, int channel, const std::string &name,
                                       double value) = 0;

    // Starts a new list-mode run in all modules at the same time, with all
    // clocks set to zero.
    virtual void startRun() = 0;
    virtual void endRun() = 0;
    virtual bool runActive() = 0;

    // Appends the list-mode data that is ready to `data` and returns the number
    // of words added. The data can start and end in the middle of an event.
    virtual size_t readFifo(int module, std::vector<uint32_t> &data) = 0;

    virtual ModuleStatistics statistics(int module) = 0;

    // The rest is for the scope, and not possible during a run.

    // One result per channel, recorded at the same time. A trace takes as long
    // as its samples do: up to several seconds if XDT is large.
    virtual std::vector<AdcTrace> adcTraces(int module, const std::vector<int> &channels) = 0;
    virtual std::vector<Baselines> baselines(int module, const std::vector<int> &channels) = 0;

    // A run that only fills the energy histograms in one module. Stop it with
    // endRun(). The histograms can be read during the run and afterwards.
    virtual void startHistogramRun(int module) = 0;
    virtual std::vector<uint32_t> energyHistogram(int module, int channel) = 0;

    // These two change parameters, so read them back afterwards.
    // Sets VOFFSET in all channels so that the signal is at BASELINE_PERCENT.
    virtual void adjustOffsets(int module) = 0;
    // Sets BLCUT from the noise. Not for Rev H; neither is baselines().
    virtual void findBaselineCut(int module, int channel) = 0;
};

} // namespace ocldaq
