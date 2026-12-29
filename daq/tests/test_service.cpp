#include "hardware/simulated_crate.h"
#include "helpers.h"
#include "readout/http_api.h"
#include "readout/scope.h"
#include "readout/service.h"

#include <doctest.h>
#include <httplib.h>
#include <nlohmann/json.hpp>
#include <yaml-cpp/yaml.h>

#include <numeric>
#include <thread>

using namespace ocldaq;
using namespace std::chrono_literals;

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

struct Fixture {
    TemporaryDirectory directory;
    Service service{std::make_unique<SimulatedCrate>(SimulatedCrate::Options{}), directory.path};

    bool reaches(State state)
    {
        return waitFor([&] { return service.status().state == state; });
    }
    void boot()
    {
        service.boot({});
        REQUIRE(reaches(State::ready));
    }
};

CrateSettings oneValue(const std::string &name, double value)
{
    ModuleSettings module;
    module.slot = 2;
    module.channels[name] = {value};
    CrateSettings settings;
    settings.modules = {module};
    return settings;
}

class BrokenCrate : public SimulatedCrate {
public:
    using SimulatedCrate::SimulatedCrate;
    void boot(const CrateSettings &) override { throw HardwareError("no power"); }
};

} // namespace

TEST_SUITE_BEGIN("service");

TEST_CASE_FIXTURE(Fixture, "nothing but booting is possible before the crate is booted")
{
    CHECK_THROWS_AS(service.startRun("a", "", {}), WrongState);
    CHECK_THROWS_AS(service.stopRun(), WrongState);
    CHECK_THROWS_AS(service.apply({}), WrongState);
    boot();
    CHECK(service.status().modules.size() == 4);
    CHECK(service.settings().modules.size() == 4);
}

TEST_CASE("a failed boot gives an explanation, and can be tried again")
{
    const TemporaryDirectory directory;
    Service service(std::make_unique<BrokenCrate>(SimulatedCrate::Options{}), directory.path);
    for (int i = 0; i < 2; ++i) {
        service.boot({});
        REQUIRE(waitFor([&] { return service.status().state == State::off; }));
        CHECK(service.status().error == "no power");
    }
}

TEST_CASE_FIXTURE(Fixture, "settings are changed only if nobody else did it first")
{
    boot();
    const auto version = service.status().settingsVersion;
    CHECK(service.apply(oneValue("TAU", 42), version).empty());
    const auto tau = [&] { return service.settings().modules[0].channels.at("TAU")[7]; };
    CHECK(tau() == doctest::Approx(42));
    CHECK(service.status().settingsVersion != version);
    CHECK_THROWS_AS(service.apply(oneValue("TAU", 43), version), WrongState);
    CHECK_THROWS_AS(service.apply(oneValue("TAU", -1)), std::invalid_argument);
    CHECK(tau() == doctest::Approx(42));
    CHECK(service.status().state == State::ready);
}

TEST_CASE_FIXTURE(Fixture, "a run is started, followed and stopped")
{
    boot();
    CHECK_THROWS_AS(service.startRun("../a", "", {}), std::invalid_argument);
    CHECK_THROWS_AS(service.startRun(".a", "", {}), std::invalid_argument);
    CHECK(service.startRun("run-1", "60Co source", {}) == "run-1");
    CHECK_THROWS_AS(service.apply(oneValue("TAU", 42)), WrongState);
    CHECK_THROWS_AS(service.boot({}), WrongState);
    // Rates need two readings, one second apart.
    REQUIRE(waitFor([&] { return !service.status().rates.empty(); }));
    auto status = service.status();
    CHECK(status.eventsPerSecond > 1000);
    double sum = 0;
    for (const auto &module : status.rates)
        for (const auto &channel : module)
            sum += channel.output;
    CHECK(sum > 1000);
    REQUIRE(status.flow.size() == status.rates.size());
    CHECK(status.flow[0].bytesPerSecond > 1000);
    CHECK(status.flow[0].waitingBytes < 1000000);
    CHECK(status.flow[0].droppedBytes == 0);

    service.stopRun();
    REQUIRE(reaches(State::ready));
    status = service.status();
    REQUIRE(status.lastRun);
    CHECK(status.error == "");
    CHECK(status.progress.events == status.lastRun->events);
    const auto yaml = YAML::LoadFile((directory.path / "run-1" / "run-1.yml").string());
    CHECK(yaml["run"]["comment"].as<std::string>() == "60Co source");
    CHECK(yaml["run"]["events"].as<uint64_t>() == status.lastRun->events);
    CHECK_THROWS_AS(service.startRun("run-1", "", {}), std::invalid_argument); // the name is used

    CHECK(service.startRun("", "", 0.1s).rfind("sirius-", 0) == 0);
    REQUIRE(reaches(State::ready)); // stops by itself
}

