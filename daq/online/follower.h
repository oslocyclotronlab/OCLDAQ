// Follows the runs of ocldaq-readout: gets the events (see
// readout/event_stream.h) and gives them to a new sort for every run.
#pragma once

#include "online/live_sort.h"
#include "readout/event_stream.h"

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace httplib {
class Client;
}

namespace ocldaq {

struct FollowerStatus {
    bool connected = false;
    std::string error; // why there is no sort for this run
    std::string runName; // the run in progress, or the last one
    bool running = false;
    uint64_t hits = 0;
    uint64_t ignoredHits = 0;
    // In bytes. What came before we connected or started again is not sorted, and
    // `lost` is what the readout skipped because the sort was too slow.
    uint64_t dataBytes = 0;
    uint64_t missedBytes = 0;
    uint64_t lostBytes = 0;
    std::vector<std::string> warnings;
};

class Follower {
public:
    // `readout` is an address like http://127.0.0.1:32020
    Follower(SortOptions options, std::string readout);
    ~Follower();

    FollowerStatus status() const;
    // The histograms of this run or the last one. Empty if there are none.
    const SortOptions &sortOptions() const { return options; }
    std::shared_ptr<LiveSort> sort() const;
    // Empties the histograms and reads the calibration file again. Throws
    // std::invalid_argument if there is no run.
    void startAgain();

private:
    void work();
    void receive(const char *data, size_t size);
    void take(const BlockHeader &header, std::span<const uint32_t> words);
    void newSort(uint64_t position);

    const SortOptions options;
    const std::string readout;

    // Only used by the thread.
    std::string unread; // the start of a block
    std::vector<uint32_t> words;
    size_t wordBytes = 0; // how much of `words` has arrived
    std::optional<BlockHeader> header;
    RunFileHeader run;
    uint64_t expected = 0; // position of the next block if nothing is lost

    mutable std::mutex mutex; // protects everything down to `client`
    FollowerStatus current;
    std::shared_ptr<LiveSort> live;
    bool again = false;
    bool quit = false;
    std::unique_ptr<httplib::Client> client;
    std::condition_variable wakeUp;
    std::thread thread; // last, so that everything else exists when it starts
};

} // namespace ocldaq
