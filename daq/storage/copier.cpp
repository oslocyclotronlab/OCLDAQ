#include "storage/copier.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <iostream>
#include <numeric>
#include <sstream>
#include <stdexcept>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace ocldaq {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

// There is no contact with the readout, or its answer was damaged. Try again.
class NoContact : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Only this run cannot be copied.
class RunProblem : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

[[noreturn]] void fail(const std::string &what, const std::filesystem::path &path)
{
    throw std::runtime_error(what + " " + path.string() + ": " + std::strerror(errno));
}

class Descriptor {
public:
    Descriptor(const std::filesystem::path &path, int flags)
        : number(::open(path.c_str(), flags | O_CLOEXEC, 0644))
    {
        if (number < 0)
            fail("could not open", path);
    }
    ~Descriptor() { ::close(number); }
    Descriptor(const Descriptor &) = delete;
    Descriptor &operator=(const Descriptor &) = delete;
    const int number;
};

// Returns when it is on the disk for sure.
void writeAt(const std::filesystem::path &path, uint64_t position, const std::string &data)
{
    const Descriptor file(path, O_WRONLY | O_CREAT);
    for (size_t done = 0; done < data.size();) {
        const auto written = ::pwrite(file.number, data.data() + done, data.size() - done,
                                      off_t(position + done));
        if (written < 0 && errno == EINTR)
            continue;
        if (written <= 0)
            fail("could not write to", path);
        done += size_t(written);
    }
    if (::fsync(file.number) != 0)
        fail("could not write to", path);
}

// In one step, so that the file is never half written.
void replaceFile(const std::filesystem::path &path, const std::string &content)
{
    const std::filesystem::path temporary = path.string() + ".tmp";
    std::filesystem::remove(temporary);
    writeAt(temporary, 0, content);
    std::filesystem::rename(temporary, path);
    const Descriptor directory(path.parent_path(), O_RDONLY);
    ::fsync(directory.number); // not possible on all file systems
}

std::string readAll(const std::filesystem::path &path)
{
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

uint64_t sizeOf(const std::filesystem::path &path)
{
    std::error_code missing;
    const auto size = std::filesystem::file_size(path, missing);
    return missing ? 0 : size;
}

std::string escaped(const std::string &text) { return httplib::encode_query_component(text); }

} // namespace

Copier::Copier(std::filesystem::path directory_, std::string readout)
    : folder(std::move(directory_)), client(std::make_unique<httplib::Client>(readout))
{
    if (!client->is_valid())
        throw std::invalid_argument("the address of the readout must be like "
                                    "http://192.168.0.10:32020, not " + readout);
    std::filesystem::create_directories(folder);
    const auto path = folder / storageLockFile;
    lock = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (lock < 0)
        fail("could not write in the folder:", path);
    if (::flock(lock, LOCK_EX | LOCK_NB) != 0) {
        ::close(lock);
        throw std::runtime_error("another ocldaq-storage uses " + folder.string());
    }
    client->set_connection_timeout(2s);
    client->set_read_timeout(20s); // the disk of the readout can be busy
    client->set_keep_alive(true);
    client->set_tcp_nodelay(true);
    thread = std::thread([this] { work(); });
}

Copier::~Copier()
{
    {
        const std::lock_guard guard(mutex);
        quit = true;
        client->stop();
    }
    wakeUp.notify_all();
    thread.join();
    ::close(lock); // the file stays, see storageLockFile
}

CopyStatus Copier::status() const
{
    const std::lock_guard guard(mutex);
    return current;
}

bool Copier::stopping() const
{
    const std::lock_guard guard(mutex);
    return quit;
}

void Copier::work()
{
    auto measured = Clock::now();
    uint64_t before = 0;
    while (true) {
        bool more = false, connected = true;
        std::string error;
        try {
            more = copyAll();
        } catch (const NoContact &problem) {
            connected = false;
            error = problem.what();
        } catch (const std::exception &problem) {
            error = problem.what(); // a full disk, for example
        }
        std::unique_lock guard(mutex);
        if (quit)
            return;
        if (error != current.error && !error.empty())
            std::cerr << error << std::endl;
        current.connected = connected;
        current.error = error;
        const std::chrono::duration<double> time = Clock::now() - measured;
        if (time > 1s) {
            current.bytesPerSecond = double(copiedBytes - before) / time.count();
            before = copiedBytes;
            measured = Clock::now();
        }
        if (!more)
            wakeUp.wait_for(guard, error.empty() ? 1s : 3s, [this] { return quit; });
    }
}

