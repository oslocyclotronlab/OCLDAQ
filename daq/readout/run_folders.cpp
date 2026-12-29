#include "readout/run_folders.h"

#include "readout/service.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <stdexcept>

namespace ocldaq {
namespace {

bool isRunName(const std::string &name)
{
    try {
        checkRunName(name);
        return true;
    } catch (const std::invalid_argument &) {
        return false;
    }
}

} // namespace

bool isRunFile(const std::string &run, const std::string &file)
{
    if (!isRunName(run) || file.rfind(run, 0) != 0)
        return false;
    std::string_view end = std::string_view(file).substr(run.size());
    if (end == ".yml" || end == ".data")
        return true;
    constexpr std::string_view big = "-big-", data = ".data";
    if (!end.starts_with(big) || !end.ends_with(data) || end.size() < big.size() + data.size() + 3)
        return false;
    end = end.substr(big.size(), end.size() - big.size() - data.size());
    return std::all_of(end.begin(), end.end(), [](unsigned char c) { return std::isdigit(c); });
}

std::vector<RunFolder> listRunFolders(const std::filesystem::path &directory,
                                      const std::string &activeRun)
{
    namespace fs = std::filesystem;
    std::vector<std::pair<fs::file_time_type, RunFolder>> found;
    std::error_code problem;
    for (const auto &entry : fs::directory_iterator(directory, problem)) {
        RunFolder run;
        run.name = entry.path().filename().string();
        if (!isRunName(run.name))
            continue;
        const auto time = fs::last_write_time(entry.path() / (run.name + ".yml"), problem);
        if (problem)
            continue; // not a run
        run.active = run.name == activeRun;
        run.modified = std::to_string(int64_t(time.time_since_epoch().count()));
        for (const auto &file : fs::directory_iterator(entry.path(), problem)) {
            const auto name = file.path().filename().string();
            if (isRunFile(run.name, name) && file.path().extension() == ".data")
                run.files.push_back({name, file.file_size(problem)});
        }
        // <run>.data is first, and then the numbers of the others. From 1000,
        // they have more digits.
        std::sort(run.files.begin(), run.files.end(), [&](const auto &a, const auto &b) {
            return std::pair(a.name.size(), a.name) < std::pair(b.name.size(), b.name);
        });
        found.emplace_back(time, std::move(run));
    }
    std::sort(found.begin(), found.end(), [](const auto &a, const auto &b) {
        return std::pair(a.first, a.second.name) < std::pair(b.first, b.second.name);
    });
    std::vector<RunFolder> runs;
    for (auto &[time, run] : found)
        runs.push_back(std::move(run));
    return runs;
}

std::string readPart(const std::filesystem::path &path, uint64_t from, uint64_t bytes)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
        throw std::invalid_argument("there is no file " + path.filename().string());
    std::string part(size_t(std::min(bytes, maximumPartBytes)), '\0');
    file.seekg(std::streamoff(from));
    file.read(part.data(), std::streamsize(part.size()));
    if (file.bad())
        throw std::runtime_error("could not read " + path.string());
    part.resize(size_t(file.gcount()));
    return part;
}

} // namespace ocldaq
