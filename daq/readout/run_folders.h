// The files of runs on the disk, as other computers can get them: see
// GET /api/files in http_api.h, and storage/copier.h.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace ocldaq {

// Data is only added at the end of a data file, so the part that is already
// there can be copied during the run.
struct RunFolder {
    std::string name;
    bool active = false; // the data files can still grow, and there can be more of them
    std::string modified; // another text if the YAML file has been written again
    struct DataFile {
        std::string name;
        uint64_t bytes = 0;
    };
    std::vector<DataFile> files; // in the order they were written
};

// All runs in `directory`, the oldest first. `activeRun` can be empty; find out
// what it is before the call, so that a run that is not active has all its data.
std::vector<RunFolder> listRunFolders(const std::filesystem::path &directory,
                                      const std::string &activeRun);

// If this can be a file of the run: <run>.yml, <run>.data or <run>-big-000.data.
// Such a name is always safe to use in a path.
bool isRunFile(const std::string &run, const std::string &file);

// Is in the folder of ocldaq-storage. The readout tells if it is in its own
// folder, because the two must not use the same one.
constexpr const char *storageLockFile = ".ocldaq-storage.lock";

// At most this much of a file is given at a time.
constexpr uint64_t maximumPartBytes = uint64_t(8) << 20;
std::string readPart(const std::filesystem::path &path, uint64_t from, uint64_t bytes);

} // namespace ocldaq
