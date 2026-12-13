#include "session/session.hpp"
#include "windows/winusb.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {

enum class Scenario { normal_stop, unplug_during_read, unplug_during_stop, read_fault };

struct TransportLog {
    Scenario scenario;
    unsigned reads = 0;
    unsigned stops = 0;
    unsigned closes = 0;
    unsigned controls_after_removal = 0;
    std::uint8_t last_request = 0;
};

TransportLog transport{};
constexpr auto read_error = "Synthetic isochronous read failure";

void require(bool condition, const char* message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

} // namespace

// Link the production session to this transport. The test never opens a USB device.
namespace qx3::winusb {

class Device::Impl {
public:
    std::uint8_t power = 2;
    bool removed = false;
};

bool DeviceInfo::uses_winusb() const { return true; }

std::vector<DeviceInfo> discover()
{
    return {{L"Synthetic QX3", L"Synthetic transport", L"WinUSB", {L"synthetic"}, 0}};
}

Device::Device(const DeviceInfo&) : impl_(std::make_unique<Impl>()) {}
Device::~Device() { ++transport.closes; }
bool Device::was_removed() const noexcept { return impl_->removed; }

IsoPipe Device::select_iso_pipe() const
{
    return {0, 3, {0x81, PipeType::isochronous, 1, 960, 960}, 32};
}

std::size_t Device::control(std::uint8_t, std::uint8_t request, std::uint16_t,
                            std::uint16_t, std::span<std::uint8_t> data)
{
    transport.last_request = request;
    if (impl_->removed) {
        ++transport.controls_after_removal;
        throw DeviceRemoved();
    }
    std::ranges::fill(data, 0);
    switch (request) {
    case 0x01: // Firmware and controller version.
        data[0] = 1;
        data[1] = 33;
        break;
    case 0x02: // Plug and Play device ID.
        data[0] = 0x13;
        data[1] = 0x08;
        data[2] = 0x01;
        break;
    case 0x03: data[0] = impl_->power; break;
    case 0x04: impl_->power = 3; break;
    case 0x05: impl_->power = 2; break;
    case 0xc7:
        if (transport.scenario == Scenario::unplug_during_stop) {
            impl_->removed = true;
            throw DeviceRemoved();
        }
        break;
    }
    return data.size();
}

void Device::start_iso(const IsoPipe&, const std::function<void()>& before_submit) { before_submit(); }

bool Device::read_iso(std::chrono::milliseconds, const std::function<void(const IsoPacket&)>&)
{
    ++transport.reads;
    if (transport.scenario == Scenario::unplug_during_read) {
        impl_->removed = true;
        throw DeviceRemoved();
    }
    throw std::runtime_error(read_error);
}

void Device::stop_iso() { ++transport.stops; }

} // namespace qx3::winusb

namespace {

void check_removal(Scenario scenario, qx3::SessionState expected)
{
    transport = TransportLog{scenario};
    std::stop_source stop;
    const std::atomic<qx3::Lamp> lamp{qx3::Lamp::top};
    qx3::SessionState last_state = qx3::SessionState::disconnected;
    qx3::SessionOptions options;
    options.on_status = [&](qx3::SessionState state, std::string) {
        last_state = state;
        if (state == qx3::SessionState::streaming &&
            (scenario == Scenario::normal_stop || scenario == Scenario::unplug_during_stop)) {
            stop.request_stop();
        }
    };
    bool reported_fault = false;
    try {
        qx3::run_session(stop.get_token(), lamp, options);
    } catch (const std::runtime_error& error) {
        if (scenario != Scenario::read_fault || std::string_view(error.what()) != read_error) {
            throw;
        }
        reported_fault = true;
    }
    require(last_state == expected, "Unexpected terminal session state");
    require(reported_fault == (scenario == Scenario::read_fault), "Original transport fault was lost");
    require(transport.stops == 1 && transport.closes == 1, "Transport was not stopped and released once");
    require(transport.controls_after_removal == 0, "Session sent a control request after unplug");
    if (scenario == Scenario::normal_stop || scenario == Scenario::read_fault) {
        require(transport.last_request == 0x05, "Session skipped low-power cleanup for a connected device");
    }
    if (scenario == Scenario::unplug_during_read) {
        require(transport.reads == 1, "Test did not exercise removal during an isochronous read");
    }
    if (scenario == Scenario::unplug_during_stop) {
        require(transport.last_request == 0xc7, "Test did not exercise removal during the stop command");
    }
}

} // namespace

int main()
{
    try {
        check_removal(Scenario::normal_stop, qx3::SessionState::disconnected);
        check_removal(Scenario::unplug_during_read, qx3::SessionState::device_removed);
        check_removal(Scenario::unplug_during_stop, qx3::SessionState::device_removed);
        check_removal(Scenario::read_fault, qx3::SessionState::faulted);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
