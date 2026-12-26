#include "hardware/parameters.h"

#include "format/list_mode.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>

namespace ocldaq {

const std::vector<std::string> &moduleParameterNames()
{
    // Not included, because the DAQ or the SDK sets them:
    //   IN_SYNCH, SYNCH_WAIT, HOST_RT_PRESET, MAX_EVENTS   run control
    //   MODULE_FORMAT, MODULE_NUMBER, ModID, SlotID        module identity
    // MODULE_CSRA, and CHANNEL_CSRB below, no longer exist in version 5 of the
    // SDK: reading or writing them is an error.
    static const std::vector<std::string> names = {
        "SLOW_FILTER_RANGE", "FAST_FILTER_RANGE", "MODULE_CSRB", "CrateID",
        "FastTrigBackplaneEna",
        "TrigConfig0", "TrigConfig1", "TrigConfig2", "TrigConfig3",
    };
    return names;
}

const std::vector<std::string> &channelParameterNames()
{
    static const std::vector<std::string> names = {
        // Control bits: polarity, gain, what to record, trigger logic
        "CHANNEL_CSRA",
        // Input
        "VOFFSET", "TAU", "INTEGRATOR",
        // Trigger filter. The threshold is stored relative to the rise time.
        "TRIGGER_RISETIME", "TRIGGER_FLATTOP", "TRIGGER_THRESHOLD",
        // Energy filter
        "ENERGY_RISETIME", "ENERGY_FLATTOP", "BLCUT", "BASELINE_PERCENT", "BASELINE_AVERAGE",
        "EMIN", "BINFACTOR", "RESET_DELAY",
        // CFD
        "CFDDelay", "CFDScale", "CFDThresh",
        // Traces
        "TRACE_LENGTH", "TRACE_DELAY", "XDT",
        // Trigger logic and coincidences
        "FASTTRIGBACKLEN", "ExternDelayLen", "ExtTrigStretch", "ChanTrigStretch", "FtrigoutDelay",
        "VetoStretch", "MultiplicityMaskL", "MultiplicityMaskH",
        // Charge integrals
        "QDCLen0", "QDCLen1", "QDCLen2", "QDCLen3", "QDCLen4", "QDCLen5", "QDCLen6", "QDCLen7",
    };
    return names;
}

namespace {

bool contains(const std::vector<std::string> &names, const std::string &name)
{
    return std::find(names.begin(), names.end(), name) != names.end();
}

std::string where(int slot, int channel, const std::string &name)
{
    std::string text = "slot " + std::to_string(slot);
    if (channel >= 0)
        text += " channel " + std::to_string(channel);
    return text + ": " + name;
}

bool differs(double requested, double actual)
{
    // The second limit is for offsets close to 0 V.
    const double tolerance = 0.01 * std::max(std::abs(requested), std::abs(actual));
    return std::abs(requested - actual) > std::max(tolerance, 1e-4);
}

const ModuleInfo &moduleInSlot(const std::vector<ModuleInfo> &modules, int slot)
{
    for (const auto &module : modules)
        if (module.slot == slot)
            return module;
    throw std::invalid_argument("there are settings for slot " + std::to_string(slot) +
                                ", but no module in that slot");
}

// The settings hold one value per channel, or a single value for all of them.
double channelValue(const std::vector<double> &values, int channel)
{
    return values.size() == 1 ? values.front() : values.at(size_t(channel));
}

// The SDK rounds some values down. A value that was read from a module can then
// come back one step lower every time it is written, because of the last digit.
// A tiny increase prevents that. Large values are bit masks: leave them alone.
double roundingSafe(double value)
{
    return std::abs(value) < 1e6 ? value + std::abs(value) * 1e-9 : value;
}

} // namespace

void checkParameters(const std::vector<ModuleInfo> &modules, const CrateSettings &settings)
{
    std::set<int> slots;
    for (const auto &wanted : settings.modules) {
        const ModuleInfo &module = moduleInSlot(modules, wanted.slot);
        if (!slots.insert(wanted.slot).second)
            throw std::invalid_argument("slot " + std::to_string(wanted.slot) +
                                        " is listed twice in the settings");

        for (const auto &[name, value] : wanted.parameters)
            if (!contains(moduleParameterNames(), name))
                throw std::invalid_argument(where(wanted.slot, -1, name) +
                                            " is not a module parameter");

        for (const auto &[name, values] : wanted.channels) {
            if (!contains(channelParameterNames(), name))
                throw std::invalid_argument(where(wanted.slot, -1, name) +
                                            " is not a channel parameter");
            if (values.size() != 1 && values.size() != size_t(module.channels))
                throw std::invalid_argument(
                    where(wanted.slot, -1, name) + " has " + std::to_string(values.size()) +
                    " values, but the module has " + std::to_string(module.channels) + " channels");
            for (size_t channel = 0; channel < values.size(); ++channel) {
                const double value = values[channel];
                // VOFFSET is the only parameter that can be negative.
                const double minimum = name == "VOFFSET" ? -1.5 : 0.0;
                const double maximum =
                    name == "VOFFSET" ? 1.5 : double(std::numeric_limits<uint32_t>::max());
                if (!std::isfinite(value) || value < minimum || value > maximum)
                    throw std::invalid_argument(where(wanted.slot, int(channel), name) +
                                                " cannot be " + std::to_string(value));
            }
        }
    }
}

std::vector<ParameterChange> applyParameters(Crate &crate, const CrateSettings &settings)
{
    const auto modules = crate.modules();
    checkParameters(modules, settings);

    std::vector<ParameterChange> changes;
    for (const auto &wanted : settings.modules) {
        const ModuleInfo &module = moduleInSlot(modules, wanted.slot);

        for (const auto &name : moduleParameterNames())
            if (auto it = wanted.parameters.find(name); it != wanted.parameters.end())
                crate.writeModuleParameter(module.number, name, it->second);

        // Some parameters limit each other (energy rise time and flat top must
        // fit in the same filter), so a value can be cut when it is written
        // because of an old value that is about to change. Writing twice
        // removes any dependence on what was there before.
        for (int pass = 1; pass <= 2; ++pass)
            for (const auto &name : channelParameterNames()) {
                // Offsets depend on nothing else, and are slow: for every
                // write the SDK sets all offsets of the module, 6 ms each.
                if (pass == 2 && name == "VOFFSET")
                    continue;
                const auto it = wanted.channels.find(name);
                if (it == wanted.channels.end())
                    continue;
                for (int channel = 0; channel < module.channels; ++channel) {
                    const double value = channelValue(it->second, channel);
                    if (crate.readChannelParameter(module.number, channel, name) != value)
                        crate.writeChannelParameter(module.number, channel, name,
                                                    roundingSafe(value));
                }
            }

        for (const auto &[name, value] : wanted.parameters) {
            const double actual = crate.readModuleParameter(module.number, name);
            if (actual != double(value))
                changes.push_back({module.slot, -1, name, double(value), actual});
        }
        for (const auto &[name, values] : wanted.channels)
            for (int channel = 0; channel < module.channels; ++channel) {
                const double value = channelValue(values, channel);
                const double actual = crate.readChannelParameter(module.number, channel, name);
                if (differs(value, actual))
                    changes.push_back({module.slot, channel, name, value, actual});
            }
    }
    return changes;
}

std::vector<ModuleSettings> readParameters(Crate &crate)
{
    std::vector<ModuleSettings> result;
    for (const auto &module : crate.modules()) {
        ModuleSettings settings;
        settings.slot = module.slot;
        for (const auto &name : moduleParameterNames())
            settings.parameters[name] = crate.readModuleParameter(module.number, name);
        for (const auto &name : channelParameterNames()) {
            auto &values = settings.channels[name];
            for (int channel = 0; channel < module.channels; ++channel)
                values.push_back(crate.readChannelParameter(module.number, channel, name));
        }
        result.push_back(std::move(settings));
    }
    return result;
}

void checkAddresses(const std::vector<ModuleInfo> &modules)
{
    std::map<uint32_t, const ModuleInfo *> owners;
    for (const auto &module : modules)
        for (int channel = 0; channel < module.channels; ++channel) {
            const uint32_t address = encodeAddress(
                {module.crateId, uint32_t(module.slot), uint32_t(channel)}, module.revision);
            const auto [it, isNew] = owners.emplace(address, &module);
            if (!isNew)
                throw std::invalid_argument(
                    "the modules in slots " + std::to_string(it->second->slot) + " and " +
                    std::to_string(module.slot) +
                    " would give events with the same address. Give the Rev H modules CrateID 1, "
                    "2 or 3 and the older modules CrateID 0.");
        }
}

void checkRunLeader(Crate &crate)
{
    constexpr uint32_t chassisMaster = 1u << 6;
    int leaders = 0;
    for (const auto &module : crate.modules())
        if (crate.readModuleParameter(module.number, "MODULE_CSRB") & chassisMaster)
            ++leaders;
    if (leaders != 1)
        throw std::invalid_argument(
            std::to_string(leaders) + " modules have bit 6 (chassis master, value 64) set in "
            "MODULE_CSRB. Exactly one is needed, to start all modules at the same time.");
}

} // namespace ocldaq
