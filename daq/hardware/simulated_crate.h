// An event generator that behaves like a crate of modules, for developing and
// testing without hardware.
//
// Events look like gamma rays from a source with two lines. Some hit several
// channels at almost the same time, so there are real coincidences between
// modules. The parameters CHANNEL_CSRA (bits 7, 8, 9 and 12) and TRACE_LENGTH
// decide what is recorded, as in the real modules. TAU, VOFFSET, XDT and
// BINFACTOR change the signals and histograms. Other parameters are only stored.
#pragma once

#include "hardware/crate.h"

#include <chrono>
#include <deque>
#include <map>
#include <random>

namespace ocldaq {

class SimulatedCrate : public Crate {
public:
    struct Options {
        double eventsPerSecond = 10000; // sum of all channels, before coincidences
        double coincidenceFraction = 0.2;
        uint32_t seed = 1;
        // Normally time follows the clock on the wall. In tests it is moved
        // forward by advance() instead.
        bool manualTime = false;
    };

    // Rev F 250 MSPS, Rev F 500 MSPS, Rev D 100 MSPS and Rev H 250 MSPS.
    static std::vector<ModuleInfo> defaultModules();

    explicit SimulatedCrate(Options options_) : SimulatedCrate(options_, defaultModules()) {}
    SimulatedCrate(Options options_, std::vector<ModuleInfo> modules_);

    void boot(const CrateSettings &settings) override;
    std::vector<ModuleInfo> modules() const override { return moduleList; }

    uint32_t readModuleParameter(int module, const std::string &name) override;
    void writeModuleParameter(int module, const std::string &name, uint32_t value) override;
    double readChannelParameter(int module, int channel, const std::string &name) override;
    void writeChannelParameter(int module, int channel, const std::string &name,
                               double value) override;

    void startRun() override;
    void endRun() override;
    bool runActive() override { return running; }
    size_t readFifo(int module, std::vector<uint32_t> &data) override;
    ModuleStatistics statistics(int module) override;
    std::vector<AdcTrace> adcTraces(int module, const std::vector<int> &channels) override;
    std::vector<Baselines> baselines(int module, const std::vector<int> &channels) override;
    void startHistogramRun(int module) override;
    std::vector<uint32_t> energyHistogram(int module, int channel) override;
    void adjustOffsets(int module) override;
    void findBaselineCut(int module, int channel) override;

    void advance(double seconds);
    uint64_t eventsGenerated() const { return generated; }

private:
    void generateUntil(double seconds);
    void addEvent(int module, int channel, double seconds, double energy);
    double baselineLevel(int module, int channel); // in ADC units
    double random() { return std::uniform_real_distribution<double>(0, 1)(engine); }

    Options options;
    std::vector<ModuleInfo> moduleList;
    std::vector<std::map<std::string, uint32_t>> moduleValues;
    std::vector<std::vector<std::map<std::string, double>>> channelValues;

    std::mt19937 engine;
    bool running = false;
    std::chrono::steady_clock::time_point started;
    double now = 0;       // s since the start of the run
    double nextEvent = 0; // s
    uint64_t generated = 0;
    std::vector<std::deque<uint32_t>> fifos;
    std::vector<std::vector<uint64_t>> counts;
    std::vector<uint64_t> wordsTaken; // per module
    int histogramModule = -1; // -1 except after startHistogramRun()
    std::vector<std::vector<uint32_t>> histograms; // per channel
};

} // namespace ocldaq
