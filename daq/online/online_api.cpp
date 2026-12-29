#include "online/online_api.h"

#include "online/follower.h"
#include "online/histogram_view.h"

#include <httplib.h>
#include <nlohmann/json.hpp>
#include <yaml-cpp/yaml.h>

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <thread>

#include <unistd.h>

namespace ocldaq {
namespace {

using nlohmann::json;

json toJson(const AxisInfo &axis)
{
    return {{"title", axis.title}, {"bins", axis.bins}, {"from", axis.from}, {"to", axis.to}};
}

json toJson(const HistogramInfo &info)
{
    json result = {{"id", info.id}, {"title", info.title}, {"x", toJson(info.x)},
                   {"entries", info.entries}};
    if (info.y)
        result["y"] = toJson(*info.y);
    return result;
}

json toJson(const FollowerStatus &status)
{
    return {{"connected", status.connected},      {"error", status.error},
            {"run", status.runName},              {"running", status.running},
            {"hits", status.hits},                {"ignored_hits", status.ignoredHits},
            {"data_bytes", status.dataBytes},     {"missed_bytes", status.missedBytes},
            {"lost_bytes", status.lostBytes},     {"warnings", status.warnings}};
}

std::optional<double> number(const httplib::Request &request, const char *name)
{
    if (!request.has_param(name))
        return {};
    const std::string text = request.get_param_value(name);
    size_t used = 0;
    double value = 0;
    try {
        value = std::stod(text, &used);
    } catch (const std::exception &) {
        used = 0;
    }
    if (used == 0 || used != text.size() || !std::isfinite(value))
        throw std::invalid_argument(std::string(name) + " must be a number");
    return value;
}

ViewRequest viewRequest(const httplib::Request &request)
{
    ViewRequest view;
    view.id = request.get_param_value("id");
    view.xFrom = number(request, "xfrom");
    view.xTo = number(request, "xto");
    view.yFrom = number(request, "yfrom");
    view.yTo = number(request, "yto");
    const auto bins = [&](const char *name, size_t usual) {
        const auto value = number(request, name);
        if (value && !(*value >= 1 && *value <= 100000))
            throw std::invalid_argument(std::string(name) + " must be from 1 to 100000");
        return value ? size_t(*value) : usual;
    };
    view.xBins = bins("xbins", view.xBins);
    view.yBins = bins("ybins", view.yBins);
    const std::string project = request.get_param_value("project");
    if (project != "" && project != "x" && project != "y")
        throw std::invalid_argument("project must be x or y");
    view.project = project.empty() ? char(0) : project[0];
    return view;
}

std::string rootFile(LiveSort &sort)
{
    std::string name = (std::filesystem::temp_directory_path() / "ocldaq-online-XXXXXX").string();
    if (!mkdtemp(name.data()))
        throw std::runtime_error("cannot make a temporary folder");
    const std::filesystem::path folder = name;
    std::string content;
    try {
        writeRootFile(sort, folder / "histograms.root");
        std::ifstream file(folder / "histograms.root", std::ios::binary);
        content.assign(std::istreambuf_iterator<char>(file), {});
    } catch (...) {
        std::filesystem::remove_all(folder);
        throw;
    }
    std::filesystem::remove_all(folder);
    return content;
}

} // namespace

struct OnlineApi::Implementation {
    httplib::Server server;
    int port = 0;
    std::thread thread;
};

OnlineApi::OnlineApi(Follower &follower, const std::string &host, int port)
    : implementation(std::make_unique<Implementation>())
{
    auto &server = implementation->server;
    using httplib::Request;
    using httplib::Response;

    server.set_exception_handler([](const Request &, Response &response, std::exception_ptr error) {
        std::string message = "unknown error";
        response.status = 500;
        try {
            std::rethrow_exception(error);
        } catch (const std::invalid_argument &e) {
            response.status = 400;
            message = e.what();
        } catch (const std::exception &e) {
            message = e.what();
        }
        response.set_content(json({{"error", message}}).dump(), "application/json");
    });
    const auto answer = [](Response &response, const json &content) {
        response.set_content(content.dump(), "application/json");
    };
    const auto sort = [&follower] {
        auto now = follower.sort();
        if (!now)
            throw std::invalid_argument("there are no histograms yet");
        return now;
    };

    server.Get("/api/status", [&follower, answer](const Request &, Response &response) {
        answer(response, toJson(follower.status()));
    });
    server.Get("/api/detectors", [&follower, answer](const Request &, Response &response) {
        json list = json::array();
        const auto file = YAML::LoadFile(follower.sortOptions().calibration);
        for (const auto &crate : file["setup"]["crates"])
            for (const auto &slot : crate["slots"])
                for (const auto &detector : slot["detectors"])
                    list.push_back({{"crate", crate["crate"].as<int>()},
                                    {"slot", slot["slot"].as<int>()},
                                    {"channel", detector["channel"].as<int>()},
                                    {"type", detector["type"].as<std::string>()},
                                    {"id", detector["detectorID"].as<int>()}});
        answer(response, list);
    });
    server.Get("/api/histograms", [&follower, answer](const Request &, Response &response) {
        json list = json::array();
        if (const auto now = follower.sort())
            for (const auto &info : listHistograms(*now))
                list.push_back(toJson(info));
        answer(response, list);
    });
    server.Get("/api/histogram", [sort, answer](const Request &request, Response &response) {
        const auto view = viewHistogram(*sort(), viewRequest(request));
        json content = {{"info", toJson(view.info)},
                        {"x", toJson(view.x)},
                        {"x_together", view.xTogether},
                        {"counts", view.counts}};
        if (view.twoDimensions) {
            content["y"] = toJson(view.y);
            content["y_together"] = view.yTogether;
        }
        answer(response, content);
    });
    server.Get("/api/histograms.root", [sort](const Request &, Response &response) {
        response.set_content(rootFile(*sort()), "application/octet-stream");
    });
    server.Post("/api/start-again", [&follower, answer](const Request &request,
                                                        Response &response) {
        // A web page from elsewhere can send a form to this computer, but the
        // browser does not let it send JSON.
        if (request.get_header_value("Content-Type").rfind("application/json", 0) != 0)
            throw std::invalid_argument("the Content-Type must be application/json");
        follower.startAgain();
        answer(response, json::object());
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
                                 " (is another ocldaq-online running?)");
    implementation->thread = std::thread([&server] { server.listen_after_bind(); });
    server.wait_until_ready();
}

OnlineApi::~OnlineApi()
{
    implementation->server.stop();
    implementation->thread.join();
}

int OnlineApi::port() const { return implementation->port; }

} // namespace ocldaq
