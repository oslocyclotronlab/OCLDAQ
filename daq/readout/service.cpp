#include "readout/service.h"

#include "readout/scope.h"

#include <algorithm>
#include <cctype>
#include <numeric>

namespace ocldaq {
namespace {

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

DataFlow dataFlow(const ModuleStatistics &now, uint64_t bytesBefore, double seconds)
{
    DataFlow flow;
    if (seconds > 0 && now.bytesFromModule >= bytesBefore)
        flow.bytesPerSecond = double(now.bytesFromModule - bytesBefore) / seconds;
    if (now.bytesFromModule > now.bytesTaken)
        flow.waitingBytes = now.bytesFromModule - now.bytesTaken;
    flow.hardwareOverflows = now.hardwareFifoOverflows;
    flow.droppedBytes = now.fifoDropped * sizeof(uint32_t);
    // Dropped data was also read from the module, but does not wait for us.
    flow.waitingBytes -= std::min(flow.waitingBytes, flow.droppedBytes);
    return flow;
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

void checkRunName(const std::string &name)
{
    const bool valid = !name.empty() && name.size() <= 63 &&
                       name.front() != '.' && name.front() != '-' &&
                       std::all_of(name.begin(), name.end(), [](unsigned char c) {
                           return std::isalnum(c) || c == '-' || c == '_' || c == '.';
                       });
    if (!valid)
        throw std::invalid_argument("the run name can only have letters a-z, digits, and - _ . "
                                    "inside the name, and at most 63 characters");
}

const char *stateName(State state)
{
    switch (state) {
    case State::off: return "off";
    case State::booting: return "booting";
    case State::ready: return "ready";
    case State::writing: return "writing";
    case State::running: return "running";
    case State::stopping: return "stopping";
    case State::measuring: return "measuring";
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
        current.flow.clear();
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
        current.flow.clear();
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

const ModuleInfo &Service::moduleInSlot(int slot, std::optional<int> channel) const
{
    for (const auto &module : current.modules)
        if (module.slot == slot) {
            if (channel && (*channel < 0 || *channel >= module.channels))
                throw std::invalid_argument("the module in slot " + std::to_string(slot) +
                                            " has no channel " + std::to_string(*channel));
            return module;
        }
    throw std::invalid_argument("there is no module in slot " + std::to_string(slot));
}

std::vector<int> Service::channelList(int slot, std::optional<int> channel) const
{
    if (channel)
        return {*channel};
    std::vector<int> all(size_t(moduleInSlot(slot, {}).channels));
    std::iota(all.begin(), all.end(), 0);
    return all;
}

// Calls action(module, channels) in the service's thread and gives the result.
template <typename Action>
auto Service::inQueue(const char *what, int slot, std::optional<int> channel, Action action)
{
    using Result = decltype(action(0, std::vector<int>{}));
    std::promise<Result> promise;
    auto future = promise.get_future();
    {
        // Checked and queued in one step: a run or boot that is asked for
        // after this comes later in the queue.
        const std::lock_guard lock(mutex);
        requireReady(what);
        const int module = moduleInSlot(slot, channel).number;
        jobs.push([&promise, &action, module, channels = channelList(slot, channel)] {
            try {
                promise.set_value(action(module, channels));
            } catch (...) {
                promise.set_exception(std::current_exception());
            }
        });
    }
    wakeUp.notify_one();
    return future.get();
}

std::vector<AdcTrace> Service::adcTraces(int slot, std::optional<int> channel, bool findPulse)
{
    return inQueue("take a trace", slot, channel, [&](int module, const std::vector<int> &channels) {
        const auto giveUp = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (true) {
            auto result = crate->adcTraces(module, channels);
            if (!findPulse || hasPulse(result.front().samples) ||
                std::chrono::steady_clock::now() > giveUp)
                return result;
        }
    });
}

std::vector<Baselines> Service::baselines(int slot, std::optional<int> channel)
{
    return inQueue("measure baselines", slot, channel,
                   [&](int module, const std::vector<int> &channels) {
                       return crate->baselines(module, channels);
                   });
}

void Service::tune(const char *what, int slot, std::optional<int> channel,
                   const std::function<void(int module)> &action)
{
    int module = 0;
    CrateSettings old;
    {
        const std::lock_guard lock(mutex);
        requireReady(what);
        module = moduleInSlot(slot, channel).number;
        for (const auto &settings : currentSettings.modules)
            if (settings.slot == slot)
                old.modules = {settings};
        current.state = State::writing;
        current.note.clear();
    }
    std::promise<void> result;
    auto future = result.get_future();
    enqueue([&] {
        std::exception_ptr failure;
        try {
            action(module);
        } catch (...) {
            failure = std::current_exception();
            try {
                applyParameters(*crate, old); // it can have stopped halfway
            } catch (const std::exception &) {
                // the first error tells more
            }
        }
        try {
            readSettingsBack();
        } catch (...) {
            if (!failure)
                failure = std::current_exception();
        }
        finish(State::ready, "");
        if (failure)
            result.set_exception(failure);
        else
            result.set_value();
    });
    future.get();
}

void Service::adjustOffsets(int slot)
{
    tune("adjust the offsets", slot, {}, [this](int module) { crate->adjustOffsets(module); });
}

void Service::findBaselineCut(int slot, int channel)
{
    tune("find the baseline cut", slot, channel,
         [&](int module) { crate->findBaselineCut(module, channel); });
}

void Service::startHistograms(int slot)
{
    const std::lock_guard lock(mutex);
    requireReady("measure energies");
    const int module = moduleInSlot(slot, {}).number;
    stopRequested = false;
    current.state = State::measuring;
    current.error.clear();
    energies = {slot, 0, {}};
    jobs.push([this, module] { histogramNow(module); });
    wakeUp.notify_one();
}

void Service::stopHistograms()
{
    const std::lock_guard lock(mutex);
    if (current.state != State::measuring)
        throw WrongState("no energies are being measured");
    current.state = State::stopping;
    stopRequested = true;
}

EnergyHistograms Service::histograms() const
{
    const std::lock_guard lock(mutex);
    return energies;
}

void Service::histogramNow(int module)
{
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    std::string problem;
    const auto attempt = [&problem](const auto &action) {
        try {
            action();
        } catch (const std::exception &error) {
            if (problem.empty())
                problem = error.what();
        }
    };
    const auto start = Clock::now();
    const auto read = [&] {
        std::vector<std::vector<uint32_t>> channels;
        const auto modules = crate->modules();
        for (int channel = 0; channel < modules.at(size_t(module)).channels; ++channel)
            channels.push_back(crate->energyHistogram(module, channel));
        const std::lock_guard lock(mutex);
        energies.channels = std::move(channels);
        energies.seconds = std::chrono::duration<double>(Clock::now() - start).count();
    };
    attempt([&] {
        crate->startHistogramRun(module);
        auto next = Clock::now();
        while (!stopRequested) {
            if (Clock::now() >= next) {
                if (!crate->runActive())
                    throw HardwareError("the module stopped by itself");
                read();
                next = Clock::now() + 1s;
            }
            std::this_thread::sleep_for(20ms);
        }
    });
    attempt([&] { crate->endRun(); });
    attempt(read);
    finish(State::ready, problem);
}

std::optional<EventTrace> Service::eventTrace(int slot, int channel)
{
    int module = 0;
    {
        const std::lock_guard lock(mutex);
        if (current.state != State::running && current.state != State::stopping)
            throw WrongState("traces from events can only be shown during a run");
        module = moduleInSlot(slot, channel).number;
    }
    return traces.next(module, channel);
}

void Service::takeRunNow(const RunOptions &options)
{
    previousStatistics.clear();
    try {
        traces.start(crate->modules());
        RunObservers observers;
        observers.progress = [this](const RunProgress &progress) {
            {
                const std::lock_guard lock(mutex);
                const auto &old = current.progress;
                current.eventsPerSecond = double(progress.events - old.events) /
                                          (progress.seconds - old.seconds);
                current.progress = progress;
            }
            updateRates();
        };
        observers.start = [this](std::span<const char> header) { stream.startRun(header); };
        observers.events = [this](std::span<const uint32_t> events) {
            traces.look(events);
            stream.events(events);
        };
        auto result = takeRun(*crate, settings(), options, stopRequested, observers);
        stream.endRun();
        const std::lock_guard lock(mutex);
        current.progress = {result.seconds, result.events, result.bytes};
        current.eventsPerSecond = result.seconds > 0 ? double(result.events) / result.seconds : 0;
        current.rates = averageRates(result.statistics);
        current.flow.clear();
        for (const auto &module : result.statistics)
            current.flow.push_back(dataFlow(module, 0, result.seconds));
        current.error = result.error;
        current.lastRun = std::move(result);
        current.state = State::ready;
    } catch (const std::exception &error) {
        stream.endRun();
        finish(State::ready, error.what()); // the run could not be started
    }
}

void Service::updateRates()
{
    std::vector<ModuleStatistics> now;
    const auto time = std::chrono::steady_clock::now();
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
        const std::chrono::duration<double> passed = time - previousTime;
        std::vector<DataFlow> flow;
        for (size_t m = 0; m < now.size(); ++m)
            flow.push_back(
                dataFlow(now[m], previousStatistics[m].bytesFromModule, passed.count()));
        const std::lock_guard lock(mutex);
        current.rates = std::move(rates);
        current.flow = std::move(flow);
    }
    previousStatistics = std::move(now);
    previousTime = time;
}

} // namespace ocldaq
