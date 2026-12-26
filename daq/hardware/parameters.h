// The Pixie-16 parameters we store in the settings, and how they are written.
#pragma once

#include "config/settings.h"
#include "hardware/crate.h"

#include <string>
#include <vector>

namespace ocldaq {

// Names as in the PixieSDK, in the order they must be written: the filter
// ranges change the meaning of the filter lengths, so they come first.
const std::vector<std::string> &moduleParameterNames();
const std::vector<std::string> &channelParameterNames();

// A parameter the module did not accept as written.
struct ParameterChange {
    int slot = 0;
    int channel = -1; // -1 for a module parameter
    std::string name;
    double requested = 0;
    double actual = 0;
};

// Throws std::invalid_argument if a name is unknown, a value cannot be used or
// the settings do not fit the modules. Nothing is written to the hardware.
//
// This is needed because the SDK does not check: a negative value is converted
// to a large number on one computer and to zero on another.
void checkParameters(const std::vector<ModuleInfo> &modules, const CrateSettings &settings);

// Checks and writes all parameters, then reads them back. Modules round values
// to what they can represent. Values that ended up more than 1 % away from the
// request are returned, so that they can be shown to the user.
std::vector<ParameterChange> applyParameters(Crate &crate, const CrateSettings &settings);

// Reads the parameters in use from all modules.
std::vector<ModuleSettings> readParameters(Crate &crate);

// Throws std::invalid_argument if two modules would give events with the same
// address. This can happen when Rev H modules share a crate with older ones.
void checkAddresses(const std::vector<ModuleInfo> &modules);

// Throws std::invalid_argument unless exactly one module is chosen to start the
// runs in all the others.
void checkRunLeader(Crate &crate);

} // namespace ocldaq
