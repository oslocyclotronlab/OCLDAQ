// The HTTP interface of ocldaq-online. Used by the web interface (daq/control).
// All data is JSON; errors are {"error": "..."}.
//
//   GET  /api/status           which run is sorted, and how it goes
//   GET  /api/detectors        [{"crate", "slot", "channel", "type", "id"}], from the
//                              calibration file
//   GET  /api/histograms       a list of all histograms
//   GET  /api/histogram?id=ID  the counts. Optional: xfrom, xto, yfrom, yto (only a
//                              part), xbins, ybins (add up bins until there are at
//                              most this many), project=x or y (add up the other axis)
//   GET  /api/histograms.root  all histograms as a ROOT file
//   POST /api/start-again      {}: empties the histograms and reads the calibration
//                              file again
//
// There is no login: only let other computers reach it on a network you trust.
#pragma once

#include <memory>
#include <string>

namespace ocldaq {

class Follower;

class OnlineApi {
public:
    // Listens at once. Throws std::runtime_error if the address is in use.
    // Port 0 means any free port.
    OnlineApi(Follower &follower, const std::string &host, int port);
    ~OnlineApi();

    int port() const;

private:
    struct Implementation;
    std::unique_ptr<Implementation> implementation;
};

} // namespace ocldaq
