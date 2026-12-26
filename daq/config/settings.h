// The settings of a crate, and how they are stored as YAML.
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace YAML {
class Node;
class Emitter;
} // namespace YAML

namespace ocldaq {

// Firmware for one type of module: four files with one version number.
struct FirmwareSet {
    uint32_t version = 0;
    int revision = 0;
    int adcMsps = 0;
    int adcBits = 0;
    std::string sys;   // communication FPGA (syspixie16_*.bin)
    std::string fippi; // signal processing FPGA (fippixie16_*.bin)
    std::string dsp;   // DSP code (*.ldr)
    std::string var;   // DSP variable list (*.var)
};

// How the SDK's own readout threads empty the modules. See the PixieSDK
// documentation of module_fifo_config.
struct FifoSettings {
    size_t buffers = 100;
    size_t dmaTriggerLevelBytes = 1024;
    size_t holdUsecs = 10000;
    size_t idleWaitUsecs = 150000;
    size_t runWaitUsecs = 5000;
    size_t bandwidthMbPerSec = 0; // 0 = no limit
};

struct ModuleSettings {
    int slot = 0;
    std::map<std::string, uint32_t> parameters;
    // One value per channel, or a single value used for all channels.
    std::map<std::string, std::vector<double>> channels;
};

struct CrateSettings {
    std::vector<FirmwareSet> firmware;
    std::optional<FifoSettings> fifo;
    std::vector<ModuleSettings> modules;
};

// These throw std::runtime_error with the file name and line if something is
// wrong. Unknown keys are errors, so that a typing mistake is not ignored.
CrateSettings loadCrateSettings(const std::string &path);
CrateSettings readCrateSettings(const std::string &yaml); // from the text of a file
CrateSettings parseCrateSettings(const YAML::Node &node);

void emitCrateSettings(YAML::Emitter &out, const CrateSettings &settings);
std::string crateSettingsToYaml(const CrateSettings &settings); // the text of a file
void saveCrateSettings(const std::string &path, const CrateSettings &settings);

// The shortest text that gives exactly the same number when it is read back.
std::string numberToText(double value);

} // namespace ocldaq