TEST_CASE_FIXTURE(Fixture, "the scope works between runs, and shows events during a run")
{
    CHECK_THROWS_AS(service.adcTraces(2, 0), WrongState);
    boot();
    CHECK_THROWS_AS(service.adcTraces(9, 0), std::invalid_argument);
    CHECK_THROWS_AS(service.adcTraces(2, 16), std::invalid_argument);
    service.apply(oneValue("XDT", 0.16));
    const auto version = service.status().settingsVersion;
    const auto trace = service.adcTraces(2, 15).front();
    CHECK(trace.step == doctest::Approx(0.16));
    CHECK(trace.samples.size() == 8192);
    CHECK(service.baselines(2, 0).front().values.size() == 3640);
    CHECK_THROWS_AS(service.baselines(5, 0), HardwareError); // Rev H
    CHECK_THROWS_AS(service.eventTrace(2, 0), WrongState);
    CHECK(service.status().state == State::ready);
    CHECK(service.status().settingsVersion == version);

    service.apply(oneValue("CHANNEL_CSRA", 1 << 8));
    service.startRun("run", "", {});
    CHECK_THROWS_AS(service.adcTraces(2, 0), WrongState);
    std::optional<EventTrace> event;
    REQUIRE(waitFor([&] { return (event = service.eventTrace(2, 3)).has_value(); }));
    CHECK(event->samples.size() == 250); // 1 us
    CHECK(event->step == doctest::Approx(0.004));
    CHECK_FALSE(service.eventTrace(3, 3)); // records no traces
    service.stopRun();
    REQUIRE(reaches(State::ready));
}

TEST_CASE_FIXTURE(Fixture, "all channels, or a trace with a pulse, can be asked for")
{
    boot();
    CHECK(service.adcTraces(2, {}).size() == 16);
    CHECK(service.adcTraces(5, {}).size() == 32);
    CHECK(service.baselines(4, {}).size() == 16);
    for (int i = 0; i < 10; ++i) // about one in three traces has no pulse
        CHECK(hasPulse(service.adcTraces(2, 3, true).front().samples));
}

TEST_CASE_FIXTURE(Fixture, "energies are measured in one module, without files")
{
    boot();
    service.apply(oneValue("CHANNEL_CSRA", 1 << 7));
    CHECK_THROWS_AS(service.startHistograms(9), std::invalid_argument);
    CHECK_THROWS_AS(service.stopHistograms(), WrongState);
    service.startHistograms(2);
    CHECK_THROWS_AS(service.startRun("run", "", {}), WrongState);
    CHECK_THROWS_AS(service.adcTraces(2, 0), WrongState);
    const auto counts = [&] {
        uint64_t sum = 0;
        for (const auto &channel : service.histograms().channels)
            sum += std::accumulate(channel.begin(), channel.end(), uint64_t(0));
        return sum;
    };
    REQUIRE(waitFor([&] { return counts() > 0; }));
    CHECK(service.histograms().slot == 2);
    CHECK(service.status().state == State::measuring);
    service.stopHistograms();
    REQUIRE(reaches(State::ready));
    CHECK(service.status().error == "");
    CHECK(service.histograms().channels.size() == 16);
    CHECK(std::filesystem::is_empty(directory.path));
    // Normal runs work as before afterwards.
    service.startRun("run", "", 0.2s);
    REQUIRE(reaches(State::ready));
    CHECK(service.status().lastRun->events > 0);
}

