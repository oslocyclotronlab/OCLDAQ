#include "readout/service.h"

#include <algorithm>
#include <cctype>

namespace ocldaq {
namespace {

// The name is used for a folder and for files.
void checkRunName(const std::string &name)
{
    const bool valid = name.size() <= 63 && name.front() != '.' && name.front() != '-' &&
                       std::all_of(name.begin(), name.end(), [](unsigned char c) {
                           return std::isalnum(c) || c == '-' || c == '_' || c == '.';
                       });
    if (!valid)
        throw std::invalid_argument("the run name can only have letters a-z, digits, and - _ . "
                                    "inside the name, and at most 63 characters");
}

// The rates between two readings. The modules give averages since the start of
// the run, so go back to the number of counts first.
ChannelRates ratesBetween(const ModuleStatistics &before, const ModuleStatistics &after,
                          size_t channel)
{
    const auto &a = before.channels[channel];
    const auto &b = after.channels[channel];
    const double live = b.liveTime - a.liveTime;
    const double real = after.realTime - before.realTime;
    ChannelRates rates;
    if (live > 0)
        rates.input = (b.inputCountRate * b.liveTime - a.inputCountRate * a.liveTime) / live;
    if (real > 0)
        rates.output =
            (b.outputCountRate * after.realTime - a.outputCountRate * before.realTime) / real;
    return {std::max(rates.input, 0.0), std::max(rates.output, 0.0)};
}

std::vector<std::vector<ChannelRates>> averageRates(const std::vector<ModuleStatistics> &modules)
{
    std::vector<std::vector<ChannelRates>> rates;
    for (const auto &module : modules) {
        auto &list = rates.emplace_back();
        for (const auto &channel : module.channels)
            list.push_back({channel.inputCountRate, channel.outputCountRate});
    }
    return rates;
}

// The complete settings of the modules in `wanted`: what is not in there gets
// the present value.
CrateSettings withPresentValues(const CrateSettings &wanted, const CrateSettings &present)
{
    CrateSettings complete;
    for (auto module : wanted.modules) {
        for (const auto &now : present.modules)
            if (now.slot == module.slot) {
                module.parameters.insert(now.parameters.begin(), now.parameters.end());
                module.channels.insert(now.channels.begin(), now.channels.end());
            }
        complete.modules.push_back(std::move(module));
    }
    return complete;
}

} // namespace

const char *stateName(State state)
{
    switch (state) {
    case State::off: return "off";
    case State::booting: return "booting";
    case State::ready: return "ready";
    case State::writing: return "writing";
    case State::running: return "running";
    case State::stopping: return "stopping";
    }
    return "unknown";
}

Service::Service(std::unique_ptr<Crate> crate_, std::filesystem::path directory_)
    : crate(std::move(crate_)), runDirectory(std::move(directory_))
{
    // Start at the time, so that a version from before a restart is never valid.
    current.settingsVersion = uint64_t(std::chrono::system_clock::now().time_since_epoch() /
                                       std::chrono::milliseconds(1));
    thread = std::thread([this] { work(); });
}

Service::~Service()
{
    stopRequested = true;
    {
        const std::lock_guard lock(mutex);
        quit = true;
    }
    wakeUp.notify_one();
    thread.join();
}

ServiceStatus Service::status() const
{
    const std::lock_guard lock(mutex);
    return current;
}

CrateSettings Service::settings() const
{
    const std::lock_guard lock(mutex);
    return currentSettings;
}

void Service::work()
{
    while (true) {
        std::function<void()> job;
        {
            std::unique_lock lock(mutex);
            wakeUp.wait(lock, [this] { return quit || !jobs.empty(); });
            if (quit)
                return;
            job = std::move(jobs.front());
            jobs.pop();
        }
        job();
    }
}

void Service::enqueue(std::function<void()> job)
{
    {
        const std::lock_guard lock(mutex);
        jobs.push(std::move(job));
    }
    wakeUp.notify_one();
}

void Service::requireReady(const char *what) const
{
    if (current.state != State::ready)
        throw WrongState(std::string("cannot ") + what + " now: the crate is " +
                         stateName(current.state));
}

void Service::finish(State to, const std::string &error)
{
    const std::lock_guard lock(mutex);
    current.state = to;
    current.error = error;
}

void Service::readSettingsBack()
{
    auto modules = readParameters(*crate);
    auto info = crate->modules(); // the CrateID can have changed
    const std::lock_guard lock(mutex);
    currentSettings.modules = std::move(modules);
    current.modules = std::move(info);
    ++current.settingsVersion;
}

void Service::boot(const CrateSettings &wanted)
{
    {
        const std::lock_guard lock(mutex);
        if (current.state != State::off)
            requireReady("boot");
        current.state = State::booting;
        current.error.clear();
        current.note.clear();
        current.rates.clear();
        currentSettings = wanted;
    }
    enqueue([this, wanted] {
        try {
            crate->boot(wanted);
            const auto changes = applyParameters(*crate, wanted);
            readSettingsBack();
            std::string note;
            if (!changes.empty())
                note = std::to_string(changes.size()) +
                       " parameters did not get the value in the settings, because the modules "
                       "cannot have it. First: slot " + std::to_string(changes.front().slot) + " " +
                       changes.front().name + " is " + numberToText(changes.front().actual) +
                       ", not " + numberToText(changes.front().requested);
            finish(State::ready, "");
            const std::lock_guard lock(mutex);
            current.note = note;
        } catch (const std::exception &error) {
            finish(State::off, error.what());
        }
    });
}

std::vector<ParameterChange> Service::apply(const CrateSettings &wanted,
                                            std::optional<uint64_t> expectedVersion)
{
    {
        const std::lock_guard lock(mutex);
        requireReady("change settings");
        if (expectedVersion && *expectedVersion != current.settingsVersion)
            throw WrongState("the settings have been changed by someone else in the meantime");
        checkParameters(current.modules, wanted);
        current.state = State::writing;
        current.note.clear();
    }
    const auto complete = withPresentValues(wanted, settings());
    std::promise<std::vector<ParameterChange>> result;
    auto future = result.get_future();
    enqueue([&] {
        std::vector<ParameterChange> changes;
        std::exception_ptr failure;
        try {
            changes = applyParameters(*crate, complete);
        } catch (...) {
            failure = std::current_exception();
        }
        try {
            readSettingsBack(); // also after a failure: some may have been written
        } catch (...) {
            if (!failure)
                failure = std::current_exception();
        }
        {
            const std::lock_guard lock(mutex);
            if (!wanted.firmware.empty())
                currentSettings.firmware = wanted.firmware; // used at the next boot
            if (wanted.fifo)
                currentSettings.fifo = wanted.fifo;
        }
        finish(State::ready, "");
        if (failure)
            result.set_exception(failure);
        else
            result.set_value(std::move(changes));
    });
    return future.get();
}

std::string Service::startRun(std::string name, const std::string &comment,
                              std::optional<std::chrono::duration<double>> duration)
{
    if (name.empty())
        name = makeRunName("sirius");
    checkRunName(name);
    if (std::filesystem::exists(runDirectory / name))
        throw std::invalid_argument("there is already a run with the name " + name);
    {
        const std::lock_guard lock(mutex);
        requireReady("start a run");
        stopRequested = false;
        current.state = State::running;
        current.error.clear();
        current.runName = name;
        current.runComment = comment;
        current.progress = {};
        current.eventsPerSecond = 0;
        current.rates.clear();
        current.lastRun.reset();
    }
    RunOptions options;
    options.name = name;
    options.comment = comment;
    options.directory = runDirectory;
    options.duration = duration;
    enqueue([this, options] { takeRunNow(options); });
    return name;
}

void Service::stopRun()
{
    const std::lock_guard lock(mutex);
    if (current.state != State::running)
        throw WrongState(std::string("there is no run to stop: the crate is ") +
                         stateName(current.state));
    current.state = State::stopping;
    stopRequested = true;
}

void Service::takeRunNow(const RunOptions &options)
{
    previousStatistics.clear();
    try {
        auto result = takeRun(*crate, settings(), options, stopRequested,
                              [this](const RunProgress &progress) {
                                  {
                                      const std::lock_guard lock(mutex);
                                      const auto &old = current.progress;
                                      current.eventsPerSecond =
                                          double(progress.events - old.events) /
                                          (progress.seconds - old.seconds);
                                      current.progress = progress;
                                  }
                                  updateRates();
                              });
        const std::lock_guard lock(mutex);
        current.progress = {result.seconds, result.events, result.bytes};
        current.eventsPerSecond = result.seconds > 0 ? double(result.events) / result.seconds : 0;
        current.rates = averageRates(result.statistics);
        current.error = result.error;
        current.lastRun = std::move(result);
        current.state = State::ready;
    } catch (const std::exception &error) {
        finish(State::ready, error.what()); // the run could not be started
    }
}

void Service::updateRates()
{
    std::vector<ModuleStatistics> now;
    try {
        for (const auto &module : crate->modules())
            now.push_back(crate->statistics(module.number));
    } catch (const std::exception &) {
        return; // no rates to show is not a reason to stop a run
    }
    if (previousStatistics.size() == now.size()) {
        std::vector<std::vector<ChannelRates>> rates;
        for (size_t m = 0; m < now.size(); ++m) {
            auto &list = rates.emplace_back();
            for (size_t c = 0; c < now[m].channels.size(); ++c)
                list.push_back(ratesBetween(previousStatistics[m], now[m], c));
        }
        const std::lock_guard lock(mutex);
        current.rates = std::move(rates);
    }
    previousStatistics = std::move(now);
}

} // namespace ocldaq
