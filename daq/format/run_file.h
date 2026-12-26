// Data files.
//
// A file is a header followed by list-mode events, exactly as they came from
// the modules (see list_mode.h) and sorted by time. All numbers are
// little-endian. A file always starts and ends at an event boundary.
//
//   byte  size  content
//      0    16  the first four words of a list-mode event, see below
//     16     8  "OCL-XIA\n"
//     24     4  format version (1)
//     28     4  number of modules, N
//     32     8  start of the run, in ns since 1970-01-01 00:00 UTC
//     40     4  file number within the run, counted from 0
//     44     4  0
//     48    64  run name, filled up with zero bytes
//    112  16*N  one entry per module:
//                 0  1  crate (the CrateID parameter)
//                 1  1  slot
//                 2  1  board revision (Rev F = 15, Rev H = 17)
//                 3  1  ADC bits
//                 4  2  ADC speed in MSPS
//                 6  2  number of channels
//                 8  4  firmware version (0 = unknown)
//                12  4  serial number
//
// The whole header looks like one list-mode event, with the rest of the header
// as its trace. It is from crate 0, slot 0, where there can be no module, with
// time and energy 0. Programs that do not know about the header, like XIA2tree
// and XIAonline, ignore it like any other event from a channel without a
// detector. The event length gives the size of the header.
//
// The module entries are what a program needs to understand the events: the
// address, time and CFD bits depend on the type of module and its firmware.
// Everything else about the run is in the YAML file next to the data.
#pragma once

#include "hardware/crate.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <istream>
#include <span>
#include <string>
#include <vector>

namespace ocldaq {

struct RunFileHeader {
    uint64_t startTimeNs = 0;
    uint32_t fileNumber = 0;
    std::string runName; // at most 63 characters
    std::vector<ModuleInfo> modules;
};

std::vector<char> encodeHeader(const RunFileHeader &header);

// Leaves the stream at the first event. Throws std::runtime_error if this is
// not a file in this format.
RunFileHeader readHeader(std::istream &file);

// Writes the files of one run: <name>.data, <name>-big-000.data, ...
class RunFileWriter {
public:
    static constexpr uint64_t defaultMaximumBytes = uint64_t(2) << 30; // 2 GiB, as before

    RunFileWriter(std::filesystem::path directory, RunFileHeader header,
                  uint64_t maximumBytes = defaultMaximumBytes);
    ~RunFileWriter();
    RunFileWriter(const RunFileWriter &) = delete;
    RunFileWriter &operator=(const RunFileWriter &) = delete;

    // `events` must hold whole events.
    void write(std::span<const uint32_t> events);

    // Makes sure that everything is on disk. Call this before destruction;
    // the destructor cannot report errors.
    void close();

    const std::vector<std::filesystem::path> &files() const { return paths; }
    uint64_t bytesWritten() const { return totalBytes; }

private:
    void openNext();
    void writeBytes(const void *data, size_t size);

    std::filesystem::path directory;
    RunFileHeader header;
    uint64_t maximumBytes;
    std::FILE *file = nullptr;
    uint64_t fileBytes = 0;
    uint64_t totalBytes = 0;
    std::vector<std::filesystem::path> paths;
};

} // namespace ocldaq
