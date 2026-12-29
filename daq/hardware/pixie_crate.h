// Real Pixie-16 modules, through the C interface of XIA's PixieSDK.
//
// This is the only part of the DAQ that calls the SDK.
//
// Two properties of SDK 5.3.0 to know about:
//
// - It can open the crate only once in the lifetime of a program: after
//   Pixie16ExitSystem, Pixie16InitSystem always fails. boot() can be called
//   many times, but there can be only one PixieCrate.
// - It starts the modules together only if all modules in the crate take part.
//   So we always use all of them, numbered in slot order.
#pragma once

#include "hardware/crate.h"

namespace ocldaq {

class PixieCrate : public Crate {
public:
    // With `offline`, the SDK simulates four modules in slots 2 to 5. Settings
    // can be tested that way, but the simulated modules give no events.
    explicit PixieCrate(bool offline_ = false) : offline(offline_) {}
    ~PixieCrate() override;
    PixieCrate(const PixieCrate &) = delete;
    PixieCrate &operator=(const PixieCrate &) = delete;

    void boot(const CrateSettings &settings) override;
    std::vector<ModuleInfo> modules() const override { return moduleList; }

    uint32_t readModuleParameter(int module, const std::string &name) override;
    void writeModuleParameter(int module, const std::string &name, uint32_t value) override;
    double readChannelParameter(int module, int channel, const std::string &name) override;
    void writeChannelParameter(int module, int channel, const std::string &name,
                               double value) override;

    void startRun() override;
    void endRun() override;
    bool runActive() override;
    size_t readFifo(int module, std::vector<uint32_t> &data) override;
    ModuleStatistics statistics(int module) override;
    std::vector<AdcTrace> adcTraces(int module, const std::vector<int> &channels) override;
    std::vector<Baselines> baselines(int module, const std::vector<int> &channels) override;
    void startHistogramRun(int module) override;
    std::vector<uint32_t> energyHistogram(int module, int channel) override;
    void adjustOffsets(int module) override;
    void findBaselineCut(int module, int channel) override;

private:
    void open();
    void registerFirmware(const CrateSettings &settings);
    void loadDefaultParameters();
    void readModuleList();
    void prepareRun(bool together);
    void requireBaselines(int module) const;
    void close();

    unsigned short allModules() const; // the module number that means "all of them"

    bool offline;
    bool isOpen = false;
    unsigned short moduleCount = 0;
    std::vector<ModuleInfo> moduleList;
};

} // namespace ocldaq
