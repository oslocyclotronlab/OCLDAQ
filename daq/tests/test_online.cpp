#include "hardware/simulated_crate.h"
#include "helpers.h"
#include "online/follower.h"
#include "online/histogram_view.h"
#include "online/online_api.h"
#include "readout/http_api.h"
#include "readout/service.h"

#include <doctest.h>
#include <httplib.h>
#include <nlohmann/json.hpp>

#include <fstream>
#include <numeric>

using namespace ocldaq;
using namespace std::chrono_literals;
using nlohmann::json;

namespace {

template <typename Condition> bool waitFor(Condition condition)
{
    for (int i = 0; i < 2000; ++i) {
        if (condition())
            return true;
        std::this_thread::sleep_for(5ms);
    }
    return false;
}

const SortOptions example{.calibration = EXAMPLE_CALIBRATION};

RunFileHeader headerFor(std::vector<ModuleInfo> modules)
{
    RunFileHeader header;
    header.runName = "test";
    header.modules = std::move(modules);
    return header;
}

int64_t sum(const HistogramView &view)
{
    return std::accumulate(view.counts.begin(), view.counts.end(), int64_t(0));
}

} // namespace

TEST_CASE("hits end up in the right place of the histograms")
{
    const auto modules = SimulatedCrate::defaultModules();
    LiveSort sort(example, headerFor(modules));
    REQUIRE(sort.warnings().size() == 1); // slot 5 is Rev H
    CHECK(sort.warnings()[0].find("Slot 5") == 0);

    std::vector<uint32_t> data;
    for (uint64_t i = 0; i < 10; ++i) { // energy 1000, in LaBr 3
        const auto event = makeEvent(modules[0], 3, 1000 + 1000 * i, 8);
        data.insert(data.end(), event.begin(), event.end());
    }
    const auto unknown = makeEvent(modules[3], 20, 20000);
    data.insert(data.end(), unknown.begin(), unknown.end());
    sort.add(data);
    sort.finish();
    CHECK(sort.hits() == 10);
    CHECK(sort.ignoredHits() == 1);

    ViewRequest request{.id = "singles/labr/energy_labr"};
    auto view = viewHistogram(sort, request);
    CHECK(view.twoDimensions);
    CHECK(view.info.entries == 10);
    CHECK(view.x.bins == 4096);
    CHECK(view.xTogether == 16);
    CHECK(view.counts.size() == 4096 * 16);
    CHECK(view.counts[3 * 4096 + 1000 / 16] == 10);
    CHECK(sum(view) == 10);

    request.project = 'x';
    request.yFrom = 3;
    request.yTo = 4;
    request.xFrom = 990;
    request.xTo = 1010;
    view = viewHistogram(sort, request);
    CHECK_FALSE(view.twoDimensions);
    CHECK(view.x.bins == 20);
    CHECK(view.x.from == 990);
    CHECK(view.x.to == 1010);
    CHECK(view.counts.at(10) == 10);
    request.yFrom = 4;
    request.yTo = 5;
    CHECK(sum(viewHistogram(sort, request)) == 0);

    view = viewHistogram(sort, {.id = "singles/labr/energy_labr", .project = 'y'});
    CHECK(view.x.title == "labr ID");
    CHECK(view.counts.size() == 16);
    CHECK(view.counts.at(3) == 10);

    CHECK_THROWS_WITH(viewHistogram(sort, {.id = "nothing"}), "there is no histogram nothing");
    const TemporaryDirectory directory;
    writeRootFile(sort, directory.path / "test.root");
    std::ifstream file(directory.path / "test.root", std::ios::binary);
    char magic[4] = {};
    file.read(magic, 4);
    CHECK(std::string(magic, 4) == "root");
}

