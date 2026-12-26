// The readout as a service: remembers the state of the crate, and does what the
// web interface asks for, one thing at a time.
#pragma once

#include "config/settings.h"
#include "hardware/crate.h"
#include "hardware/parameters.h"
#include "readout/run.h"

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
};
const char *stateName(State state);

// The request does not fit the state, e.g. new settings during a run.
class WrongState : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct ChannelRates {
    double input = 0;  // 1/s
    double output = 0; // 1/s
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

    const std::filesystem::path &directory() const { return runDirectory; }

private:
    void work();
    void enqueue(std::function<void()> job);
    void requireReady(const char *what) const; // the mutex must be locked
    void finish(State to, const std::string &error);
    void readSettingsBack();
    void takeRunNow(const RunOptions &options);
    void updateRates();

    const std::unique_ptr<Crate> crate;
    const std::filesystem::path runDirectory;

    mutable std::mutex mutex; // protects current, currentSettings, jobs and quit
    ServiceStatus current;
    CrateSettings currentSettings;
    std::queue<std::function<void()>> jobs;
    bool quit = false;

    std::atomic<bool> stopRequested = false;
    std::vector<ModuleStatistics> previousStatistics; // only used by the thread
    std::condition_variable wakeUp;
    std::thread thread; // last, so that everything else exists when it starts
};

} // namespace ocldaq
