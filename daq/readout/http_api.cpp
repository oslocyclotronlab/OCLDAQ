#include "readout/http_api.h"

#include "readout/service.h"

#include <httplib.h>
#include <nlohmann/json.hpp>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <fstream>
#include <thread>

namespace ocldaq {
namespace {

using nlohmann::json;

constexpr size_t maximumRuns = 20;

json toJson(const RunResult &result)
{
    json files = json::array();
    for (const auto &file : result.files)
        files.push_back(file.filename().string());
    json warnings = json::array();
    for (size_t i = 0; i < result.statistics.size(); ++i) {
        const auto &module = result.statistics[i];
        if (module.fifoOverflows + module.fifoDropped + module.hardwareFifoOverflows > 0)
            warnings.push_back("Module " + std::to_string(i) +
                               " may have lost data (FIFO overflow)");
    }
    if (result.lateEvents > 0)
        warnings.push_back(std::to_string(result.lateEvents) + " events are not in time order");
    if (result.badWords > 0)
        warnings.push_back("Skipped " + std::to_string(result.badWords) +
                           " words that were not valid data");
    return {{"start", result.startTime}, {"stop", result.stopTime}, {"files", files},
            {"warnings", warnings}};
}

json toJson(const ServiceStatus &status, const std::filesystem::path &directory)
{
    json modules = json::array();
    for (const auto &module : status.modules) {
        json input = json::array(), output = json::array();
        if (size_t(module.number) < status.rates.size())
            for (const auto &rate : status.rates[size_t(module.number)]) {
                input.push_back(rate.input);
                output.push_back(rate.output);
            }
        modules.push_back({{"slot", module.slot},
                           {"revision", std::string(1, char('A' + module.revision - 10))},
                           {"adc_msps", module.adcMsps},
                           {"adc_bits", module.adcBits},
                           {"channels", module.channels},
                           {"serial", module.serial},
                           {"firmware", module.firmware},
                           {"input_rates", input},
                           {"output_rates", output}});
    }
    json result = {{"state", stateName(status.state)},
                   {"error", status.error},
                   {"note", status.note},
                   {"modules", modules},
                   {"settings_version", status.settingsVersion},
                   {"directory", std::filesystem::absolute(directory).lexically_normal().string()},
                   {"run",
                    {{"name", status.runName},
                     {"comment", status.runComment},
                     {"seconds", status.progress.seconds},
                     {"events", status.progress.events},
                     {"bytes", status.progress.bytes},
                     {"events_per_second", status.eventsPerSecond}}}};
    std::error_code ignored;
    const auto space = std::filesystem::space(directory, ignored);
    if (!ignored)
        result["disk_free_bytes"] = space.available;
    if (status.lastRun)
        result["last_run"] = toJson(*status.lastRun);
    return result;
}

json toJson(const std::vector<ModuleSettings> &modules)
{
    json list = json::array();
    for (const auto &module : modules)
        list.push_back({{"slot", module.slot},
                        {"parameters", module.parameters},
                        {"channels", module.channels}});
    return list;
}

// Settings from other programs. Everything that is wrong with them becomes
// std::invalid_argument, so the client knows that it was not the hardware.
CrateSettings settingsFromYaml(const json &request)
{
    try {
        return readCrateSettings(request.at("yaml").get<std::string>());
    } catch (const std::exception &error) {
        throw std::invalid_argument(std::string("settings: ") + error.what());
    }
}

CrateSettings settingsFromJson(const json &request)
{
    CrateSettings settings;
    for (const auto &entry : request.at("modules")) {
        ModuleSettings module;
        module.slot = entry.at("slot").get<int>();
        const json parameters = entry.value("parameters", json::object());
        for (const auto &[name, value] : parameters.items()) {
            // json would convert -1 or 1.5 to an unsigned number without an error.
            if (!value.is_number_unsigned() || value.get<uint64_t>() > UINT32_MAX)
                throw std::invalid_argument("slot " + std::to_string(module.slot) + ": " + name +
                                            " cannot be " + value.dump());
            module.parameters[name] = value.get<uint32_t>();
        }
        const json channels = entry.value("channels", json::object());
        for (const auto &[name, values] : channels.items())
            module.channels[name] = values.get<std::vector<double>>();
        settings.modules.push_back(std::move(module));
    }
    return settings;
}

// The 'run:' part of a run's YAML file. The rest is long, and not needed here.
json readRunFile(const std::filesystem::path &path)
{
    std::ifstream file(path);
    std::string text, line;
    while (std::getline(file, line) && line.rfind("hardware:", 0) != 0)
        text += line + '\n';
    const auto run = YAML::Load(text)["run"];
    json result;
    for (const char *key : {"name", "comment", "state", "start", "stop", "error"})
        result[key] = run[key] ? run[key].as<std::string>() : "";
    result["events"] = run["events"] ? run["events"].as<uint64_t>() : 0;
    return result;
}

json listRuns(const std::filesystem::path &directory, const ServiceStatus &status)
{
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> files;
    std::error_code ignored;
    for (const auto &entry : std::filesystem::directory_iterator(directory, ignored)) {
        const auto path = entry.path() / (entry.path().filename().string() + ".yml");
        std::error_code missing;
        const auto time = std::filesystem::last_write_time(path, missing);
        if (!missing)
            files.emplace_back(time, path);
    }
    std::sort(files.rbegin(), files.rend());
    if (files.size() > maximumRuns)
        files.resize(maximumRuns);

    json runs = json::array();
    const bool active = status.state == State::running || status.state == State::stopping;
    for (const auto &[time, path] : files) {
        json run;
        try {
            run = readRunFile(path);
        } catch (const std::exception &) {
            continue; // not a file from us
        }
        if (run["state"] == "running" && !(active && run["name"] == status.runName))
            run["state"] = "interrupted"; // the program or computer failed
        uint64_t bytes = 0;
        for (const auto &file : std::filesystem::directory_iterator(path.parent_path(), ignored))
            if (file.path().extension() == ".data")
                bytes += file.file_size(ignored);
        run["bytes"] = bytes;
        runs.push_back(run);
    }
    return runs;
}

} // namespace

struct HttpApi::Implementation {
    httplib::Server server;
    int port = 0;
    std::thread thread;
};

HttpApi::HttpApi(Service &service, const std::string &host, int port)
    : implementation(std::make_unique<Implementation>())
{
    auto &server = implementation->server;
    using httplib::Request;
    using httplib::Response;

    const auto get = [&](const char *path, auto action) {
        server.Get(path, [action](const Request &, Response &response) {
            response.set_content(json(action()).dump(), "application/json");
        });
    };
    const auto post = [&](const char *path, auto action) {
        server.Post(path, [action](const Request &request, Response &response) {
            // A web page from elsewhere can send a form to this computer, but
            // the browser does not let it send JSON.
            if (request.get_header_value("Content-Type").rfind("application/json", 0) != 0)
                throw std::invalid_argument("the Content-Type must be application/json");
            response.set_content(json(action(json::parse(request.body))).dump(),
                                 "application/json");
        });
    };
    server.set_exception_handler([](const Request &, Response &response, std::exception_ptr error) {
        std::string message = "unknown error";
        response.status = 500; // the hardware or this program
        try {
            std::rethrow_exception(error);
        } catch (const WrongState &e) {
            response.status = 409;
            message = e.what();
        } catch (const std::invalid_argument &e) {
            response.status = 400;
            message = e.what();
        } catch (const json::exception &e) {
            response.status = 400;
            message = e.what();
        } catch (const std::exception &e) {
            message = e.what();
        }
        response.set_content(json({{"error", message}}).dump(), "application/json");
    });

    get("/api/status", [&service] { return toJson(service.status(), service.directory()); });
    get("/api/runs", [&service] { return listRuns(service.directory(), service.status()); });
    get("/api/settings", [&service] {
        // Version first: if the settings change in between, the version is too
        // old and a change based on it is refused.
        const auto version = service.status().settingsVersion;
        return json{{"version", version}, {"modules", toJson(service.settings().modules)}};
    });
    server.Get("/api/settings.yml", [&service](const Request &, Response &response) {
        response.set_content(crateSettingsToYaml(service.settings()), "application/yaml");
    });

    post("/api/boot", [&service](const json &request) {
        service.boot(request.contains("yaml") ? settingsFromYaml(request) : CrateSettings{});
        return json::object();
    });
    post("/api/settings", [&service](const json &request) {
        const auto wanted =
            request.contains("yaml") ? settingsFromYaml(request) : settingsFromJson(request);
        std::optional<uint64_t> version;
        if (request.contains("version"))
            version = request["version"].get<uint64_t>();
        json changes = json::array();
        for (const auto &change : service.apply(wanted, version))
            changes.push_back({{"slot", change.slot},
                               {"channel", change.channel},
                               {"name", change.name},
                               {"requested", change.requested},
                               {"actual", change.actual}});
        return json{{"changes", changes}};
    });
    post("/api/run/start", [&service](const json &request) {
        std::optional<std::chrono::duration<double>> duration;
        if (request.contains("seconds")) {
            const double seconds = request["seconds"].get<double>();
            if (!(seconds > 0))
                throw std::invalid_argument("the length of the run must be more than 0 s");
            duration = std::chrono::duration<double>(seconds);
        }
        return json{{"name", service.startRun(request.value("name", ""),
                                              request.value("comment", ""), duration)}};
    });
    post("/api/run/stop", [&service](const json &) {
        service.stopRun();
        return json::object();
    });

    // The library's own choice would let two programs use the same port.
    server.set_socket_options([](socket_t socket) {
        const int yes = 1;
        setsockopt(socket, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    });
    implementation->port = port == 0 ? server.bind_to_any_port(host)
                                     : (server.bind_to_port(host, port) ? port : -1);
    if (implementation->port <= 0)
        throw std::runtime_error("cannot listen on " + host + ":" + std::to_string(port) +
                                 " (is another readout running?)");
    implementation->thread = std::thread([&server] { server.listen_after_bind(); });
    server.wait_until_ready();
}

HttpApi::~HttpApi()
{
    implementation->server.stop();
    implementation->thread.join();
}

int HttpApi::port() const { return implementation->port; }

} // namespace ocldaq