TEST_CASE_FIXTURE(Fixture, "the module can find offsets and the baseline cut")
{
    boot();
    service.apply(oneValue("BASELINE_PERCENT", 20));
    const auto version = service.status().settingsVersion;
    service.adjustOffsets(2);
    CHECK(service.settings().modules[0].channels.at("VOFFSET")[15] == doctest::Approx(0.3));
    CHECK(service.status().settingsVersion != version);
    service.findBaselineCut(2, 4);
    CHECK(service.settings().modules[0].channels.at("BLCUT")[4] == 40);
    CHECK(service.settings().modules[0].channels.at("BLCUT")[5] == 0);
    CHECK_THROWS_AS(service.findBaselineCut(5, 0), HardwareError); // Rev H
    CHECK(service.status().state == State::ready);
}

class BrokenTuning : public SimulatedCrate {
public:
    using SimulatedCrate::SimulatedCrate;
    void adjustOffsets(int module) override
    {
        writeChannelParameter(module, 0, "VOFFSET", 1);
        throw HardwareError("no signal");
    }
};

TEST_CASE("the old settings are used if tuning fails")
{
    const TemporaryDirectory directory;
    Service service(std::make_unique<BrokenTuning>(SimulatedCrate::Options{}), directory.path);
    service.boot(oneValue("VOFFSET", 0.2));
    REQUIRE(waitFor([&] { return service.status().state == State::ready; }));
    CHECK_THROWS_WITH_AS(service.adjustOffsets(2), "no signal", HardwareError);
    CHECK(service.settings().modules[0].channels.at("VOFFSET")[0] == doctest::Approx(0.2));
    CHECK(service.status().state == State::ready);
}

TEST_CASE("the data is saved if the program is stopped during a run")
{
    const TemporaryDirectory directory;
    {
        Service service(std::make_unique<SimulatedCrate>(SimulatedCrate::Options{}),
                        directory.path);
        service.boot({});
        REQUIRE(waitFor([&] { return service.status().state == State::ready; }));
        service.startRun("run", "", {});
        REQUIRE(waitFor([&] { return service.status().progress.events > 0; }));
    }
    const auto yaml = YAML::LoadFile((directory.path / "run" / "run.yml").string());
    CHECK(yaml["run"]["state"].as<std::string>() == "finished");
}

