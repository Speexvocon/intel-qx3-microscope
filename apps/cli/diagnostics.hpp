#pragma once

#include "cpia/cpia.hpp"

#include <filesystem>

namespace qx3::diagnostics {

class Recording {
public:
    Recording();
    void append(std::uint64_t timestamp_us, std::uint32_t status, std::uint32_t reported_length,
                std::span<const std::uint8_t> bytes);
    std::span<const std::uint8_t> bytes() const { return data_; }
    bool reached_limit() const { return limited_; }

private:
    std::vector<std::uint8_t> data_;
    bool limited_{};
};

struct ReplayMetrics {
    std::uint64_t packets{};
    std::uint64_t packet_errors{};
    std::uint64_t bytes{};
    std::uint64_t decoded{};
    std::uint64_t incomplete_at_end{};
    cpia::ParseStats parser;
};

ReplayMetrics replay(const std::filesystem::path& path);

} // namespace qx3::diagnostics
