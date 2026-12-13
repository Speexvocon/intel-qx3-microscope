#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace qx3::winusb {

struct DeviceInfo {
    std::wstring instance_id;
    std::wstring description;
    std::wstring service;
    std::vector<std::wstring> paths;
    unsigned long problem_code{};
    bool uses_winusb() const;
};

std::vector<DeviceInfo> discover();

class DeviceRemoved final : public std::runtime_error {
public:
    DeviceRemoved() : std::runtime_error("The QX3 was unplugged.") {}
};

struct UsbDescriptor {
    std::uint16_t vendor_id{};
    std::uint16_t product_id{};
    std::uint16_t usb_version{};
    std::uint16_t device_version{};
    std::uint8_t configuration_value{};
    std::uint8_t interface_count{};
    std::uint16_t configuration_length{};
    std::uint8_t configuration_attributes{};
    std::uint8_t max_power_2ma{};
};

enum class PipeType : std::uint8_t { control, isochronous, bulk, interrupt };

struct Pipe {
    std::uint8_t address{};
    PipeType type{};
    std::uint8_t interval{};
    std::uint16_t maximum_packet_size{};
    std::uint32_t maximum_bytes_per_interval{};
};

struct Interface {
    std::uint8_t number{};
    std::uint8_t alternate_setting{};
    std::uint8_t interface_class{};
    std::uint8_t subclass{};
    std::uint8_t protocol{};
    std::vector<Pipe> pipes;
};

struct IsoPipe {
    std::uint8_t interface_number{};
    std::uint8_t alternate_setting{};
    Pipe pipe;
    std::uint16_t packets_per_request{};
};

struct IsoPacket {
    std::uint32_t status{};
    std::uint64_t timestamp_us{};
    std::span<const std::uint8_t> bytes;
    std::uint32_t offset{};
    std::uint32_t wire_length{};
};

// One capture thread owns this device and serializes every USB operation.
class Device {
public:
    explicit Device(const DeviceInfo& info);
    ~Device();
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

    const UsbDescriptor& descriptor() const;
    const std::vector<Interface>& interfaces() const;
    std::uint8_t device_speed() const; // Raw WinUSB DEVICE_SPEED value.
    IsoPipe select_iso_pipe() const;
    bool was_removed() const noexcept;

    std::size_t control(std::uint8_t request_type, std::uint8_t request,
                        std::uint16_t value, std::uint16_t index, std::span<std::uint8_t> payload);

    // Run camera setup after activating/registering the pipe, before a request can complete.
    void start_iso(const IsoPipe& pipe, const std::function<void()>& before_submit = {});
    // Packet views are valid only for the duration of the callback. False indicates a timeout.
    bool read_iso(std::chrono::milliseconds timeout,
                  const std::function<void(const IsoPacket&)>& consume);
    void stop_iso();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace qx3::winusb
