// ocldaq-readout: boots a crate and takes runs, either one run from the command
// line or, with --listen, what the web interface (ocldaq-control) asks for.

#include "config/settings.h"
#include "hardware/parameters.h"
#include "hardware/simulated_crate.h"
#include "readout/http_api.h"
#include "readout/run.h"
#include "readout/service.h"
#ifdef OCLDAQ_WITH_PIXIESDK
#include "hardware/pixie_crate.h"
#endif

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

namespace {

constexpr const char *usage = R"(Usage: ocldaq-readout [options]

  --settings FILE       YAML file with the crate settings
  --source SOURCE       pixie      the modules in this computer's crate (default)
                        offline    XIA's simulated modules; they give no events
                        generator  our event generator; needs no hardware
  --save-settings FILE  write the parameters in use to FILE, and take no run
  --output DIRECTORY    where to put the run (default: the current directory)
  --name NAME           run name (default: sirius-yyyymmdd-HHMMSS)
  --duration SECONDS    stop after this time (default: run until Ctrl-C)
  --rate RATE           events per second from the generator (default: 10000)
  --listen HOST:PORT    do not take a run now, but let the web interface decide.
                        Normally 127.0.0.1:32020. There is no login, so only use
                        another address on a network you trust.
  --help                show this text
)";

std::atomic<bool> stopRequested = false;

void requestStop(int) { stopRequested = true; }

struct Options {
    std::string settings;
    std::string source = "pixie";
    std::string saveSettings;
    std::string listen;
    double rate = 10000;
    ocldaq::RunOptions run;
};

double positiveNumber(const std::string &option, const std::string &text)
{
    size_t used = 0;
    double value = 0;
    try {
        value = std::stod(text, &used);
    } catch (const std::exception &) {
        used = 0;
    }
    if (used == 0 || used != text.size() || !(value > 0))
        throw std::invalid_argument(option + " needs a positive number, not '" + text + "'");
    return value;
}

Options parseOptions(int argc, char **argv)
{
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];
        const auto value = [&]() -> std::string {
            if (++i >= argc)
                throw std::invalid_argument(option + " needs a value");
            return argv[i];
        };
        if (option == "--help") {
            std::cout << usage;
            std::exit(0);
        } else if (option == "--settings") {
            options.settings = value();
        } else if (option == "--source") {
            options.source = value();
        } else if (option == "--save-settings") {
            options.saveSettings = value();
        } else if (option == "--output") {
            options.run.directory = value();
        } else if (option == "--name") {
            options.run.name = value();
        } else if (option == "--duration") {
            options.run.duration = std::chrono::duration<double>(positiveNumber(option, value()));
        } else if (option == "--listen") {
            options.listen = value();
        } else if (option == "--rate") {
            options.rate = positiveNumber(option, value());
        } else {
            throw std::invalid_argument("unknown option " + option + " (see --help)");
        }
    }
    if (options.run.name.empty())
        options.run.name = ocldaq::makeRunName("sirius");
    return options;
}

std::unique_ptr<ocldaq::Crate> makeCrate(const Options &options)
{
    if (options.source == "generator") {
        ocldaq::SimulatedCrate::Options generator;
        generator.eventsPerSecond = options.rate;
        return std::make_unique<ocldaq::SimulatedCrate>(generator);
    }
#ifdef OCLDAQ_WITH_PIXIESDK
    if (options.source == "pixie" || options.source == "offline")
        return std::make_unique<ocldaq::PixieCrate>(options.source == "offline");
#else
    if (options.source == "pixie" || options.source == "offline")
        throw std::invalid_argument("this program was built without the PixieSDK");
#endif
    throw std::invalid_argument("unknown source '" + options.source + "' (see --help)");
}

