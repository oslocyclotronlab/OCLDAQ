#include "readout/event_stream.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace ocldaq {

void EventStream::send(const Block &block)
{
    std::erase_if(listeners, [](const auto &listener) { return listener.expired(); });
    for (const auto &weak : listeners) {
        const auto listener = weak.lock();
        if (!listener)
            continue;
        // The start and end of a run are small, and must always arrive.
        if (block.header.kind == BlockKind::events &&
            listener->waitingWords + block.header.words > maximumWaiting)
            continue;
        listener->waiting.push_back(block);
        listener->waitingWords += block.header.words;
    }
    wakeUp.notify_all();
}

void EventStream::startRun(std::span<const char> fileHeader)
{
    std::vector<uint32_t> words(fileHeader.size() / sizeof(uint32_t));
    std::memcpy(words.data(), fileHeader.data(), words.size() * sizeof(uint32_t));
    const std::lock_guard lock(mutex);
    runHeader = std::make_shared<const std::vector<uint32_t>>(std::move(words));
    position = 0;
    send({{BlockKind::runStart, uint32_t(runHeader->size()), 0}, runHeader});
}

void EventStream::events(std::span<const uint32_t> words)
{
    if (words.empty())
        return;
    std::shared_ptr<const std::vector<uint32_t>> copy;
    {
        const std::lock_guard lock(mutex);
        if (std::all_of(listeners.begin(), listeners.end(),
                        [](const auto &listener) { return listener.expired(); })) {
            position += words.size();
            return;
        }
    }
    copy = std::make_shared<const std::vector<uint32_t>>(words.begin(), words.end());
    const std::lock_guard lock(mutex);
    send({{BlockKind::events, uint32_t(words.size()), position}, copy});
    position += words.size();
}

void EventStream::endRun()
{
    const std::lock_guard lock(mutex);
    if (!runHeader)
        return;
    send({{BlockKind::runEnd, 0, position}, nullptr});
    runHeader.reset();
}

std::shared_ptr<EventStream::Listener> EventStream::listen()
{
    const std::lock_guard lock(mutex);
    std::erase_if(listeners, [](const auto &listener) { return listener.expired(); });
    if (closed)
        throw std::runtime_error("the readout is stopping");
    if (listeners.size() >= maximumListeners)
        throw std::runtime_error("too many programs listen to the events already");
    const std::shared_ptr<Listener> listener(new Listener(*this));
    if (runHeader)
        listener->waiting.push_back(
            {{BlockKind::runStart, uint32_t(runHeader->size()), position}, runHeader});
    listeners.push_back(listener);
    return listener;
}

void EventStream::close()
{
    const std::lock_guard lock(mutex);
    closed = true;
    wakeUp.notify_all();
}

std::vector<EventStream::Block> EventStream::Listener::next(std::chrono::milliseconds timeout)
{
    std::unique_lock lock(stream.mutex);
    stream.wakeUp.wait_for(lock, timeout, [this] { return stream.closed || !waiting.empty(); });
    if (waiting.empty())
        return stream.closed ? std::vector<Block>{}
                             : std::vector<Block>{{{BlockKind::nothing, 0, stream.position}, nullptr}};
    std::vector<Block> blocks(waiting.begin(), waiting.end());
    waiting.clear();
    waitingWords = 0;
    return blocks;
}

} // namespace ocldaq
