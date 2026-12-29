// The HTTP interface of ocldaq-storage. Used by the web interface (daq/control).
//
//   GET /api/status   {"connected", "error", "directory", "disk_free_bytes",
//                      "bytes_per_second", "runs": [{"name", "bytes", "copied",
//                      "complete", "error"}]}
//
// It only gives information, so it does no harm if others can reach it.
#pragma once

#include <memory>
#include <string>

namespace ocldaq {

class Copier;

class StorageApi {
public:
    // Listens at once. Throws std::runtime_error if the address is in use.
    // Port 0 means any free port.
    StorageApi(const Copier &copier, const std::string &host, int port);
    ~StorageApi();

    int port() const;

private:
    struct Implementation;
    std::unique_ptr<Implementation> implementation;
};

} // namespace ocldaq
