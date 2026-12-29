// The readout as a service: remembers the state of the crate, and does what the
// web interface asks for, one thing at a time.
#pragma once

#include "config/settings.h"
#include "hardware/crate.h"
#include "hardware/parameters.h"
#include "readout/event_stream.h"
#include "readout/run.h"
#include "readout/trace_monitor.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace ocldaq {

enum class State {
    off,      // not booted
    booting,
    ready,
    writing,  // changing parameters
    running,
    stopping, // saving the last data
    measuring, // energy histograms for the scope
};
const char *stateName(State state);

// The name is used for a folder and for files. Throws std::invalid_argument.
void checkRunName(const std::string &name);

// The request does not fit the state, e.g. new settings during a run.
class WrongState : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct ChannelRates {
    double input = 0;  // 1/s
    double output = 0; // 1/s
};

// The data of one module on its way to the disk.
struct DataFlow {
    double bytesPerSecond = 0; // from the module
    uint64_t waitingBytes = 0; // read by the PixieSDK, but not yet by us
    // Since the start of the run. Data may be missing if they are not 0.
    uint64_t hardwareOverflows = 0; // how often the FIFO in the module was full
    uint64_t droppedBytes = 0;      // because there was no memory left
};

// From the newest histogram run, or the one in progress.
struct EnergyHistograms {
    int slot = -1; // -1 if there has been none
    double seconds = 0;
    std::vector<std::vector<uint32_t>> channels;
};

struct ServiceStatus {
    State state = State::off;
    std::string error; // why the last boot or run failed
    std::string note;  // parameters that were changed by the modules during boot
    std::vector<ModuleInfo> modules;
    uint64_t settingsVersion = 0; // changes every time the settings do

    // The current run, or the last one if none is active.
    std::string runName;
    std::string runComment;
    RunProgress progress;
    double eventsPerSecond = 0;
    // Per module: in a run over the last seconds, afterwards over the whole run.
    std::vector<std::vector<ChannelRates>> rates;
    std::vector<DataFlow> flow;
    std::optional<RunResult> lastRun; // empty until a run has ended
};

// All functions can be called from any thread. The crate is only used by the
// service's own thread, because it is not thread safe.
class Service {
public:
    // Runs are written to `directory`.
    Service(std::unique_ptr<Crate> crate_, std::filesystem::path directory_);
    ~Service(); // stops the run, if there is one, and saves its data

    ServiceStatus status() const;

    // The parameters as read back from the modules. Empty until booted.
    CrateSettings settings() const;

    // Returns at once. Follow the progress with status().
    void boot(const CrateSettings &wanted);

    // Writes the parameters in `wanted` and keeps all others at their present
    // values. That needs some care: in the modules, the trigger threshold
    // depends on the rise time, and all filter lengths on the filter ranges.
    // Returns the values that the modules changed; see applyParameters().
    // `expectedVersion` protects against overwriting a change by someone else:
    // WrongState if the settings are no longer that version.
    std::vector<ParameterChange> apply(const CrateSettings &wanted,
                                       std::optional<uint64_t> expectedVersion = {});

    // An empty name gives one from the date and time. Returns the name.
    std::string startRun(std::string name, const std::string &comment,
                         std::optional<std::chrono::duration<double>> duration);
    void stopRun();

    // For the scope. The first two measure in a module, and are refused during a
    // run. They wait for their turn, but do not change the state: that would
    // disturb others who look at the web pages.
    // Without a channel they give all channels in the module. With `findPulse`,
    // traces are taken until the first channel has a pulse, or for 2 s.
    std::vector<AdcTrace> adcTraces(int slot, std::optional<int> channel, bool findPulse = false);
    std::vector<Baselines> baselines(int slot, std::optional<int> channel);
    // A trace from the data of the present run. Empty if there is no new one.
    std::optional<EventTrace> eventTrace(int slot, int channel);

    // Energy histograms, filled by one module. No data is saved.
    void startHistograms(int slot);
    void stopHistograms();
    EnergyHistograms histograms() const;

    // These let the module find a value for a parameter by itself, and return
    // when the new settings are in use. If that fails, the old ones are.
    void adjustOffsets(int slot);
    void findBaselineCut(int slot, int channel);

    // The events of all runs, for other programs.
    EventStream &events() { return stream; }

    const std::filesystem::path &directory() const { return runDirectory; }

private:
    void work();
    void enqueue(std::function<void()> job);
    void requireReady(const char *what) const; // the mutex must be locked
    // The mutex must be locked for these two.
    const ModuleInfo &moduleInSlot(int slot, std::optional<int> channel) const;
    std::vector<int> channelList(int slot, std::optional<int> channel) const;
    template <typename Action> auto inQueue(const char *what, int slot,
                                            std::optional<int> channel, Action action);
    void tune(const char *what, int slot, std::optional<int> channel,
              const std::function<void(int module)> &action);
    void histogramNow(int module);
    void finish(State to, const std::string &error);
    void readSettingsBack();
    void takeRunNow(const RunOptions &options);
    void updateRates();

    const std::unique_ptr<Crate> crate;
    const std::filesystem::path runDirectory;

    mutable std::mutex mutex; // protects everything down to quit
    ServiceStatus current;
    EnergyHistograms energies;
    CrateSettings currentSettings;
    std::queue<std::function<void()>> jobs;
    bool quit = false;

    TraceMonitor traces; // these two have their own mutex
    EventStream stream;
    std::atomic<bool> stopRequested = false;
    // Only used by the thread.
    std::vector<ModuleStatistics> previousStatistics;
    std::chrono::steady_clock::time_point previousTime;
    std::condition_variable wakeUp;
    std::thread thread; // last, so that everything else exists when it starts
};

} // namespace ocldaq