// Runs until Ctrl-C.
int serve(const Options &options, const ocldaq::CrateSettings &settings)
{
    const auto colon = options.listen.rfind(':');
    if (colon == std::string::npos)
        throw std::invalid_argument("--listen needs HOST:PORT");
    const auto host = options.listen.substr(0, colon);
    const int port = int(positiveNumber("--listen", options.listen.substr(colon + 1)));

    // Blocked here, and so in all threads that are started below: only sigwait
    // gets them.
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);

    ocldaq::Service service(makeCrate(options), options.run.directory);
    const ocldaq::HttpApi api(service, host, port);
    if (!options.settings.empty())
        service.boot(settings);
    std::cout << "Ready for the web interface on " << options.listen << " (Ctrl-C to quit)"
              << std::endl;
    int received = 0;
    sigwait(&signals, &received);
    std::cout << "Stopping" << std::endl;
    return 0;
}

int run(int argc, char **argv)
{
    const Options options = parseOptions(argc, argv);
    ocldaq::CrateSettings settings;
    if (!options.settings.empty())
        settings = ocldaq::loadCrateSettings(options.settings);

    if (!options.listen.empty())
        return serve(options, settings);

    const auto crate = makeCrate(options);
    std::cout << "Booting the modules..." << std::endl;
    crate->boot(settings);
    for (const auto &change : ocldaq::applyParameters(*crate, settings)) {
        std::cout << "Note: slot " << change.slot;
        if (change.channel >= 0)
            std::cout << " channel " << change.channel;
        std::cout << ": " << change.name << " is " << change.actual << ", not "
                  << change.requested << '\n';
    }
    for (const auto &module : crate->modules()) {
        std::cout << "Slot " << module.slot << ": Rev " << char('A' + module.revision - 10) << ", "
                  << module.adcMsps << " MSPS, " << module.adcBits << " bits, " << module.channels
                  << " channels, firmware " << module.firmware;
        const bool hasSettings =
            std::any_of(settings.modules.begin(), settings.modules.end(),
                        [&](const auto &wanted) { return wanted.slot == module.slot; });
        std::cout << (hasSettings ? "\n" : " (not in the settings: uses defaults)\n");
    }

    if (!options.saveSettings.empty()) {
        settings.modules = ocldaq::readParameters(*crate);
        ocldaq::saveCrateSettings(options.saveSettings, settings);
        std::cout << "Saved the settings to " << options.saveSettings << '\n';
        return 0;
    }

    std::signal(SIGINT, requestStop);
    std::signal(SIGTERM, requestStop);
    std::cout << "Run " << options.run.name << " (Ctrl-C to stop)" << std::endl;
    const auto result = ocldaq::takeRun(
        *crate, settings, options.run, stopRequested, {.progress = [](const ocldaq::RunProgress &progress) {
            std::printf("\r%8.0f s  %12llu events  %10.1f MB", progress.seconds,
                        static_cast<unsigned long long>(progress.events),
                        double(progress.bytes) / 1e6);
            std::fflush(stdout);
        }, .events = {}});

    std::cout << "\nStopped after " << result.seconds << " s: " << result.events << " events, "
              << double(result.bytes) / 1e6 << " MB in " << result.files.size() << " file(s)\n";
    if (result.lateEvents > 0)
        std::cout << "Warning: " << result.lateEvents << " events are not in time order\n";
    if (result.badWords > 0)
        std::cout << "Warning: skipped " << result.badWords << " words that were not valid data\n";
    for (size_t i = 0; i < result.statistics.size(); ++i) {
        const auto &statistics = result.statistics[i];
        if (statistics.fifoOverflows + statistics.fifoDropped + statistics.hardwareFifoOverflows)
            std::cout << "Warning: module " << i << " may have lost data (FIFO overflow)\n";
    }
    if (!result.error.empty()) {
        std::cerr << "Error: " << result.error << '\n';
        return 1;
    }
    return 0;
}

} // namespace

int main(int argc, char **argv)
{
    try {
        return run(argc, argv);
    } catch (const std::exception &error) {
        std::cerr << "Error: " << error.what() << '\n';
        return 1;
    }
}
