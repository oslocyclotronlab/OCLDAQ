// Gives the events of a run to other programs while they are saved, e.g. to
// ocldaq-online. See http_api.h for how to connect.
//
// A listener that is too slow loses data, but the run never waits for it.
//
// The stream is a series of blocks, for all runs until the connection is
// closed. All numbers are little-endian:
//
//   byte  size  content
//      0     4  kind of block, see BlockKind
//      4     4  number of 32-bit words after these 16 bytes
//      8     8  position: how many words of events came before this block in the
//               run, also those that the listener did not get
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

namespace ocldaq {

enum class BlockKind : uint32_t {
    nothing = 0,  // sent when there is nothing else, to show that the connection works
    runStart = 1, // the words are the header of a data file, see run_file.h
    events = 2,   // whole events in time order, as in a data file
    runEnd = 3,
};

struct BlockHeader {
    BlockKind kind = BlockKind::nothing;
    uint32_t words = 0;
    uint64_t position = 0;
};
static_assert(sizeof(BlockHeader) == 16);

class EventStream {
public:
    static constexpr size_t maximumListeners = 4;

    // A listener can be this many words behind before it loses data.
    explicit EventStream(size_t maximumWaiting = 16u << 20) : maximumWaiting(maximumWaiting) {}

    // These three are called by the run. They never wait for a listener.
    void startRun(std::span<const char> fileHeader);
    void events(std::span<const uint32_t> words);
    void endRun(); // does nothing if no run was started

    struct Block {
        BlockHeader header;
        std::shared_ptr<const std::vector<uint32_t>> words;
    };
    class Listener {
    public:
        // Waits until there is something. Gives a block of the kind `nothing`
        // after `timeout`, and nothing at all when the stream is closed.
        std::vector<Block> next(std::chrono::milliseconds timeout);

    private:
        friend class EventStream;
        explicit Listener(EventStream &stream) : stream(stream) {}
        EventStream &stream;
        std::deque<Block> waiting;
        size_t waitingWords = 0;
    };
    // Starts with the run in progress, if there is one. The listener must not be
    // used after the stream is destroyed. Throws std::runtime_error if there are
    // too many.
    std::shared_ptr<Listener> listen();

    void close(); // ends all listeners, and refuses new ones

private:
    void send(const Block &block); // the mutex must be locked

    const size_t maximumWaiting;
    std::mutex mutex;
    std::condition_variable wakeUp;
    std::vector<std::weak_ptr<Listener>> listeners;
    std::shared_ptr<const std::vector<uint32_t>> runHeader; // empty if there is no run
    uint64_t position = 0;
    bool closed = false;
};

} // namespace ocldaq
