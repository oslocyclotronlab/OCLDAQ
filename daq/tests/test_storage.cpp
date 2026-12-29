#include "format/checksum.h"
#include "hardware/simulated_crate.h"
#include "helpers.h"
#include "readout/http_api.h"
#include "readout/run_folders.h"
#include "readout/service.h"
#include "storage/copier.h"
#include "storage/storage_api.h"

#include <doctest.h>
#include <httplib.h>
#include <nlohmann/json.hpp>

#include <fstream>
#include <thread>

using namespace ocldaq;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

bool waitFor(const std::function<bool()> &condition)
{
    for (int i = 0; i < 2000; ++i) {
        if (condition())
            return true;
        std::this_thread::sleep_for(10ms);
    }
    return false;
}

std::string content(const fs::path &path)
{
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

void write(const fs::path &path, const std::string &text)
{
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

std::string address(const HttpApi &api) { return "http://127.0.0.1:" + std::to_string(api.port()); }

bool complete(const Copier &copier, const std::string &name)
{
    for (const auto &run : copier.status().runs)
        if (run.name == name)
            return run.complete;
    return false;
}

std::string problem(const Copier &copier, const std::string &name)
{
    for (const auto &run : copier.status().runs)
        if (run.name == name)
            return run.error;
    return "";
}

// Every file that the readout has, and the checksums.
void checkCopy(const fs::path &from, const fs::path &to, const std::string &run)
{
    std::istringstream sums(content(to / run / (run + ".sha256")));
    std::map<std::string, std::string> found;
    for (std::string sum, name; sums >> sum >> name;)
        found[name] = sum;
    size_t files = 0;
    for (const auto &file : fs::directory_iterator(from / run)) {
        const auto name = file.path().filename().string();
        CAPTURE(name);
        const auto original = content(file.path());
        CHECK(original == content(to / run / name));
        CHECK(found[name] == sha256(original));
        ++files;
    }
    CHECK(files >= 2);
    CHECK(found.size() == files);
}

// A readout with a crate, that can be stopped and started again.
struct Readout {
    explicit Readout(const fs::path &directory, int port = 0)
        : service(std::make_unique<SimulatedCrate>(
                      SimulatedCrate::Options{.eventsPerSecond = 50000}),
                  directory),
          api(service, "127.0.0.1", port)
    {
        service.boot({});
        REQUIRE(waitFor([this] { return service.status().state == State::ready; }));
    }
    void takeRun(const std::string &name)
    {
        service.startRun(name, "", 200ms);
        REQUIRE(waitFor([this] { return service.status().state == State::ready; }));
        REQUIRE(service.status().error == "");
    }
    Service service;
    HttpApi api;
};

} // namespace

TEST_SUITE_BEGIN("storage");

TEST_CASE("checksums are the same as from other programs")
{
    CHECK(sha256(std::string()) ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha256(std::string("abc")) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(sha256(std::string("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")) ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    const std::string million(1000000, 'a');
    CHECK(sha256(million) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    for (const size_t size : {1u, 55u, 56u, 63u, 64u, 65u, 119u, 120u, 1000u}) {
        Sha256 pieces; // any division gives the same
        for (size_t at = 0; at < 5000; at += size)
            pieces.add(std::span(million).subspan(at, std::min(size, 5000 - at)));
        CHECK(pieces.hex() == sha256(std::span(million).first(5000)));
    }
    CHECK(crc32(std::string()) == 0);
    CHECK(crc32(std::string("123456789")) == 0xcbf43926);
    CHECK(crc32(std::string("The quick brown fox jumps over the lazy dog")) == 0x414fa339);
}

TEST_CASE("only files of runs can be read")
{
    CHECK(isRunFile("a", "a.yml"));
    CHECK(isRunFile("a", "a.data"));
    CHECK(isRunFile("a", "a-big-000.data"));
    CHECK(isRunFile("a", "a-big-1000.data"));
    for (const char *file : {"", "a", "b.data", "a-big-.data", "a-big-00.data", "a-big-0x0.data",
                             "a/../a.data", "a.yml.tmp", "a.sha256"})
        CHECK_FALSE(isRunFile("a", file));
    CHECK_FALSE(isRunFile("..", "...yml"));
    CHECK_FALSE(isRunFile("../b", "../b.yml"));
    CHECK_FALSE(isRunFile("", ".yml"));

    const TemporaryDirectory directory;
    write(directory.path / "secret.yml", "x");
    const Readout readout(directory.path);
    httplib::Client client(address(readout.api));
    for (const char *query : {"run=..&file=...yml&from=0&bytes=9", "run=a&file=a.yml&from=0&bytes=9",
                              "run=a&file=a.yml&from=-1&bytes=9", "run=a&file=a.yml"})
        CHECK(client.Get(std::string("/api/file?") + query)->status == 400);
}

TEST_CASE("a run is copied while it is recorded")
{
    const TemporaryDirectory from, to;
    Readout readout(from.path);
    const Copier copier(to.path, address(readout.api));
    const StorageApi api(copier, "127.0.0.1", 0);

    readout.service.startRun("one", "", {});
    REQUIRE(waitFor([&] {
        std::error_code missing;
        const auto size = fs::file_size(to.path / "one" / "one.data", missing);
        return !missing && size > 1000000;
    }));
    CHECK(readout.service.status().state == State::running);
    CHECK(content(to.path / "one" / "one.yml").find("state: running") != std::string::npos);
    CHECK_FALSE(complete(copier, "one"));
    CHECK_FALSE(fs::exists(to.path / "one" / "one.sha256"));
    readout.service.stopRun();
    REQUIRE(waitFor([&] { return complete(copier, "one"); }));
    checkCopy(from.path, to.path, "one");
    CHECK(content(to.path / "one" / "one.yml").find("state: finished") != std::string::npos);

    const auto status = nlohmann::json::parse(
        httplib::Client("127.0.0.1", api.port()).Get("/api/status")->body);
    CHECK(status["connected"] == true);
    CHECK(status["disk_free_bytes"] > 0);
    CHECK(status["runs"][0]["complete"] == true);
    CHECK(status["runs"][0]["copied"] == fs::file_size(from.path / "one" / "one.data"));

    CHECK_THROWS_WITH(Copier(to.path, "http://127.0.0.1:1"),
                      ("another ocldaq-storage uses " + to.path.string()).c_str());
}

TEST_CASE("the copy continues after a problem")
{
    const TemporaryDirectory from, to;
    auto readout = std::make_unique<Readout>(from.path);
    const int port = readout->api.port();
    const std::string where = address(readout->api);
    readout->takeRun("one");
    // A file that needs several parts, and more than one file.
    std::string large(3 * maximumPartBytes + 1234, '\0');
    for (size_t i = 0; i < large.size(); ++i)
        large[i] = char(i * 2654435761u >> 24);
    write(from.path / "large" / "large.data", large);
    write(from.path / "large" / "large-big-000.data", large.substr(5000));
    write(from.path / "large" / "large-big-001.data", "end");
    write(from.path / "large" / "large.yml", "run: {}");

    // It was stopped in the middle of a part, and the computer lost its power:
    // the last part is not what was written.
    std::string half = large.substr(0, 2 * maximumPartBytes + 777);
    half.replace(half.size() - 5000, 5000, 5000, '\0');
    write(to.path / "large" / "large.data", half);
    write(to.path / "large" / "large.yml.tmp", "a very long text that was not finished");
    {
        const Copier copier(to.path, where);
        REQUIRE(waitFor([&] { return complete(copier, "large") && complete(copier, "one"); }));
        checkCopy(from.path, to.path, "one");
        checkCopy(from.path, to.path, "large");

        // The readout is away for some time.
        readout.reset();
        REQUIRE(waitFor([&] { return !copier.status().connected; }));
        CHECK(copier.status().error == "no contact with the readout");
        readout = std::make_unique<Readout>(from.path, port);
        readout->takeRun("two");
        REQUIRE(waitFor([&] { return complete(copier, "two"); }));
        checkCopy(from.path, to.path, "two");
        CHECK(copier.status().error == "");
    }

    // Started again: nothing is written that is already complete.
    const auto time = fs::last_write_time(to.path / "large" / "large.data");
    const auto sums = fs::last_write_time(to.path / "large" / "large.sha256");
    readout->takeRun("three");
    const Copier copier(to.path, where);
    REQUIRE(waitFor([&] { return complete(copier, "three") && complete(copier, "large"); }));
    CHECK(fs::last_write_time(to.path / "large" / "large.data") == time);
    CHECK(fs::last_write_time(to.path / "large" / "large.sha256") == sums);
}

TEST_CASE("another run with the same name is never overwritten")
{
    const TemporaryDirectory from, to, elsewhere;
    Readout(elsewhere.path).takeRun("same");
    fs::copy(elsewhere.path / "same", to.path / "same");
    write(to.path / "longer" / "longer.data", "this is longer");
    write(from.path / "longer" / "longer.data", "this is");
    write(from.path / "longer" / "longer.yml", "run: {}");
    Readout readout(from.path);
    readout.takeRun("same");
    readout.takeRun("other");
    const Copier copier(to.path, address(readout.api));
    REQUIRE(waitFor([&] { return complete(copier, "other"); })); // that one goes well
    CHECK(problem(copier, "same") == "there is another run with this name in the storage");
    CHECK(problem(copier, "longer") == "the storage has more of longer.data than the readout");
    for (const char *file : {"same.data", "same.yml"})
        CHECK(content(to.path / "same" / file) == content(elsewhere.path / "same" / file));
    CHECK(content(to.path / "longer" / "longer.data") == "this is longer");
    CHECK_FALSE(fs::exists(to.path / "same" / "same.sha256"));
}

TEST_CASE("the folder of the readout is refused")
{
    const TemporaryDirectory directory;
    Readout readout(directory.path);
    readout.takeRun("one");
    const auto before = content(directory.path / "one" / "one.data");
    const Copier copier(directory.path, address(readout.api));
    REQUIRE(waitFor([&] { return !copier.status().error.empty(); }));
    CHECK(copier.status().error.find("the same folder") != std::string::npos);
    CHECK(content(directory.path / "one" / "one.data") == before);
    CHECK_FALSE(fs::exists(directory.path / "one" / "one.sha256"));
}

TEST_CASE("a disk that cannot be written gives an error, and is tried again")
{
    const TemporaryDirectory from, to;
    Readout readout(from.path);
    readout.takeRun("one");
    write(to.path / "one", "a file where the folder should be");
    const Copier copier(to.path, address(readout.api));
    REQUIRE(waitFor([&] { return !copier.status().error.empty(); }));
    CHECK(copier.status().connected);
    CHECK(copier.status().runs.size() == 1); // so that others can see what is missing
    fs::remove(to.path / "one");
    REQUIRE(waitFor([&] { return complete(copier, "one"); }));
    checkCopy(from.path, to.path, "one");
}

TEST_SUITE_END();
