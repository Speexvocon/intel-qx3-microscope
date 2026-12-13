#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace qx3 {

enum class Lamp { off, top, bottom };
enum class SessionState { disconnected, opened, configured, streaming, stopping, faulted, device_removed };

namespace winusb {
class Device;
struct IsoPacket;
}

struct Image {
    std::uint32_t width{};
    std::uint32_t height{};
    std::vector<std::uint8_t> bgra;
};

struct CameraInfo {
    std::uint8_t firmware_major{};
    std::uint8_t firmware_minor{};
    std::uint8_t controller_major{};
    std::uint8_t controller_minor{};
    std::uint16_t vendor{};
    std::uint16_t product{};
    std::uint16_t device_revision{};
    std::vector<std::uint8_t> status;
};

struct SessionMetrics {
    std::uint64_t packets{};
    std::uint64_t packet_errors{};
    std::uint64_t bytes{};
    std::uint64_t received_frames{};
    std::uint64_t decoded_frames{};
    std::uint64_t malformed_frames{};
    std::uint64_t discontinuities{};
    std::uint64_t overflows{};
    std::chrono::milliseconds elapsed{};
};

struct SessionOptions {
    std::chrono::milliseconds duration{};
    std::function<void(SessionState, std::string)> on_status;
    std::function<void(std::shared_ptr<const Image>)> on_frame;
    std::function<void(const winusb::IsoPacket&)> on_packet;
    std::function<void(bool in_cradle, bool snapshot_pressed)> on_controls;
    SessionMetrics* metrics{};
};

CameraInfo probe_camera(winusb::Device& device);
// Removal is reported once. The call returns after the USB session has been released.
void run_session(std::stop_token stop, const std::atomic<Lamp>& lamp, const SessionOptions& options);
void save_bmp(const std::filesystem::path& path, const Image& image);
void write_new_file(const std::filesystem::path& path, std::span<const std::uint8_t> bytes);

} // namespace qx3
