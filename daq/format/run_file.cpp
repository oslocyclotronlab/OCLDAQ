#include "format/run_file.h"

#include "format/list_mode.h"

#include <bit>
#include <cerrno>
#include <cstring>
#include <stdexcept>

#include <unistd.h>

namespace ocldaq {
namespace {

static_assert(std::endian::native == std::endian::little, "the file format is little-endian");

constexpr char magic[8] = {'O', 'C', 'L', '-', 'X', 'I', 'A', '\n'};
constexpr uint32_t formatVersion = 1;
constexpr size_t fixedBytes = 112;
constexpr size_t moduleBytes = 16;
constexpr size_t nameBytes = 64;

template <typename T> void put(std::vector<char> &bytes, T value)
{
    const char *start = reinterpret_cast<const char *>(&value);
    bytes.insert(bytes.end(), start, start + sizeof(T));
}

template <typename T> T get(const std::vector<char> &bytes, size_t position)
{
    T value;
    std::memcpy(&value, bytes.data() + position, sizeof(T));
    return value;
}

[[noreturn]] void fail(const std::string &what, const std::filesystem::path &path)
{
    throw std::runtime_error(what + " " + path.string() + ": " + std::strerror(errno));
}

} // namespace

std::vector<char> encodeHeader(const RunFileHeader &header)
{
    if (header.runName.size() >= nameBytes)
        throw std::invalid_argument("the run name '" + header.runName + "' is too long");

    // The header as an event: everything after the first four words is "trace".
    const auto words =
        uint32_t((fixedBytes + moduleBytes * header.modules.size()) / sizeof(uint32_t));
    const uint32_t samples = 2 * (words - minimumEventWords);
    std::vector<char> bytes;
    put(bytes, (words << 17) | (minimumEventWords << 12)); // address 0
    put(bytes, uint32_t(0));                               // time
    put(bytes, uint32_t(0));
    put(bytes, samples << 16); // energy 0

    bytes.insert(bytes.end(), magic, magic + sizeof(magic));
    put(bytes, formatVersion);
    put(bytes, uint32_t(header.modules.size()));
    put(bytes, header.startTimeNs);
    put(bytes, header.fileNumber);
    put(bytes, uint32_t(0));
    bytes.insert(bytes.end(), header.runName.begin(), header.runName.end());
    bytes.resize(fixedBytes, '\0');
    for (const auto &module : header.modules) {
        put(bytes, uint8_t(module.crateId));
        put(bytes, uint8_t(module.slot));
        put(bytes, uint8_t(module.revision));
        put(bytes, uint8_t(module.adcBits));
        put(bytes, uint16_t(module.adcMsps));
        put(bytes, uint16_t(module.channels));
        put(bytes, module.firmware);
        put(bytes, module.serial);
    }
    return bytes;
}

RunFileHeader readHeader(std::istream &file)
{
    std::vector<char> bytes(fixedBytes);
    if (!file.read(bytes.data(), std::streamsize(bytes.size())) ||
        std::memcmp(bytes.data() + 16, magic, sizeof(magic)) != 0)
        throw std::runtime_error("this is not an OCL-XIA data file");
    if (const auto version = get<uint32_t>(bytes, 24); version != formatVersion)
        throw std::runtime_error("unknown file format version " + std::to_string(version));

    const size_t size = eventWords(get<uint32_t>(bytes, 0)) * sizeof(uint32_t);
    const size_t moduleCount = get<uint32_t>(bytes, 28);
    if (size < fixedBytes || moduleCount > (size - fixedBytes) / moduleBytes)
        throw std::runtime_error("the file header is damaged");
    bytes.resize(size);
    if (!file.read(bytes.data() + fixedBytes, std::streamsize(size - fixedBytes)))
        throw std::runtime_error("the file ends inside its header");

    RunFileHeader header;
    header.startTimeNs = get<uint64_t>(bytes, 32);
    header.fileNumber = get<uint32_t>(bytes, 40);
    header.runName.assign(bytes.data() + 48, strnlen(bytes.data() + 48, nameBytes));
    for (size_t i = 0; i < moduleCount; ++i) {
        const size_t at = fixedBytes + i * moduleBytes;
        ModuleInfo module;
        module.number = int(i);
        module.crateId = get<uint8_t>(bytes, at);
        module.slot = get<uint8_t>(bytes, at + 1);
        module.revision = get<uint8_t>(bytes, at + 2);
        module.adcBits = get<uint8_t>(bytes, at + 3);
        module.adcMsps = get<uint16_t>(bytes, at + 4);
        module.channels = get<uint16_t>(bytes, at + 6);
        module.firmware = get<uint32_t>(bytes, at + 8);
        module.serial = get<uint32_t>(bytes, at + 12);
        header.modules.push_back(module);
    }
    return header;
}

RunFileWriter::RunFileWriter(std::filesystem::path directory_, RunFileHeader header_,
                             uint64_t maximumBytes_)
    : directory(std::move(directory_)), header(std::move(header_)), maximumBytes(maximumBytes_)
{
    openNext();
}

RunFileWriter::~RunFileWriter()
{
    if (file)
        std::fclose(file);
}

void RunFileWriter::openNext()
{
    close();
    std::string name = header.runName;
    if (!paths.empty()) {
        char suffix[32];
        std::snprintf(suffix, sizeof(suffix), "-big-%03zu", paths.size() - 1);
        name += suffix;
    }
    const auto path = directory / (name + ".data");
    file = std::fopen(path.c_str(), "wbx"); // x: never overwrite existing data
    if (!file)
        fail("could not create", path);
    paths.push_back(path);

    header.fileNumber = uint32_t(paths.size() - 1);
    fileBytes = 0;
    const auto bytes = encodeHeader(header);
    writeBytes(bytes.data(), bytes.size());
}

void RunFileWriter::writeBytes(const void *data, size_t size)
{
    if (std::fwrite(data, 1, size, file) != size)
        fail("could not write to", paths.back());
    fileBytes += size;
    totalBytes += size;
}

void RunFileWriter::write(std::span<const uint32_t> events)
{
    while (!events.empty()) {
        // Take as many whole events as there is room for in this file.
        size_t words = 0;
        if (fileBytes + events.size_bytes() <= maximumBytes) {
            words = events.size();
        } else {
            while (words < events.size()) {
                const size_t length = eventWords(events[words]);
                if (length < minimumEventWords || words + length > events.size())
                    throw std::logic_error("RunFileWriter::write needs whole events");
                if (fileBytes + (words + length) * sizeof(uint32_t) > maximumBytes)
                    break;
                words += length;
            }
        }
        if (words == 0) {
            const bool onlyHeader = fileBytes <= encodeHeader(header).size();
            if (onlyHeader)
                throw std::invalid_argument("the maximum file size is smaller than an event");
            openNext();
            continue;
        }
        writeBytes(events.data(), words * sizeof(uint32_t));
        events = events.subspan(words);
    }
}

void RunFileWriter::close()
{
    if (!file)
        return;
    std::FILE *closing = file;
    file = nullptr;
    const bool flushed = std::fflush(closing) == 0 && fsync(fileno(closing)) == 0;
    if (std::fclose(closing) != 0 || !flushed)
        fail("could not finish writing", paths.back());
}

} // namespace ocldaq
