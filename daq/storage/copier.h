// Copies the runs of the readout to a folder on this computer, also while they
// are recorded.
//
// The readout always writes to its own disk first, and does not depend on this
// program. If the network or this computer fails, the copy is behind for a while
// and continues where it stopped. Nothing is ever deleted, on either computer.
//
// A run is complete here when it has the file <run>.sha256, with the checksums of
// all its files. Check them with: sha256sum -c <run>.sha256
#pragma once

#include "format/checksum.h"
#include "readout/run_folders.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace httplib {
class Client;
}

namespace ocldaq {

struct CopyStatus {
    bool connected = false; // to the readout
    std::string error;      // why nothing can be copied, for example a full disk
    double bytesPerSecond = 0;
    struct Run {
        std::string name;
        uint64_t bytes = 0; // at the readout
        uint64_t copied = 0;
        bool complete = false;
        std::string error; // why this run cannot be copied
    };
    std::vector<Run> runs; // all that the readout has, the oldest first
};

class Copier {
public:
    // Throws if `directory` cannot be used, or another Copier uses it.
    // `readout` is an address like http://192.168.0.10:32020.
    Copier(std::filesystem::path directory_, std::string readout);
    ~Copier();
    Copier(const Copier &) = delete;
    Copier &operator=(const Copier &) = delete;

    CopyStatus status() const;
    const std::filesystem::path &directory() const { return folder; }

private:
    // What has been copied of a file, and is on our disk for sure.
    struct File {
        uint64_t bytes = 0;
        Sha256 sum;
    };
    struct Run {
        std::string modified; // of the YAML file that we have
        std::string yamlSum;
        std::map<std::string, File> files;
        bool complete = false;
        std::string error;
    };

    void work();
    // Returns true if there is more to copy at once.
    bool copyAll();
    void copyRun(const RunFolder &from, Run &run);
    void openRun(const RunFolder &from, Run &run);
    bool isComplete(const RunFolder &from, const std::string &yaml) const;
    void copyFile(const std::string &name, const RunFolder::DataFile &from, File &file);
    std::vector<RunFolder> listRuns();
    std::string getPart(const std::string &run, const std::string &file, uint64_t from,
                        uint64_t bytes);
    std::string getYaml(const std::string &run);
    void showProgress(const std::vector<RunFolder> &list);
    bool stopping() const;

    const std::filesystem::path folder;
    int lock = -1; // file descriptor

    // Only used by the thread.
    std::map<std::string, Run> runs;
    uint64_t copiedBytes = 0;
    std::chrono::steady_clock::time_point passEnd;

    mutable std::mutex mutex; // protects these
    CopyStatus current;
    bool quit = false;

    std::condition_variable wakeUp;
    std::unique_ptr<httplib::Client> client;
    std::thread thread; // last, so that everything else exists when it starts
};

} // namespace ocldaq