bool Copier::copyAll()
{
    const auto list = listRuns();
    showProgress(list);
    // Look for new runs and data now and then, also when there is a lot to copy.
    passEnd = Clock::now() + 2s;
    for (const auto &from : list) {
        auto &run = runs[from.name];
        try {
            copyRun(from, run);
            run.error.clear();
        } catch (const RunProblem &problem) {
            if (run.error != problem.what())
                std::cerr << from.name << ": " << problem.what() << std::endl;
            run = {};
            run.error = problem.what();
        }
        showProgress(list);
        if (Clock::now() > passEnd || stopping())
            return true;
    }
    return false;
}

void Copier::copyRun(const RunFolder &from, Run &run)
{
    if (run.modified != from.modified) {
        openRun(from, run);
    } else if (run.complete) {
        const bool same = std::all_of(from.files.begin(), from.files.end(), [&](const auto &file) {
            const auto ours = run.files.find(file.name);
            return ours != run.files.end() && ours->second.bytes == file.bytes;
        });
        if (same)
            return;
        // Somebody records with another program in the folder of the readout.
        run.modified.clear();
        openRun(from, run);
    }
    if (run.complete)
        return;

    bool all = !from.active;
    for (const auto &file : from.files) {
        auto &ours = run.files[file.name];
        copyFile(from.name, file, ours);
        all = all && ours.bytes == file.bytes;
    }
    if (!all)
        return;
    std::string sums = run.yamlSum + "  " + from.name + ".yml\n";
    for (const auto &file : from.files)
        sums += run.files[file.name].sum.hex() + "  " + file.name + '\n';
    replaceFile(folder / from.name / (from.name + ".sha256"), sums);
    run.complete = true;
}

// Compares a run with what is on our disk, and gets the YAML file.
void Copier::openRun(const RunFolder &from, Run &run)
{
    const auto directory = folder / from.name;
    if (!from.files.empty()) {
        // The header of the data has the time of the start, so this finds another
        // run with the same name.
        const auto &name = from.files.front().name;
        const auto start = getPart(from.name, name, 0, 4096);
        std::ifstream file(directory / name, std::ios::binary);
        std::string ours(start.size(), '\0');
        file.read(ours.data(), std::streamsize(ours.size()));
        ours.resize(size_t(file.gcount()));
        if (start.compare(0, ours.size(), ours) != 0)
            throw RunProblem("there is another run with this name in the storage");
    }
    for (const auto &file : from.files)
        if (sizeOf(directory / file.name) > file.bytes)
            throw RunProblem("the storage has more of " + file.name + " than the readout");

    const auto yaml = getYaml(from.name);
    std::filesystem::create_directories(directory);
    if (run.files.empty() && isComplete(from, yaml)) {
        for (const auto &file : from.files)
            run.files[file.name].bytes = file.bytes; // the checksums are not needed again
        run.complete = true;
        run.modified = from.modified;
        return;
    }
    run.complete = false;
    std::filesystem::remove(directory / (from.name + ".sha256"));
    if (readAll(directory / (from.name + ".yml")) != yaml)
        replaceFile(directory / (from.name + ".yml"), yaml);
    run.yamlSum = sha256(yaml);

    for (const auto &file : from.files) {
        if (run.files.contains(file.name))
            continue;
        // This program or computer was stopped. Every part was on the disk before
        // the next one was written, so only the last one can be bad.
        auto &ours = run.files[file.name];
        const auto size = sizeOf(directory / file.name);
        const uint64_t good = size > maximumPartBytes ? size - maximumPartBytes : 0;
        while (ours.bytes < good && !stopping()) {
            const auto part = readPart(directory / file.name, ours.bytes, good - ours.bytes);
            if (part.empty())
                fail("could not read", directory / file.name);
            ours.sum.add(part);
            ours.bytes += part.size();
        }
    }
    run.modified = from.modified;
}

