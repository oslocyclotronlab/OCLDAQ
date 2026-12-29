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
//   GET  /api/run.yml?name=NAME   the YAML file of one run: results and settings
//   GET  /api/files          the files of all runs, for ocldaq-storage: see run_folders.h
//   GET  /api/file?run=NAME&file=FILE&from=BYTE&bytes=N   a part of one file, at most
//                            8 MiB. X-Crc32 in the answer is the checksum of the part
//   GET  /api/stream         the events of all runs from now on, see event_stream.h
//   GET  /api/scope/adc?slot=2&channel=0        samples from the ADC, not during a run.
//                            Add &pulse=1 to wait up to 2 s for a pulse
//   GET  /api/scope/baselines?slot=2&channel=0  the same for baselines
//   GET  /api/scope/energy?slot=2&channel=0     newest energy histogram
//   GET  /api/scope/overview?slot=2&kind=adc    all channels, as small versions for
//                            small plots; kind is adc, baselines or energy
//   GET  /api/scope/event?slot=2&channel=0      newest trace in the data of the run.
//                            "samples" is empty if there is no new one: ask again
//   POST /api/scope/energy/start   {"slot"}: fills energy histograms in one module
//   POST /api/scope/energy/stop    {}
//   POST /api/scope/offsets        {"slot"}: the module adjusts its offsets
//   POST /api/scope/baseline-cut   {"slot", "channel"}: the module finds the cut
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
