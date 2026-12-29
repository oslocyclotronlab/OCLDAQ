// ocldaq-storage: copies the runs from the computer with the modules to this one.

#include "storage/copier.h"
#include "storage/storage_api.h"
#include "tools/command_line.h"

#include <iostream>
#include <stdexcept>
#include <string>

namespace {

constexpr const char *usage = R"(Usage: ocldaq-storage --output DIRECTORY [options]

Copies all runs that the readout has on its disk, also while they are recorded.
Nothing is deleted on any of the computers.

  --output DIRECTORY   where to put the runs. Not the folder of the readout
  --readout ADDRESS    address of ocldaq-readout (default: http://127.0.0.1:32020)
  --listen HOST:PORT   where the web interface can ask how it goes (default:
                       127.0.0.1:32023)
  --help               show this text
)";

int run(int argc, char **argv)
{
    std::string output, readout = "http://127.0.0.1:32020", listen = "127.0.0.1:32023";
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
        } else if (option == "--output") {
            output = value();
        } else if (option == "--readout") {
            readout = value();
        } else if (option == "--listen") {
            listen = value();
        } else {
            throw std::invalid_argument("unknown option " + option + " (see --help)");
        }
    }
    if (output.empty())
        throw std::invalid_argument("--output is missing (see --help)");
    const auto [host, port] = ocldaq::parseListenAddress(listen);

    const ocldaq::StopSignal stopSignal;
    const ocldaq::Copier copier(output, readout);
    const ocldaq::StorageApi api(copier, host, port);
    std::cout << "Copying runs from " << readout << " to " << output << " (Ctrl-C to quit)"
              << std::endl;
    stopSignal.wait();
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
