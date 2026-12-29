// ocldaq-online: sorts the events with XIA2tree while they are recorded, and
// gives the histograms to the web interface (ocldaq-control).

#include "online/follower.h"
#include "online/online_api.h"

#include <magic_enum.hpp>

#include <csignal>
#include <filesystem>
#include <iostream>
#include <stdexcept>

namespace {

constexpr const char *usage = R"(Usage: ocldaq-online --calibration FILE [options]

  --calibration FILE       YAML file with the detectors and their calibration, the
                           same as for XIA2tree. It is read again for every run
  --readout ADDRESS        address of ocldaq-readout (default: http://127.0.0.1:32020)
  --listen HOST:PORT       where the web interface can connect (default:
                           127.0.0.1:32022). There is no login, so only use another
                           address on a network you trust.

These are the same as in XIA2tree:
  --trigger TYPE           detector type that starts an event (default: eDet)
  --sort-type TYPE         coincidence (default), gap or time
  --coincidence-time NS    default: 1500
  --split-time NS          default: 1500
  --range FILE             range of the particles, from zrange
  --user-sort FILE         library with your own sort

  --help                   show this text
)";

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

template <typename Choice> Choice oneOf(const std::string &option, const std::string &text)
{
    if (const auto value = magic_enum::enum_cast<Choice>(text))
        return *value;
    std::string names;
    for (const auto name : magic_enum::enum_names<Choice>())
        names += " " + std::string(name);
    throw std::invalid_argument(option + " must be one of:" + names);
}

int run(int argc, char **argv)
{
    ocldaq::SortOptions options;
    std::string readout = "http://127.0.0.1:32020", listen = "127.0.0.1:32022";
    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];
        const auto value = [&]() -> std::string {
            if (++i >= argc)
                throw std::invalid_argument(option + " needs a value");
            return argv[i];
        };
        if (option == "--help") {
            std::cout << usage;
            return 0;
        } else if (option == "--calibration") {
            options.calibration = value();
        } else if (option == "--readout") {
            readout = value();
        } else if (option == "--listen") {
            listen = value();
        } else if (option == "--trigger") {
            options.trigger = oneOf<DetectorType>(option, value());
        } else if (option == "--sort-type") {
            options.sortType = oneOf<CLI::sort_type>(option, value());
        } else if (option == "--coincidence-time") {
            options.coincidenceTime = positiveNumber(option, value());
        } else if (option == "--split-time") {
            options.splitTime = positiveNumber(option, value());
        } else if (option == "--range") {
            options.range = value();
        } else if (option == "--user-sort") {
            options.userSort = value();
        } else {
            throw std::invalid_argument("unknown option " + option + " (see --help)");
        }
    }
    if (options.calibration.empty())
        throw std::invalid_argument("--calibration is missing (see --help)");
    for (const auto &file : {options.calibration, options.range, options.userSort})
        if (!file.empty() && !std::filesystem::exists(file))
            throw std::invalid_argument("there is no file " + file);
    // Tells now if something is wrong with the files, and not when a run starts.
    ocldaq::LiveSort(options, {});

    const auto colon = listen.rfind(':');
    if (colon == std::string::npos)
        throw std::invalid_argument("--listen needs HOST:PORT");

    // Blocked here, and so in all threads that are started below: only sigwait
    // gets them.
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);

    ocldaq::Follower follower(options, readout);
    const ocldaq::OnlineApi api(follower, listen.substr(0, colon),
                                int(positiveNumber("--listen", listen.substr(colon + 1))));
    std::cout << "Ready for the web interface on " << listen << " (Ctrl-C to quit)" << std::endl;
    int received = 0;
    sigwait(&signals, &received);
    std::cout << "Stopping" << std::endl;
    return 0;
}

} // namespace

int main(int argc, char **argv)
{
    try {
        return run(argc, argv);
    } catch (const std::exception &error) {
        std::cerr << "Error: " << error.what() << std::endl;
        return 1;
    }
}
