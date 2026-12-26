#include "readout/file_thread.h"

namespace ocldaq {

FileThread::FileThread(RunFileWriter &writer_) : writer(writer_), thread([this] { run(); }) {}

FileThread::~FileThread()
{
    try {
        finish();
    } catch (...) {
        // Whoever cares about the error has called finish() already.
    }
}

void FileThread::write(std::vector<uint32_t> events)
{
    if (events.empty())
        return;
    std::unique_lock lock(mutex);
    changed.wait(lock, [this] { return error || waitingWords < maximumWaitingWords; });
    if (error)
        std::rethrow_exception(error);
    waitingWords += events.size();
    queue.push_back(std::move(events));
    changed.notify_all();
}

void FileThread::finish()
{
    {
        std::lock_guard lock(mutex);
        finishing = true;
        changed.notify_all();
    }
    if (thread.joinable())
        thread.join();
    if (error)
        std::rethrow_exception(error);
}

void FileThread::run()
{
    std::unique_lock lock(mutex);
    while (true) {
        changed.wait(lock, [this] { return finishing || !queue.empty(); });
        if (queue.empty())
            return;
        const auto events = std::move(queue.front());
        queue.pop_front();

        lock.unlock();
        std::exception_ptr problem;
        try {
            writer.write(events);
        } catch (...) {
            problem = std::current_exception();
        }
        lock.lock();

        waitingWords -= events.size();
        error = problem;
        changed.notify_all();
        if (error)
            return;
    }
}

} // namespace ocldaq
