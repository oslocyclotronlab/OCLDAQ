#include "format/list_mode.h"
#include "format/run_file.h"
#include "hardware/simulated_crate.h"
#include "helpers.h"

#include <doctest.h>

#include <cstring>
#include <fstream>
#include <sstream>

using namespace ocldaq;

TEST_SUITE_BEGIN("format");

TEST_CASE("addresses can be decoded again, for old and new modules")
{
    for (const int revision : {revisionB, revisionF, revisionH}) {
        const Address address{1, 13, hasWideChannelField(revision) ? 31u : 15u};
        CHECK(decodeAddress(encodeAddress(address, revision), revision) == address);
    }
    // Bit positions from XIA's decoder (list_mode.cpp).
    CHECK(encodeAddress({1, 2, 3}, revisionF) == 0x123);
    CHECK(encodeAddress({1, 2, 3}, revisionH) == ((1 << 10) | (2 << 6) | 3));
}

TEST_CASE("a file header can be read back")
{
    RunFileHeader header;
    header.startTimeNs = 1'798'286'400'123'456'789;
    header.fileNumber = 7;
    header.runName = "sirius-20261226-120000";
    header.modules = SimulatedCrate::defaultModules();

    const auto bytes = encodeHeader(header);
    CHECK(bytes.size() == 112 + 4 * 16);
    CHECK(std::string(bytes.data() + 16, 8) == "OCL-XIA\n");

    std::istringstream stream(std::string(bytes.begin(), bytes.end()) + "data");
    const auto copy = readHeader(stream);
    CHECK(copy.startTimeNs == header.startTimeNs);
    CHECK(copy.fileNumber == 7);
    CHECK(copy.runName == header.runName);
    REQUIRE(copy.modules.size() == 4);
    CHECK(copy.modules[3].revision == 17);
    CHECK(copy.modules[3].channels == 32);
    CHECK(copy.modules[3].crateId == 1);
    CHECK(copy.modules[1].adcMsps == 500);
    CHECK(copy.modules[1].firmware == header.modules[1].firmware);
    CHECK(copy.modules[1].serial == header.modules[1].serial);
    std::string rest;
    stream >> rest;
    CHECK(rest == "data");
}

TEST_CASE("the file header looks like an event without a detector")
{
    // XIA2tree steps through a file by event length, without any checks, so
    // this must hold for every number of modules.
    std::vector<ModuleInfo> modules;
    for (int count = 0; count <= 13; ++count) {
        const auto bytes = encodeHeader({1, 0, "run", modules});
        uint32_t words[4];
        std::memcpy(words, bytes.data(), sizeof(words));
        CHECK(isPlausibleHeader(words));
        CHECK(eventWords(words[0]) * 4 == bytes.size());
        CHECK(decodeAddress(words[0], revisionF) == Address{0, 0, 0});
        CHECK(timestampTicks(words[1], words[2]) == 0);
        modules.push_back(SimulatedCrate::defaultModules()[0]);
    }
}

TEST_CASE("other files are refused")
{
    std::istringstream empty("");
    CHECK_THROWS(readHeader(empty));
    std::istringstream other(std::string(500, 'x'));
    CHECK_THROWS(readHeader(other));

    auto bytes = encodeHeader({0, 0, "run", SimulatedCrate::defaultModules()});
    std::istringstream cut(std::string(bytes.begin(), bytes.end() - 1));
    CHECK_THROWS(readHeader(cut));
    bytes[28] = 100; // more modules than there is room for
    std::istringstream damaged(std::string(bytes.begin(), bytes.end()));
    CHECK_THROWS(readHeader(damaged));
}

TEST_CASE("files are split between events (issue 25)")
{
    const TemporaryDirectory directory;
    const auto modules = SimulatedCrate::defaultModules();
    std::vector<uint32_t> events;
    for (uint64_t i = 0; i < 100; ++i) {
        const auto event = makeEvent(modules[0], 1, i, uint32_t(i % 7) * 2);
        events.insert(events.end(), event.begin(), event.end());
    }

    RunFileWriter writer(directory.path, {0, 0, "run", modules}, 600);
    writer.write(events);
    writer.close();

    CHECK(writer.files().size() > 3);
    CHECK(writer.files()[0].filename() == "run.data");
    CHECK(writer.files()[1].filename() == "run-big-000.data");
    std::vector<uint32_t> all;
    for (size_t i = 0; i < writer.files().size(); ++i) {
        CHECK(std::filesystem::file_size(writer.files()[i]) <= 600);
        std::ifstream file(writer.files()[i], std::ios::binary);
        CHECK(readHeader(file).fileNumber == i);
        std::vector<uint32_t> part;
        uint32_t word;
        while (file.read(reinterpret_cast<char *>(&word), 4))
            part.push_back(word);
        CHECK_NOTHROW(findEvents(part, modules)); // whole events only
        all.insert(all.end(), part.begin(), part.end());
    }
    CHECK(all == events);
}

TEST_CASE("existing data is never overwritten")
{
    const TemporaryDirectory directory;
    { RunFileWriter first(directory.path, {0, 0, "run", {}}); }
    CHECK_THROWS(RunFileWriter(directory.path, {0, 0, "run", {}}));
}

TEST_SUITE_END();
