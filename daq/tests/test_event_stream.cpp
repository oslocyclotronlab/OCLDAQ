#include "format/run_file.h"
#include "hardware/simulated_crate.h"
#include "helpers.h"
#include "readout/event_stream.h"
#include "readout/run.h"

#include <doctest.h>

#include <cstring>
#include <fstream>

using namespace ocldaq;
using namespace std::chrono_literals;

namespace {

const std::vector<char> fileHeader(112);

std::vector<BlockKind> kinds(const std::vector<EventStream::Block> &blocks)
{
    std::vector<BlockKind> list;
    for (const auto &block : blocks)
        list.push_back(block.header.kind);
    return list;
}

} // namespace

TEST_SUITE_BEGIN("event_stream");

TEST_CASE("a listener gets everything in the file")
{
    const TemporaryDirectory directory;
    SimulatedCrate crate({.eventsPerSecond = 20000});
    EventStream stream;
    const auto listener = stream.listen();
    RunObservers observers;
    observers.start = [&](std::span<const char> header) { stream.startRun(header); };
    observers.events = [&](std::span<const uint32_t> events) { stream.events(events); };
    RunOptions options;
    options.name = "test";
    options.directory = directory.path;
    options.duration = 300ms;
    const auto result = takeRun(crate, {}, options, false, observers);
    stream.endRun();
    REQUIRE(result.error == "");
    REQUIRE(result.events > 1000);

    std::string received;
    uint64_t position = 0;
    for (const auto &block : listener->next(0ms)) {
        CHECK(block.header.position == position);
        if (block.header.kind == BlockKind::events)
            position += block.header.words;
        if (block.words)
            received.append(reinterpret_cast<const char *>(block.words->data()),
                            block.words->size() * sizeof(uint32_t));
    }
    std::ifstream file(result.files.at(0), std::ios::binary);
    const std::string saved(std::istreambuf_iterator<char>(file), {});
    CHECK(received.size() == saved.size());
    CHECK(received == saved);
}

TEST_CASE("a slow listener loses data, but not the start and end of a run")
{
    EventStream stream(10);
    const auto listener = stream.listen();
    const std::vector<uint32_t> events(4);
    stream.startRun({}); // no words
    for (int i = 0; i < 4; ++i)
        stream.events(events);
    stream.endRun();
    const auto blocks = listener->next(0ms);
    CHECK(kinds(blocks) == std::vector{BlockKind::runStart, BlockKind::events, BlockKind::events,
                                       BlockKind::runEnd});
    CHECK(blocks.back().header.position == 16); // so 8 words are missing
}

TEST_CASE("a listener can come and go during a run")
{
    EventStream stream;
    stream.endRun(); // no run, so nothing happens
    stream.startRun(fileHeader);
    stream.events(std::vector<uint32_t>(6));
    auto listener = stream.listen();
    auto blocks = listener->next(0ms);
    REQUIRE(kinds(blocks) == std::vector{BlockKind::runStart});
    CHECK(blocks[0].header.position == 6);
    CHECK(blocks[0].header.words == 28);
    CHECK(kinds(listener->next(1ms)) == std::vector{BlockKind::nothing});

    std::vector<std::shared_ptr<EventStream::Listener>> others;
    for (size_t i = 1; i < EventStream::maximumListeners; ++i)
        others.push_back(stream.listen());
    CHECK_THROWS_WITH(stream.listen(), doctest::Contains("too many"));
    others.clear();
    CHECK_NOTHROW(stream.listen());

    stream.close();
    CHECK(listener->next(10s).empty());
    CHECK_THROWS(stream.listen());
}

TEST_SUITE_END();
