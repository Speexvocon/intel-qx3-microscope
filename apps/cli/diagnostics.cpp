#include "diagnostics.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <stdexcept>

namespace qx3::diagnostics {
namespace {

constexpr std::array<std::uint8_t, 8> magic{'Q', 'X', '3', 'I', 'S', 'O', '2', '\n'};
constexpr std::size_t size_limit = 64u * 1024u * 1024u;
constexpr std::size_t packet_limit = 64u * 1024u;
constexpr std::size_t header_size = 16;
constexpr std::size_t packet_header_size = 20;

template<class Integer>
void append_le(std::vector<std::uint8_t>& buffer, Integer value)
{
    for (std::size_t i = 0; i < sizeof(Integer); ++i) {
        buffer.push_back(static_cast<std::uint8_t>(value & 0xff));
        value >>= 8;
    }
}

template<class Integer>
Integer read_le(const std::uint8_t* bytes)
{
    Integer value{};
    for (std::size_t i = 0; i < sizeof(Integer); ++i) {
        value |= static_cast<Integer>(bytes[i]) << (i * 8);
    }
    return value;
}

} // namespace

Recording::Recording()
{
    data_.reserve(size_limit);
    data_.insert(data_.end(), magic.begin(), magic.end());
    constexpr auto mode = cpia::qx3_format;
    data_.insert(data_.end(), {mode.video_size, mode.col_start, mode.col_end,
                              mode.row_start, mode.row_end, 0, 0, 0});
}

void Recording::append(std::uint64_t timestamp_us, std::uint32_t status,
                       std::uint32_t reported_length, std::span<const std::uint8_t> bytes)
{
    if (bytes.size() > packet_limit) {
        throw std::runtime_error("An isochronous packet exceeded the diagnostic format limit.");
    }
    if (limited_ || packet_header_size + bytes.size() > size_limit - data_.size()) {
        limited_ = true;
        return;
    }
    append_le(data_, timestamp_us);
    append_le(data_, status);
    append_le(data_, reported_length);
    append_le(data_, static_cast<std::uint32_t>(bytes.size()));
    data_.insert(data_.end(), bytes.begin(), bytes.end());
}

ReplayMetrics replay(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        throw std::runtime_error("Could not open the diagnostic file.");
    }
    const auto size = file.tellg();
    if (size < static_cast<std::streamoff>(header_size) || size > static_cast<std::streamoff>(size_limit)) {
        throw std::runtime_error("Diagnostic file size is outside the supported range.");
    }
    file.seekg(0);
    std::array<std::uint8_t, header_size> header{};
    if (!file.read(reinterpret_cast<char*>(header.data()), header.size()) ||
        !std::equal(magic.begin(), magic.begin() + 6, header.begin()) ||
        (header[6] != '1' && header[6] != '2') || header[7] != '\n' ||
        header[13] || header[14] || header[15]) {
        throw std::runtime_error("Unsupported QX3 diagnostic file header.");
    }
    const std::size_t record_size = header[6] == '1' ? 16 : packet_header_size;
    cpia::FrameAssembler assembler({header[8], header[9], header[10], header[11], header[12]});
    ReplayMetrics metrics;
    std::vector<std::uint8_t> packet;
    std::uint64_t previous_timestamp{};
    const cpia::FrameSink validate = [&metrics](cpia::Frame frame) {
        if (!cpia::to_bgra(frame).empty()) {
            ++metrics.decoded;
        }
    };
    auto remaining = static_cast<std::size_t>(size) - header_size;
    while (remaining != 0) {
        std::array<std::uint8_t, packet_header_size> record{};
        if (remaining < record_size ||
            !file.read(reinterpret_cast<char*>(record.data()), static_cast<std::streamsize>(record_size))) {
            throw std::runtime_error("Truncated diagnostic packet header.");
        }
        remaining -= record_size;
        const auto timestamp = read_le<std::uint64_t>(record.data());
        const auto status = read_le<std::uint32_t>(record.data() + 8);
        const auto reported_length = read_le<std::uint32_t>(record.data() + 12);
        const auto length = read_le<std::uint32_t>(record.data() + record_size - 4);
        if (timestamp < previous_timestamp || length > packet_limit || length > remaining ||
            (status == 0 && length != reported_length)) {
            throw std::runtime_error("Invalid diagnostic timestamp or packet length.");
        }
        previous_timestamp = timestamp;
        packet.resize(length);
        if (length != 0 && !file.read(reinterpret_cast<char*>(packet.data()), length)) {
            throw std::runtime_error("Truncated diagnostic packet payload.");
        }
        remaining -= length;
        ++metrics.packets;
        metrics.bytes += length;
        if (status != 0) {
            ++metrics.packet_errors;
            assembler.discontinuity();
        } else {
            assembler.feed(packet, validate);
        }
    }
    metrics.parser = assembler.stats();
    assembler.finish();
    metrics.incomplete_at_end = assembler.stats().malformed - metrics.parser.malformed;
    return metrics;
}

} // namespace qx3::diagnostics