TEST_CASE("a calibration file that does not fit is explained")
{
    auto modules = SimulatedCrate::defaultModules();
    modules.resize(2);
    modules[0].adcMsps = 100;
    modules[1].slot = 9;
    const LiveSort sort(example, headerFor(modules));
    REQUIRE(sort.warnings().size() == 2);
    CHECK(sort.warnings()[0] ==
          "Slot 2 has 100 MSPS, but the calibration file says 250. All its times are wrong.");
    CHECK(sort.warnings()[1] ==
          "Slot 9 is not sorted: it is not in the calibration file (crate 0).");

    const TemporaryDirectory directory;
    const auto path = (directory.path / "bad.yml").string();
    CHECK_THROWS_WITH((LiveSort({.calibration = path}, {})), doctest::Contains("cannot read"));
    std::ofstream(path) << "setup: {crates: [{crate: 0, slots: [{slot: 2, speed: 3}]}]}\n";
    CHECK_THROWS_WITH((LiveSort({.calibration = path}, {})), doctest::Contains("something wrong"));
}

TEST_CASE("the histograms follow the runs of the readout")
{
    const TemporaryDirectory directory;
    Service service(std::make_unique<SimulatedCrate>(SimulatedCrate::Options{.eventsPerSecond = 20000}),
                    directory.path);
    auto readout = std::make_unique<HttpApi>(service, "127.0.0.1", 0);
    const int readoutPort = readout->port();
    Follower follower(example, "http://127.0.0.1:" + std::to_string(readoutPort));
    const OnlineApi api(follower, "127.0.0.1", 0);
    httplib::Client client("127.0.0.1", api.port());
    const auto get = [&](const std::string &path) {
        const auto response = client.Get(path);
        REQUIRE(response);
        return json::parse(response->body);
    };
    REQUIRE(waitFor([&] { return follower.status().connected; }));
    CHECK(get("/api/histograms").empty());
    const auto detectors = get("/api/detectors");
    CHECK(detectors.size() == 48);
    CHECK(detectors[17] == json{{"crate", 0}, {"slot", 3}, {"channel", 1}, {"type", "deDet"}, {"id", 1}});
    CHECK(get("/api/histogram?id=x")["error"] == "there are no histograms yet");
    CHECK(client.Post("/api/start-again", "{}", "application/json")->status == 400);

    service.boot({});
    REQUIRE(waitFor([&] { return service.status().state == State::ready; }));
    service.startRun("one", "", {});
    REQUIRE(waitFor([&] { return follower.status().hits > 2000; }));
    CHECK(get("/api/status")["running"] == true);

    CHECK(client.Post("/api/start-again", "{}", "text/plain")->status == 400);
    const auto before = follower.sort();
    CHECK(client.Post("/api/start-again", "{}", "application/json")->status == 200);
    REQUIRE(waitFor([&] {
        const auto now = follower.sort();
        return now && now != before && now->hits() > 500;
    }));
    CHECK(follower.status().missedBytes > 0);
    service.stopRun();
    REQUIRE(waitFor([&] { return service.status().state == State::ready; }));

    // A complete run: every event is a hit or ignored, and is in a histogram.
    service.startRun("two", "", 500ms);
    REQUIRE(waitFor([&] { return follower.status().runName == "two"; }));
    REQUIRE(waitFor([&] { return !follower.status().running; }));
    REQUIRE(waitFor([&] { return service.status().state == State::ready; }));
    const auto status = follower.status();
    CHECK(status.missedBytes == 0);
    CHECK(status.lostBytes == 0);
    CHECK(status.hits + status.ignoredHits == service.status().lastRun->events);
    CHECK(waitFor([&] { // the last hits may still be on their way
        int64_t counts = 0;
        for (const std::string kind : {"labr", "si_de", "si_e"})
            for (const std::string end : {"", "_cfdfail"})
                counts += sum(viewHistogram(*follower.sort(),
                                            {.id = "singles/" + kind + "/energy_" + kind + end}));
        return uint64_t(counts) == status.hits;
    }));
    for (const auto &histogram : get("/api/histograms"))
        CHECK(histogram["x"]["bins"] > 0);
    const auto labr = get("/api/histogram?id=singles/labr/energy_labr&xbins=100&ybins=4");
    CHECK(labr["counts"].size() == 400);
    CHECK(labr["y_together"] == 4);
    CHECK(client.Get("/api/histogram?id=singles/labr/energy_labr&xbins=0")->status == 400);
    CHECK(client.Get("/api/histograms.root")->body.rfind("root", 0) == 0);

    // The readout is started again.
    readout.reset();
    REQUIRE(waitFor([&] { return !follower.status().connected; }));
    CHECK(follower.sort()); // still there to look at
}
