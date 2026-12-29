#include "storage/storage_api.h"

#include "storage/copier.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <stdexcept>
#include <thread>

namespace ocldaq {
namespace {

nlohmann::json toJson(const CopyStatus &status, const std::filesystem::path &directory)
{
    auto runs = nlohmann::json::array();
    for (const auto &run : status.runs)
        runs.push_back({{"name", run.name},
                        {"bytes", run.bytes},
                        {"copied", run.copied},
                        {"complete", run.complete},
                        {"error", run.error}});
    std::error_code ignored;
    const auto space = std::filesystem::space(directory, ignored);
    return {{"connected", status.connected},
            {"error", status.error},
            {"directory", std::filesystem::absolute(directory).lexically_normal().string()},
            {"disk_free_bytes", ignored ? 0 : space.available},
            {"bytes_per_second", status.bytesPerSecond},
            {"runs", runs}};
}

} // namespace

struct StorageApi::Implementation {
    httplib::Server server;
    int port = 0;
    std::thread thread;
};

StorageApi::StorageApi(const Copier &copier, const std::string &host, int port)
    : implementation(std::make_unique<Implementation>())
{
    auto &server = implementation->server;
    server.Get("/api/status", [&copier](const httplib::Request &, httplib::Response &response) {
        response.set_content(toJson(copier.status(), copier.directory()).dump(),
                             "application/json");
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
                                 " (is another ocldaq-storage running?)");
    implementation->thread = std::thread([&server] { server.listen_after_bind(); });
    server.wait_until_ready();
}

StorageApi::~StorageApi()
{
    implementation->server.stop();
    implementation->thread.join();
}

int StorageApi::port() const { return implementation->port; }

} // namespace ocldaq
