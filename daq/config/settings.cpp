#include "config/settings.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <charconv>
#include <fstream>
#include <initializer_list>
#include <sstream>
#include <stdexcept>

namespace ocldaq {
namespace {

std::string atLine(const YAML::Node &node)
{
    return "line " + std::to_string(node.Mark().line + 1) + ": ";
}

void checkKeys(const YAML::Node &node, std::initializer_list<const char *> allowed)
{
    if (!node.IsMap())
        throw std::runtime_error(atLine(node) + "expected 'name: value' entries");
    for (const auto &entry : node) {
        const auto key = entry.first.as<std::string>();
        if (std::find(allowed.begin(), allowed.end(), key) == allowed.end())
            throw std::runtime_error(atLine(entry.first) + "unknown setting '" + key + "'");
    }
}

template <typename T> T required(const YAML::Node &node, const char *key)
{
    if (!node[key])
        throw std::runtime_error(atLine(node) + "'" + key + "' is missing");
    return node[key].as<T>();
}

FirmwareSet parseFirmware(const YAML::Node &node)
{
    checkKeys(node, {"version", "revision", "adc_msps", "adc_bits", "sys", "fippi", "dsp", "var"});
    FirmwareSet set;
    set.version = required<uint32_t>(node, "version");
    set.revision = required<int>(node, "revision");
    set.adcMsps = required<int>(node, "adc_msps");
    set.adcBits = required<int>(node, "adc_bits");
    set.sys = required<std::string>(node, "sys");
    set.fippi = required<std::string>(node, "fippi");
    set.dsp = required<std::string>(node, "dsp");
    set.var = required<std::string>(node, "var");
    return set;
}

FifoSettings parseFifo(const YAML::Node &node)
{
    checkKeys(node, {"buffers", "dma_trigger_level_bytes", "hold_usecs", "idle_wait_usecs",
                     "run_wait_usecs", "bandwidth_mb_per_sec"});
    FifoSettings fifo;
    const auto read = [&node](const char *key, size_t &value) {
        if (node[key])
            value = node[key].as<size_t>();
    };
    read("buffers", fifo.buffers);
    read("dma_trigger_level_bytes", fifo.dmaTriggerLevelBytes);
    read("hold_usecs", fifo.holdUsecs);
    read("idle_wait_usecs", fifo.idleWaitUsecs);
    read("run_wait_usecs", fifo.runWaitUsecs);
    read("bandwidth_mb_per_sec", fifo.bandwidthMbPerSec);
    return fifo;
}

ModuleSettings parseModule(const YAML::Node &node)
{
    checkKeys(node, {"slot", "parameters", "channels"});
    ModuleSettings module;
    module.slot = required<int>(node, "slot");
    if (const auto parameters = node["parameters"])
        for (const auto &entry : parameters)
            module.parameters[entry.first.as<std::string>()] = entry.second.as<uint32_t>();
    if (const auto channels = node["channels"])
        for (const auto &entry : channels) {
            auto &values = module.channels[entry.first.as<std::string>()];
            if (entry.second.IsSequence())
                values = entry.second.as<std::vector<double>>();
            else
                values = {entry.second.as<double>()};
        }
    return module;
}

} // namespace

std::string numberToText(double value)
{
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    return {buffer, result.ptr};
}

CrateSettings parseCrateSettings(const YAML::Node &node)
{
    checkKeys(node, {"firmware", "fifo", "modules"});
    CrateSettings settings;
    for (const auto &entry : node["firmware"])
        settings.firmware.push_back(parseFirmware(entry));
    if (node["fifo"])
        settings.fifo = parseFifo(node["fifo"]);
    for (const auto &entry : node["modules"])
        settings.modules.push_back(parseModule(entry));
    return settings;
}

CrateSettings readCrateSettings(const std::string &yaml)
{
    const YAML::Node file = YAML::Load(yaml);
    // The settings are under 'xia:', both in a settings file and in the YAML
    // file of a run, so a run file can be used as settings.
    if (!file.IsMap() || !file["xia"])
        throw std::runtime_error("there is no 'xia:' section");
    return parseCrateSettings(file["xia"]);
}

CrateSettings loadCrateSettings(const std::string &path)
{
    std::ifstream file(path);
    std::stringstream text;
    text << file.rdbuf();
    if (!file)
        throw std::runtime_error(path + ": could not read the file");
    try {
        return readCrateSettings(text.str());
    } catch (const std::exception &error) {
        throw std::runtime_error(path + ": " + error.what());
    }
}

void emitCrateSettings(YAML::Emitter &out, const CrateSettings &settings)
{
    out << YAML::BeginMap;
    if (!settings.firmware.empty()) {
        out << YAML::Key << "firmware" << YAML::Value << YAML::BeginSeq;
        for (const auto &set : settings.firmware)
            out << YAML::BeginMap << YAML::Key << "version" << YAML::Value << set.version
                << YAML::Key << "revision" << YAML::Value << set.revision << YAML::Key
                << "adc_msps" << YAML::Value << set.adcMsps << YAML::Key << "adc_bits"
                << YAML::Value << set.adcBits << YAML::Key << "sys" << YAML::Value << set.sys
                << YAML::Key << "fippi" << YAML::Value << set.fippi << YAML::Key << "dsp"
                << YAML::Value << set.dsp << YAML::Key << "var" << YAML::Value << set.var
                << YAML::EndMap;
        out << YAML::EndSeq;
    }
    if (settings.fifo) {
        const auto &fifo = *settings.fifo;
        out << YAML::Key << "fifo" << YAML::Value << YAML::BeginMap << YAML::Key << "buffers"
            << YAML::Value << fifo.buffers << YAML::Key << "dma_trigger_level_bytes" << YAML::Value
            << fifo.dmaTriggerLevelBytes << YAML::Key << "hold_usecs" << YAML::Value
            << fifo.holdUsecs << YAML::Key << "idle_wait_usecs" << YAML::Value
            << fifo.idleWaitUsecs << YAML::Key << "run_wait_usecs" << YAML::Value
            << fifo.runWaitUsecs << YAML::Key << "bandwidth_mb_per_sec" << YAML::Value
            << fifo.bandwidthMbPerSec << YAML::EndMap;
    }
    out << YAML::Key << "modules" << YAML::Value << YAML::BeginSeq;
    for (const auto &module : settings.modules) {
        out << YAML::BeginMap << YAML::Key << "slot" << YAML::Value << module.slot;
        out << YAML::Key << "parameters" << YAML::Value << YAML::BeginMap;
        for (const auto &[name, value] : module.parameters)
            out << YAML::Key << name << YAML::Value << value;
        out << YAML::EndMap;
        out << YAML::Key << "channels" << YAML::Value << YAML::BeginMap;
        for (const auto &[name, values] : module.channels) {
            out << YAML::Key << name << YAML::Value << YAML::Flow << YAML::BeginSeq;
            for (const double value : values)
                out << numberToText(value);
            out << YAML::EndSeq;
        }
        out << YAML::EndMap << YAML::EndMap;
    }
    out << YAML::EndSeq << YAML::EndMap;
}

std::string crateSettingsToYaml(const CrateSettings &settings)
{
    YAML::Emitter out;
    out << YAML::BeginMap << YAML::Key << "xia" << YAML::Value;
    emitCrateSettings(out, settings);
    out << YAML::EndMap;
    return std::string(out.c_str()) + '\n';
}

void saveCrateSettings(const std::string &path, const CrateSettings &settings)
{
    std::ofstream file(path);
    file << crateSettingsToYaml(settings);
    file.close();
    if (!file)
        throw std::runtime_error("could not write " + path);
}

} // namespace ocldaq
