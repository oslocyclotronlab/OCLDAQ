// The HTTP interface of the readout. Used by the web interface (daq/control),
// and easy to try with curl. All data is JSON; errors are {"error": "..."}.
//
//   GET  /api/status         state, modules, current run, rates
//   GET  /api/settings       all parameters, as read back from the modules
//   GET  /api/settings.yml   the same as a settings file, with firmware
//   POST /api/settings       {"version", "modules": [{"slot", "parameters", "channels"}]}
//                            or {"yaml": "text of a settings file"}
//   POST /api/boot           {"yaml": "text of a settings file"} (optional)
//   POST /api/run/start      {"name", "comment", "seconds"} (all optional)
//   POST /api/run/stop       {}
//   GET  /api/runs           the newest runs on the disk
//
// There is no login: only let other computers reach it on a network you trust.
#pragma once

#include <memory>
#include <string>

namespace ocldaq {

class Service;

class HttpApi {
public:
    // Listens at once. Throws std::runtime_error if the address is in use.
    // Port 0 means any free port.
    HttpApi(Service &service, const std::string &host, int port);
    ~HttpApi(); // waits for the requests in progress

    int port() const;

private:
    struct Implementation;
    std::unique_ptr<Implementation> implementation;
};

} // namespace ocldaq