TEST_CASE_FIXTURE(Fixture, "everything can be done over HTTP")
{
    using nlohmann::json;
    const HttpApi api(service, "127.0.0.1", 0);
    httplib::Client client("127.0.0.1", api.port());
    const auto get = [&](const char *path) { return json::parse(client.Get(path)->body); };
    int code = 0;
    const auto post = [&](const char *path, const json &body) {
        const auto response = client.Post(path, body.dump(), "application/json");
        code = response->status;
        return json::parse(response->body);
    };

    CHECK(get("/api/status")["state"] == "off");
    CHECK(client.Post("/api/boot", "a=b", "application/x-www-form-urlencoded")->status == 400);
    CHECK(client.Post("/api/boot", "{", "application/json")->status == 400);
    post("/api/boot", {{"yaml", "nonsense: 1"}});
    CHECK(code == 400);
    post("/api/run/start", json::object());
    CHECK(code == 409);
    post("/api/boot", {{"yaml", "xia: {modules: [{slot: 2, channels: {TAU: 33}}]}"}});
    CHECK(code == 200);
    REQUIRE(reaches(State::ready));

    const auto settings = get("/api/settings");
    CHECK(settings["modules"][0]["channels"]["TAU"][5].get<double>() == doctest::Approx(33));
    json change = {{"version", settings["version"]},
                   {"modules", {{{"slot", 3}, {"parameters", {{"TrigConfig0", 5}}}}}}};
    CHECK(post("/api/settings", change)["changes"].empty());
    CHECK(code == 200);
    post("/api/settings", change);
    CHECK(code == 409); // the version is old now
    for (const json &bad : {json(-1), json(1.5), json(1ull << 32), json("a")}) {
        post("/api/settings",
             {{"modules", {{{"slot", 3}, {"parameters", {{"TrigConfig0", bad}}}}}}});
        CHECK(code == 400);
    }
    const auto yaml = readCrateSettings(client.Get("/api/settings.yml")->body);
    CHECK(yaml.modules[1].parameters.at("TrigConfig0") == 5);

    CHECK(get("/api/scope/adc?slot=2&channel=1")["samples"].size() == 8192);
    CHECK(get("/api/scope/baselines?slot=2&channel=1")["times_s"].size() == 3640);
    for (const char *bad : {"", "?slot=2", "?slot=2&channel=-1", "?slot=2&channel=99", "?slot=x&channel=1"})
        CHECK(client.Get(std::string("/api/scope/adc") + bad)->status == 400);
    CHECK(client.Get("/api/scope/event?slot=2&channel=1")->status == 409);
    CHECK(get("/api/scope/adc?slot=2&channel=1&pulse=1")["pulse"] == true);
    CHECK(get("/api/scope/overview?slot=5&kind=adc")["channels"].size() == 32);
    CHECK(get("/api/scope/overview?slot=2&kind=adc")["channels"][3]["samples"].size() == 600);
    CHECK(get("/api/scope/overview?slot=2&kind=energy")["channels"].empty());
    CHECK(client.Get("/api/scope/overview?slot=2&kind=x")->status == 400);
    CHECK(get("/api/scope/energy?slot=2&channel=1")["samples"].empty());
    post("/api/scope/energy/start", json::object());
    CHECK(code == 400);
    post("/api/scope/energy/start", {{"slot", 2}});
    CHECK(code == 200);
    REQUIRE(waitFor([&] { return get("/api/scope/energy?slot=2&channel=1")["samples"].size() == 32768; }));
    CHECK(get("/api/scope/overview?slot=2&kind=energy")["channels"][3]["samples"].size() == 512);
    post("/api/scope/energy/stop", json::object());
    CHECK(code == 200);
    REQUIRE(reaches(State::ready));
    post("/api/scope/offsets", {{"slot", 2}});
    CHECK(code == 200);
    post("/api/scope/baseline-cut", {{"slot", 5}, {"channel", 1}});
    CHECK(code == 500);

    CHECK(post("/api/run/start", {{"name", "a"}, {"comment", "x: \"y\"\nå"}})["name"] == "a");
    REQUIRE(waitFor([&] { return !get("/api/runs").empty(); }));
    CHECK(get("/api/runs")[0]["state"] == "running");
    CHECK(get("/api/scope/event?slot=2&channel=1")["samples"].empty());
    CHECK(client.Get("/api/scope/adc?slot=2&channel=1")->status == 409);
    post("/api/run/stop", json::object());
    CHECK(code == 200);
    REQUIRE(reaches(State::ready));
    const auto run = get("/api/runs")[0];
    CHECK(run["state"] == "finished");
    CHECK(run["comment"] == "x: \"y\"\nå");
    CHECK(run["bytes"] > 0);
    CHECK(get("/api/status")["last_run"]["files"].size() == 1);

    CHECK_THROWS_AS(HttpApi(service, "127.0.0.1", api.port()), std::runtime_error);
}

TEST_SUITE_END();
