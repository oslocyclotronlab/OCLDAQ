// Writes data files from a separate thread, so that a slow disk does not stop
// us from emptying the modules.
#pragma once

#include "format/run_file.h"

#include <condition_variable>
#include <deque>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>

namespace ocldaq {

class FileThread {
public:
    static constexpr size_t maximumWaitingWords = size_t(256) << 18; // 256 MiB

    explicit FileThread(RunFileWriter &writer);
    ~FileThread();
    FileThread(const FileThread &) = delete;
    FileThread &operator=(const FileThread &) = delete;

    // Queues whole events for writing. If the disk is so far behind that the
    // queue is full, this waits. Throws if writing has failed.
    void write(std::vector<uint32_t> events);

    // Waits until everything has been written. Throws if writing has failed.
    void finish();

private:
    void run();

    RunFileWriter &writer;
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<std::vector<uint32_t>> queue;
    size_t waitingWords = 0;
    bool finishing = false;
    std::exception_ptr error;
    std::thread thread; // last, so that everything it uses exists when it starts
};

} // namespace ocldaq
