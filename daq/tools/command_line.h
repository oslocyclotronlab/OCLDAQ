// Used by the programs that run until Ctrl-C.
#pragma once

#include <csignal>
#include <stdexcept>
#include <string>

namespace ocldaq {

inline double positiveNumber(const std::string &option, const std::string &text)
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

struct ListenAddress {
    std::string host;
    int port;
};

inline ListenAddress parseListenAddress(const std::string &text)
{
    const auto colon = text.rfind(':');
    if (colon == std::string::npos)
        throw std::invalid_argument("--listen needs HOST:PORT");
    return {text.substr(0, colon), int(positiveNumber("--listen", text.substr(colon + 1)))};
}

// Create this before any thread is started: the signals are then blocked in all
// of them, and only wait() gets them.
class StopSignal {
public:
    StopSignal()
    {
        sigemptyset(&signals);
        sigaddset(&signals, SIGINT);
        sigaddset(&signals, SIGTERM);
        pthread_sigmask(SIG_BLOCK, &signals, nullptr);
    }
    void wait() const
    {
        int received = 0;
        sigwait(&signals, &received);
    }

private:
    sigset_t signals;
};

} // namespace ocldaq