// If it was already complete when this program started.
bool Copier::isComplete(const RunFolder &from, const std::string &yaml) const
{
    const auto directory = folder / from.name;
    std::istringstream sums(readAll(directory / (from.name + ".sha256")));
    std::map<std::string, std::string> found;
    for (std::string sum, name; sums >> sum >> name;)
        found[name] = sum;
    return !from.active && found[from.name + ".yml"] == sha256(yaml) &&
           readAll(directory / (from.name + ".yml")) == yaml &&
           std::all_of(from.files.begin(), from.files.end(), [&](const auto &file) {
               return found.contains(file.name) && sizeOf(directory / file.name) == file.bytes;
           });
}

void Copier::copyFile(const std::string &name, const RunFolder::DataFile &from, File &file)
{
    while (file.bytes < from.bytes && Clock::now() < passEnd && !stopping()) {
        const auto part = getPart(name, from.name, file.bytes, from.bytes - file.bytes);
        if (part.empty())
            throw RunProblem("the readout has less of " + from.name + " than before");
        writeAt(folder / name / from.name, file.bytes, part);
        file.sum.add(part);
        file.bytes += part.size();
        copiedBytes += part.size();
    }
}

void Copier::showProgress(const std::vector<RunFolder> &list)
{
    std::vector<CopyStatus::Run> shown;
    for (const auto &from : list) {
        CopyStatus::Run entry;
        entry.name = from.name;
        for (const auto &file : from.files)
            entry.bytes += file.bytes;
        if (const auto run = runs.find(from.name); run != runs.end()) {
            for (const auto &[name, file] : run->second.files)
                entry.copied += file.bytes;
            entry.complete = run->second.complete;
            entry.error = run->second.error;
        }
        shown.push_back(std::move(entry));
    }
    const std::lock_guard guard(mutex);
    current.connected = true;
    current.runs = std::move(shown);
}

std::vector<RunFolder> Copier::listRuns()
{
    const auto response = client->Get("/api/files");
    if (!response)
        throw NoContact("no contact with the readout");
    if (response->status != 200)
        throw NoContact("the readout answered " + std::to_string(response->status) +
                        ". Is it an old version?");
    std::vector<RunFolder> list;
    try {
        const auto answer = nlohmann::json::parse(response->body);
        if (answer.at("is_storage").get<bool>())
            throw std::runtime_error("the readout writes to the same folder as this program, or "
                                     "one that was used for storage. Choose another folder");
        for (const auto &entry : answer.at("runs")) {
            RunFolder run{entry.at("name"), entry.at("active"), entry.at("modified"), {}};
            for (const auto &file : entry.at("files")) {
                run.files.push_back({file.at("name"), file.at("bytes")});
                if (!isRunFile(run.name, run.files.back().name))
                    throw NoContact("the readout gave a name that cannot be used");
            }
            if (!isRunFile(run.name, run.name + ".yml"))
                throw NoContact("the readout gave a name that cannot be used");
            list.push_back(std::move(run));
        }
    } catch (const nlohmann::json::exception &) {
        throw NoContact("the answer from the readout cannot be read");
    }
    return list;
}

std::string Copier::getPart(const std::string &run, const std::string &file, uint64_t from,
                            uint64_t bytes)
{
    const auto response = client->Get("/api/file?run=" + escaped(run) + "&file=" + escaped(file) +
                                      "&from=" + std::to_string(from) + "&bytes=" +
                                      std::to_string(std::min(bytes, maximumPartBytes)));
    if (!response)
        throw NoContact("lost the contact with the readout");
    if (response->status != 200)
        throw RunProblem("the readout cannot give " + file);
    if (response->get_header_value("X-Crc32") != std::to_string(crc32(response->body)))
        throw NoContact("data was damaged on the way from the readout");
    return response->body;
}

std::string Copier::getYaml(const std::string &run)
{
    return getPart(run, run + ".yml", 0, maximumPartBytes); // they are much smaller
}

} // namespace ocldaq
