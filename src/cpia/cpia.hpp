#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace qx3::cpia {

struct SetupPacket {
    std::uint8_t request_type;
    std::uint8_t request;
    std::uint16_t value;
    std::uint16_t index;
    std::uint16_t length;

    [[nodiscard]] constexpr std::array<std::uint8_t, 8> bytes() const noexcept {
        return {request_type, request,
                static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8),
                static_cast<std::uint8_t>(index), static_cast<std::uint8_t>(index >> 8),
                static_cast<std::uint8_t>(length), static_cast<std::uint8_t>(length >> 8)};
    }
};

[[nodiscard]] constexpr SetupPacket setup(bool device_to_host, std::uint8_t request,
                                          std::array<std::uint8_t, 4> args = {},
                                          std::uint16_t length = 0) noexcept {
    return {static_cast<std::uint8_t>(device_to_host ? 0xc0 : 0x40), request,
            static_cast<std::uint16_t>(args[0] | (args[1] << 8)),
            static_cast<std::uint16_t>(args[2] | (args[3] << 8)), length};
}

struct Format {
    std::uint8_t video_size;
    std::uint8_t col_start;
    std::uint8_t col_end;
    std::uint8_t row_start;
    std::uint8_t row_end;

    [[nodiscard]] constexpr std::uint32_t width() const noexcept {
        return col_end > col_start ? (col_end - col_start) * 8U : 0U;
    }

    [[nodiscard]] constexpr std::uint32_t height() const noexcept {
        return row_end > row_start ? (row_end - row_start) * 4U : 0U;
    }
};

inline constexpr Format qx3_format{1, 2, 42, 6, 66};
inline constexpr std::size_t max_encoded_frame_bytes = 262144;

struct Frame {
    std::uint32_t width;
    std::uint32_t height;
    std::vector<std::uint8_t> y;
    std::vector<std::uint8_t> u;
    std::vector<std::uint8_t> v;
};

// Top-down BGRA with opaque alpha, using a provisional BT.601 limited-range matrix.
[[nodiscard]] std::vector<std::uint8_t> to_bgra(const Frame& frame);

struct ParseStats {
    std::uint64_t frames = 0;
    std::uint64_t malformed = 0;
    std::uint64_t discontinuities = 0;
    std::uint64_t overflows = 0;
};

using FrameSink = std::function<void(Frame)>;

class FrameAssembler {
public:
    explicit FrameAssembler(Format expected = qx3_format,
                            std::size_t max_encoded_size = max_encoded_frame_bytes);

    // Call in USB acquisition order. Empty successful packets are valid input.
    void feed(std::span<const std::uint8_t> bytes, const FrameSink& publish);
    void discontinuity() noexcept;
    void finish() noexcept;
    [[nodiscard]] const ParseStats& stats() const noexcept { return stats_; }

private:
    void parse(const FrameSink& publish);
    void reject_candidate() noexcept;
    void clear_candidate() noexcept;

    Format expected_;
    std::size_t max_encoded_size_;
    std::size_t encoded_frame_size_;
    std::vector<std::uint8_t> pending_;
    std::size_t first_ = 0;
    std::size_t cursor_ = 0;
    std::size_t row_ = 0;
    ParseStats stats_;
};

} // namespace qx3::cpia
