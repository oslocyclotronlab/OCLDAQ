#include "hardware/pixie_crate.h"

#include "config/settings.h"
#include "format/list_mode.h"

#include <pixie16/pixie16.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>

#include <unistd.h>

namespace ocldaq {
namespace {

constexpr unsigned short listModeRun = 0x100;
constexpr unsigned short newRun = 1; // 0 would continue the previous run

// Every SDK call returns a negative number if it failed.
int check(const std::string &call, int result)
{
    if (result >= 0)
        return result;
    char text[1024] = "";
    PixieGetReturnCodeText(result, text, sizeof(text));
    throw HardwareError(call + " failed (" + std::to_string(result) + "): " + text +
                        ". See Pixie16Msg.log.");
}

std::string label(const char *call, int module, int channel, const std::string &name)
{
    std::string text = std::string(call) + "(module " + std::to_string(module);
    if (channel >= 0)
        text += ", channel " + std::to_string(channel);
    return text + ", " + name + ")";
}

// "r46540" or "46540" becomes 46540. The simulated firmware has no number.
uint32_t firmwareNumber(const char *text)
{
    while (*text != '\0' && !std::isdigit(static_cast<unsigned char>(*text)))
        ++text;
    return uint32_t(std::strtoul(text, nullptr, 10));
}

} // namespace

PixieCrate::~PixieCrate()
{
    try {
        close();
    } catch (const std::exception &error) {
        std::cerr << "Closing the crate: " << error.what() << '\n';
    }
}

void PixieCrate::close()
{
    if (!isOpen)
        return;
    isOpen = false;
    if (runActive())
        endRun();
    check("Pixie16ExitSystem", Pixie16ExitSystem(allModules()));
}

unsigned short PixieCrate::allModules() const { return moduleCount; }

void PixieCrate::boot(const CrateSettings &settings)
{
    if (!isOpen)
        open();
    else if (runActive())
        throw HardwareError("stop the run before booting the modules");

    registerFirmware(settings);
    loadDefaultParameters();
    readModuleList();

    if (settings.fifo) {
        module_fifo_config fifo{};
        fifo.buffers = settings.fifo->buffers;
        fifo.dma_trigger_level_bytes = settings.fifo->dmaTriggerLevelBytes;
        fifo.hold_usecs = settings.fifo->holdUsecs;
        fifo.idle_wait_usecs = settings.fifo->idleWaitUsecs;
        fifo.run_wait_usecs = settings.fifo->runWaitUsecs;
        fifo.bandwidth_mb_per_sec = settings.fifo->bandwidthMbPerSec;
        for (const auto &module : moduleList)
            check("PixieSetFifoConfiguration",
                  PixieSetFifoConfiguration(static_cast<unsigned short>(module.number), &fifo));
    }
}

void PixieCrate::open()
{
    static bool openedBefore = false;
    if (openedBefore)
        throw HardwareError("the PixieSDK can open the crate only once. Restart the readout.");

    // At its normal log level the SDK writes a line for every FIFO read.
    // Set PIXIE16_LOG_LEVEL yourself to get more.
    setenv("PIXIE16_LOG_LEVEL", "warning", 0);

    // Without a slot map the SDK opens all modules, whatever number we ask for,
    // and there is no call that tells how many it found.
    check("Pixie16InitSystem", Pixie16InitSystem(1, nullptr, offline ? 1 : 0));
    module_config info{};
    moduleCount = 0;
    while (PixieGetModuleInfo(moduleCount, &info) >= 0)
        ++moduleCount;
    isOpen = openedBefore = true;
}

void PixieCrate::registerFirmware(const CrateSettings &settings)
{
    // Firmware installed in the SDK's standard folder is found without this.
    for (const auto &set : settings.firmware) {
        const std::pair<const char *, const std::string &> files[] = {
            {"sys", set.sys}, {"fippi", set.fippi}, {"dsp", set.dsp}, {"var", set.var}};
        for (const auto &[device, path] : files) {
            if (!offline && !std::filesystem::exists(path))
                throw HardwareError("firmware file " + path + " does not exist");
            check("PixieRegisterCrateFirmware " + path,
                  PixieRegisterCrateFirmware(set.version, set.revision, set.adcMsps, set.adcBits,
                                             device, path.c_str()));
        }
    }
}

void PixieCrate::loadDefaultParameters()
{
    // The SDK can only take parameters from a JSON file while booting. For
    // modules that are not in the file it uses its own defaults, so with an
    // empty list every boot starts from the same known state. Our own
    // parameters are written afterwards, by applyParameters().
    const auto path = std::filesystem::temp_directory_path() /
                      ("ocldaq-defaults-" + std::to_string(getpid()) + ".json");
    std::ofstream(path) << "[]\n";
    const int result = PixieBootCrate(path.c_str(), PIXIE_BOOT_RESET_LOAD);
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    check("PixieBootCrate", result);
}

void PixieCrate::readModuleList()
{
    moduleList.clear();
    for (unsigned short number = 0; number < moduleCount; ++number) {
        module_config info{};
        check("PixieGetModuleInfo", PixieGetModuleInfo(number, &info));
        ModuleInfo module;
        module.number = number;
        module.slot = info.slot;
        module.revision = info.revision;
        module.adcBits = info.adc_bit_resolution;
        module.adcMsps = info.adc_sampling_frequency;
        module.channels = info.number_of_channels;
        module.serial = info.serial_number;
        module.firmware = firmwareNumber(info.fw_revision);
        module.crateId = readModuleParameter(number, "CrateID");
        if (module.firmware != 0 && module.firmware < minimumFirmware)
            throw HardwareError("the module in slot " + std::to_string(module.slot) +
                                " has firmware " + std::to_string(module.firmware) +
                                "; this DAQ needs " + std::to_string(minimumFirmware) +
                                " or newer");
        moduleList.push_back(module);
    }
}

uint32_t PixieCrate::readModuleParameter(int module, const std::string &name)
{
    unsigned int value = 0;
    check(label("Pixie16ReadSglModPar", module, -1, name),
          Pixie16ReadSglModPar(name.c_str(), &value, static_cast<unsigned short>(module)));
    return value;
}

void PixieCrate::writeModuleParameter(int module, const std::string &name, uint32_t value)
{
    check(label("Pixie16WriteSglModPar", module, -1, name),
          Pixie16WriteSglModPar(name.c_str(), value, static_cast<unsigned short>(module)));
    if (name == "CrateID")
        moduleList.at(size_t(module)).crateId = readModuleParameter(module, name);
}

double PixieCrate::readChannelParameter(int module, int channel, const std::string &name)
{
    double value = 0;
    check(label("Pixie16ReadSglChanPar", module, channel, name),
          Pixie16ReadSglChanPar(name.c_str(), &value, static_cast<unsigned short>(module),
                                static_cast<unsigned short>(channel)));
    return value;
}

void PixieCrate::writeChannelParameter(int module, int channel, const std::string &name,
                                       double value)
{
    check(label("Pixie16WriteSglChanPar", module, channel, name),
          Pixie16WriteSglChanPar(name.c_str(), value, static_cast<unsigned short>(module),
                                 static_cast<unsigned short>(channel)));
}

void PixieCrate::prepareRun(bool together)
{
    // The SDK copies these to all modules.
    // The modules end a histogram run by themselves after this time. The default
    // of the SDK is only 10 s. According to the Programmer's Manual, list-mode
    // runs do not use it.
    const double seconds = 99999;
    writeModuleParameter(0, "HOST_RT_PRESET", Decimal2IEEEFloating(seconds));
    // IN_SYNCH = 0 resets the clocks when the run starts, and SYNCH_WAIT = 1
    // makes the modules wait for each other.
    writeModuleParameter(0, "IN_SYNCH", together ? 0 : 1);
    writeModuleParameter(0, "SYNCH_WAIT", together ? 1 : 0);
}

void PixieCrate::startRun()
{
    prepareRun(true);
    check("Pixie16StartListModeRun", Pixie16StartListModeRun(allModules(), listModeRun, newRun));
}

void PixieCrate::endRun()
{
    // With SYNCH_WAIT = 1, stopping one module stops the others too. Ask each
    // of them anyway, in case one did not get the message.
    for (const auto &module : moduleList) {
        const auto number = static_cast<unsigned short>(module.number);
        if (check("Pixie16CheckRunStatus", Pixie16CheckRunStatus(number)) == 1)
            check("Pixie16EndRun", Pixie16EndRun(number));
    }
}

bool PixieCrate::runActive()
{
    for (const auto &module : moduleList)
        if (check("Pixie16CheckRunStatus",
                  Pixie16CheckRunStatus(static_cast<unsigned short>(module.number))) == 1)
            return true;
    return false;
}

size_t PixieCrate::readFifo(int module, std::vector<uint32_t> &data)
{
    // The SDK has a thread per module that moves data from the hardware FIFO to
    // memory. These two calls only look at that memory.
    const auto number = static_cast<unsigned short>(module);
    unsigned int words = 0;
    check("Pixie16CheckExternalFIFOStatus", Pixie16CheckExternalFIFOStatus(&words, number));
    if (words == 0)
        return 0;
    const size_t start = data.size();
    data.resize(start + words);
    const int result = Pixie16ReadDataFromExternalFIFO(data.data() + start, words, number);
    if (result < 0)
        data.resize(start);
    check("Pixie16ReadDataFromExternalFIFO", result);
    return words;
}

ModuleStatistics PixieCrate::statistics(int module)
{
    const auto number = static_cast<unsigned short>(module);
    // The size is given in bytes.
    std::vector<unsigned int> raw(Pixie16GetStatisticsSize() / sizeof(unsigned int) + 1);
    check("Pixie16ReadStatisticsFromModule", Pixie16ReadStatisticsFromModule(raw.data(), number));

    ModuleStatistics result;
    result.realTime = Pixie16ComputeRealTime(raw.data(), number);
    for (int i = 0; i < moduleList.at(size_t(module)).channels; ++i) {
        const auto channel = static_cast<unsigned short>(i);
        result.channels.push_back({Pixie16ComputeLiveTime(raw.data(), number, channel),
                                   Pixie16ComputeInputCountRate(raw.data(), number, channel),
                                   Pixie16ComputeOutputCountRate(raw.data(), number, channel)});
    }

    module_fifo_stats fifo{};
    check("PixieReadRunFifoStats", PixieReadRunFifoStats(number, &fifo));
    result.bytesFromModule = fifo.dma_in;
    result.bytesTaken = fifo.out;
    result.fifoOverflows = fifo.overflows;
    result.fifoDropped = fifo.dropped;
    result.hardwareFifoOverflows = fifo.hw_overflows;
    return result;
}

std::vector<AdcTrace> PixieCrate::adcTraces(int moduleNumber, const std::vector<int> &channels)
{
    const auto module = static_cast<unsigned short>(moduleNumber);
    check("Pixie16AcquireADCTrace", Pixie16AcquireADCTrace(module)); // in all channels
    std::vector<AdcTrace> traces;
    for (const int number : channels) {
        const auto channel = static_cast<unsigned short>(number);
        unsigned int length = 0;
        check("PixieGetTraceLength", PixieGetTraceLength(module, channel, &length));
        AdcTrace &trace = traces.emplace_back();
        trace.step = readChannelParameter(moduleNumber, number, "XDT");
        trace.samples.resize(length);
        check("Pixie16ReadSglChanADCTrace",
              Pixie16ReadSglChanADCTrace(trace.samples.data(), length, module, channel));
    }
    return traces;
}

void PixieCrate::requireBaselines(int module) const
{
    if (moduleList.at(size_t(module)).revision >= revisionH)
        throw HardwareError("the PixieSDK cannot measure baselines in Rev H modules");
}

std::vector<Baselines> PixieCrate::baselines(int moduleNumber, const std::vector<int> &channels)
{
    requireBaselines(moduleNumber);
    const auto module = static_cast<unsigned short>(moduleNumber);
    check("Pixie16AcquireBaselines", Pixie16AcquireBaselines(module)); // in all channels
    std::vector<Baselines> results;
    for (const int number : channels) {
        const auto channel = static_cast<unsigned short>(number);
        // The SDK does not check the length: more than this reads outside its
        // memory.
        constexpr unsigned int sdkMaximum = 3640;
        unsigned int length = 0;
        check("PixieGetMaxNumBaselines", PixieGetMaxNumBaselines(module, channel, &length));
        length = std::min(length, sdkMaximum);
        Baselines &result = results.emplace_back();
        result.times.resize(length);
        result.values.resize(length);
        check("Pixie16ReadSglChanBaselines",
              Pixie16ReadSglChanBaselines(result.values.data(), result.times.data(),
                                          static_cast<unsigned short>(length), module, channel));
    }
    return results;
}

void PixieCrate::startHistogramRun(int module)
{
    prepareRun(false);
    check("Pixie16StartHistogramRun",
          Pixie16StartHistogramRun(static_cast<unsigned short>(module), newRun));
}

std::vector<uint32_t> PixieCrate::energyHistogram(int moduleNumber, int channelNumber)
{
    const auto module = static_cast<unsigned short>(moduleNumber);
    const auto channel = static_cast<unsigned short>(channelNumber);
    unsigned int length = 0;
    check("PixieGetHistogramLength", PixieGetHistogramLength(module, channel, &length));
    std::vector<uint32_t> histogram(length);
    check("Pixie16ReadHistogramFromModule",
          Pixie16ReadHistogramFromModule(histogram.data(), length, module, channel));
    return histogram;
}

void PixieCrate::adjustOffsets(int module)
{
    check("Pixie16AdjustOffsets", Pixie16AdjustOffsets(static_cast<unsigned short>(module)));
}

void PixieCrate::findBaselineCut(int module, int channel)
{
    requireBaselines(module);
    unsigned int cut = 0; // is also written to the module
    check("Pixie16BLcutFinder", Pixie16BLcutFinder(static_cast<unsigned short>(module),
                                                   static_cast<unsigned short>(channel), &cut));
}

} // namespace ocldaq
