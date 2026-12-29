#include "online/follower.h"

#include <httplib.h>

#include <algorithm>
#include <cstring>
#include <iostream>
#include <sstream>

namespace ocldaq {

using namespace std::chrono_literals;

Follower::Follower(SortOptions options_, std::string readout_)
    : options(std::move(options_)), readout(std::move(readout_)),
      client(std::make_unique<httplib::Client>(readout)), thread([this] { work(); })
{
}

Follower::~Follower()
{
    {
        const std::lock_guard lock(mutex);
        quit = true;
        client->stop();
        wakeUp.notify_all();
    }
    thread.join();
}

void Follower::work()
{
    client->set_connection_timeout(2s);
    client->set_read_timeout(5s); // the readout sends something every second
    std::unique_lock lock(mutex);
    while (!quit) {
        lock.unlock();
        unread.clear();
        header.reset();
        client->Get(
            "/api/stream",
            [this](const httplib::Response &response) {
                const std::lock_guard lock(mutex);
                current.connected = response.status == 200;
                return current.connected && !quit;
            },
            [this](const char *data, size_t size) {
                receive(data, size);
                const std::lock_guard lock(mutex);
                return !quit;
            });
        lock.lock();
        current.connected = false;
        current.running = false; // we will hear about it if it still is
        const auto finished = live;
        lock.unlock();
        if (finished)
            finished->finish();
        lock.lock();
        wakeUp.wait_for(lock, 1s, [this] { return quit; });
    }
}

// The data comes in pieces of any size.
void Follower::receive(const char *data, size_t size)
{
    while (size > 0) {
        if (!header) {
            const size_t part = std::min(size, sizeof(BlockHeader) - unread.size());
            unread.append(data, part);
            data += part;
            size -= part;
            if (unread.size() < sizeof(BlockHeader))
                return;
            header.emplace();
            std::memcpy(&*header, unread.data(), sizeof(BlockHeader));
            unread.clear();
            words.resize(header->words);
            wordBytes = 0;
        }
        const size_t wanted = words.size() * sizeof(uint32_t);
        const size_t part = std::min(size, wanted - wordBytes);
        if (part > 0)
            std::memcpy(reinterpret_cast<char *>(words.data()) + wordBytes, data, part);
        data += part;
        size -= part;
        wordBytes += part;
        if (wordBytes == wanted) {
            take(*header, words);
            header.reset();
        }
    }
}

void Follower::take(const BlockHeader &block, std::span<const uint32_t> content)
{
    if (block.kind == BlockKind::runStart) {
        std::istringstream bytes(
            std::string(reinterpret_cast<const char *>(content.data()), content.size_bytes()));
        run = readHeader(bytes);
        {
            const std::lock_guard lock(mutex);
            again = false;
        }
        newSort(block.position);
        return;
    }
    bool restart = false;
    std::shared_ptr<LiveSort> sort;
    {
        const std::lock_guard lock(mutex);
        std::swap(restart, again);
        restart = restart && current.running;
    }
    if (restart)
        newSort(block.position);
    {
        const std::lock_guard lock(mutex);
        if (!current.running)
            return;
        sort = live;
        // The position in an empty block can be ahead of the events on their way.
        if (block.kind != BlockKind::nothing) {
            current.lostBytes += (block.position - expected) * sizeof(uint32_t);
            expected = block.position + content.size();
            current.dataBytes = expected * sizeof(uint32_t);
        }
        if (block.kind == BlockKind::runEnd)
            current.running = false;
    }
    if (!sort)
        return;
    if (block.kind == BlockKind::events)
        sort->add(content);
    if (block.kind == BlockKind::runEnd)
        sort->finish();
}

void Follower::newSort(uint64_t position)
{
    std::shared_ptr<LiveSort> old;
    {
        const std::lock_guard lock(mutex);
        current = {.connected = true, .runName = run.runName, .running = true};
        current.dataBytes = current.missedBytes = position * sizeof(uint32_t);
        old = std::move(live);
        live.reset();
    }
    expected = position;
    old.reset(); // give back the memory first
    std::shared_ptr<LiveSort> sort;
    std::string error;
    try {
        sort = std::make_shared<LiveSort>(options, run);
    } catch (const std::exception &e) {
        error = e.what();
        std::cerr << "No histograms for " << run.runName << ": " << error << std::endl;
    }
    const std::lock_guard lock(mutex);
    live = std::move(sort);
    current.error = error;
}

FollowerStatus Follower::status() const
{
    const std::lock_guard lock(mutex);
    FollowerStatus status = current;
    if (live) {
        status.hits = live->hits();
        status.ignoredHits = live->ignoredHits();
        status.warnings = live->warnings();
    }
    return status;
}

std::shared_ptr<LiveSort> Follower::sort() const
{
    const std::lock_guard lock(mutex);
    return live;
}

void Follower::startAgain()
{
    const std::lock_guard lock(mutex);
    if (!current.running)
        throw std::invalid_argument("the histograms can only be emptied during a run");
    again = true; // done by the thread when the next block arrives
}

} // namespace ocldaq
