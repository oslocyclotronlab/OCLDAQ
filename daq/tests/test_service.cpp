#include "hardware/simulated_crate.h"
#include "helpers.h"
#include "readout/http_api.h"
#include "readout/service.h"

#include <doctest.h>
#include <httplib.h>
#include <nlohmann/json.hpp>
#include <yaml-cpp/yaml.h>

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

    CHECK(post("/api/run/start", {{"name", "a"}, {"comment", "x: \"y\"\nå"}})["name"] == "a");
    REQUIRE(waitFor([&] { return !get("/api/runs").empty(); }));
    CHECK(get("/api/runs")[0]["state"] == "running");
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
