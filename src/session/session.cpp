#include "session/session.hpp"

#include "cpia/cpia.hpp"
#include "windows/winusb.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <exception>
#include <iomanip>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace qx3 {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Args = std::array<std::uint8_t, 4>;
constexpr auto removal_message = "The QX3 was unplugged. Reconnect it to start a new session.";

enum Request : std::uint8_t {
    firmware_version = 0x01, plug_and_play_id = 0x02, camera_status = 0x03,
    high_power = 0x04, low_power = 0x05, modify_status = 0x0a,
    write_vc_register = 0x22, read_micro_ports = 0x23, write_micro_port = 0x24,
    colour = 0xa3, exposure = 0xa4, balance = 0xa6, sensor_rate = 0xa7,
    flicker = 0xaa, sensor_matrix = 0xb3,
    grab_mode = 0xc3, init_stream = 0xc4, fini_stream = 0xc5, start_stream = 0xc6,
    end_stream = 0xc7, format = 0xc8, region = 0xc9, compression = 0xca, discard_frame = 0xce
};

constexpr std::uint8_t low_power_state = 2;
constexpr std::uint8_t high_power_state = 3;
constexpr std::uint8_t warm_boot_state = 4;

std::string hex(unsigned number)
{
    std::ostringstream out;
    out << "0x" << std::hex << std::uppercase << number;
    return out.str();
}

class CaptureLock {
public:
    CaptureLock()
    {
        handle_ = CreateMutexW(nullptr, TRUE, L"Local\\QX3Revival-0813-0001");
        const auto error = GetLastError();
        if (!handle_) {
            throw std::runtime_error("Could not reserve the QX3 capture session. Windows error " +
                                     std::to_string(error));
        }
        if (error == ERROR_ALREADY_EXISTS) {
            const auto wait = WaitForSingleObject(handle_, 0);
            if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
                CloseHandle(handle_);
                throw std::runtime_error("The QX3 is already in use. Stop the other capture session.");
            }
        }
    }

    ~CaptureLock() { ReleaseMutex(handle_); CloseHandle(handle_); }
    CaptureLock(const CaptureLock&) = delete;
    CaptureLock& operator=(const CaptureLock&) = delete;

private:
    HANDLE handle_{};
};

void transfer(winusb::Device& device, Request request, bool read, const char* name,
              Args args, std::span<std::uint8_t> data)
{
    const auto packet = cpia::setup(read, request, args, static_cast<std::uint16_t>(data.size()));
    std::size_t actual = 0;
    try {
        actual = device.control(packet.request_type, packet.request, packet.value, packet.index, data);
    } catch (const std::exception& error) {
        throw std::runtime_error(std::string(name) + " (" + hex(request) + "): " + error.what());
    }
    if (actual != data.size()) {
        throw std::runtime_error(std::string(name) + ": expected " + std::to_string(data.size()) +
                                 " bytes, transferred " + std::to_string(actual));
    }
}

void write(winusb::Device& device, Request request, const char* name,
           Args args = {}, std::span<std::uint8_t> data = {})
{
    transfer(device, request, false, name, args, data);
}

template<std::size_t Size = 8>
std::array<std::uint8_t, Size> read(winusb::Device& device, Request request, const char* name)
{
    std::array<std::uint8_t, Size> data{};
    transfer(device, request, true, name, {}, data);
    return data;
}

std::array<std::uint8_t, 8> wait_for_power(winusb::Device& device, std::uint8_t expected,
                                           bool allow_warm_boot = false)
{
    std::array<std::uint8_t, 8> status{};
    for (int attempt = 0; attempt < 12; ++attempt) {
        if (attempt != 0 || expected == high_power_state) {
            std::this_thread::sleep_for(40ms);
        }
        status = read(device, camera_status, "GetCameraStatus");
        if (status[0] == expected || (allow_warm_boot && status[0] == warm_boot_state)) {
            return status;
        }
    }
    throw std::runtime_error("The QX3 did not reach power state " + hex(expected) +
                             " (reported " + hex(status[0]) + "). Reconnect the microscope.");
}

void initialize_power(winusb::Device& device)
{
    write(device, low_power, "GotoLoPower");
    if (wait_for_power(device, low_power_state, true)[0] == warm_boot_state) {
        write(device, high_power, "GotoHiPower (warm boot)");
        wait_for_power(device, high_power_state);
        write(device, discard_frame, "DiscardFrame (warm boot)");
        write(device, low_power, "GotoLoPower (warm boot)");
        wait_for_power(device, low_power_state);
    }
    const auto info = probe_camera(device);
    if (info.vendor != 0x0813 || info.product != 0x0001 || info.firmware_major != 1) {
        throw std::runtime_error("The CPiA firmware did not identify as the expected QX3 (0813:0001).");
    }
    write(device, modify_status, "ModifyCameraStatus", {2, 0, 0, 0});
    write(device, high_power, "GotoHiPower");
    const auto status = wait_for_power(device, high_power_state);
    if (status[3] != 0) {
        throw std::runtime_error("The QX3 reported a fatal camera error " + hex(status[3]) +
                                 " (VP status " + hex(status[6]) + ").");
    }
}

void set_lamp_gpio(winusb::Device& device, Lamp lamp)
{
    std::uint8_t port = 0xea;
    if (lamp == Lamp::top) {
        port &= 0xf7;
    } else if (lamp == Lamp::bottom) {
        port &= 0xfd;
    }
    write(device, write_vc_register, "WriteVCReg (lamp port)", {0x90, 0x8f, 0x50, 0});
    write(device, write_micro_port, "WriteMCPort (lamp)", {2, 0, port, 0});
}

void set_lamp(winusb::Device& device, Lamp lamp)
{
    const bool off = lamp == Lamp::off;
    set_lamp_gpio(device, lamp);
    write(device, balance, "Disable automatic colour balance", {3});
    write(device, balance, "Set lamp colour gains", off ? Args{1, 20, 5, 7} : Args{1, 51, 47, 3});
    const auto first = off ? Args{0x60, 0xe2, 0xfe, 0xf7} : Args{0x61, 0xed, 0xf1, 0xea};
    auto rest = off ? std::array<std::uint8_t, 5>{0x59, 0xf0, 0xfc, 0xe4, 0x60}
                    : std::array<std::uint8_t, 5>{0x5f, 0xf6, 0xe0, 0xe0, 0x7f};
    write(device, sensor_matrix, "SetSensorMatrix", first, rest);
    auto values = off ? std::array<std::uint8_t, 8>{0, 40, 3, 0, 0xdc, 0xd6, 0xd6, 0xe6}
                      : std::array<std::uint8_t, 8>{0, 40, 3, 0, 0xdc, 0xf3, 0xf3, 0x65};
    const auto gain_mode = static_cast<std::uint8_t>(off ? 2 : 1);
    write(device, exposure, "Set automatic exposure", {gain_mode, 2, 1, 0}, values);
    write(device, exposure, "Seed exposure", {gain_mode, 1, 0, 0}, values);
}

void configure(winusb::Device& device, Lamp lamp)
{
    const auto camera_format = cpia::qx3_format;
    write(device, grab_mode, "SetGrabMode", {1});
    write(device, compression, "SetCompression", {0, 0});
    write(device, format, "SetFormat", {camera_format.video_size, 0, 0});
    write(device, region, "SetROI", {camera_format.col_start, camera_format.col_end,
                                    camera_format.row_start, camera_format.row_end});
    write(device, flicker, "Disable flicker correction");
    write(device, sensor_rate, "SetSensorFPS (7.5 Hz sensor)", {2, 1});
    write(device, colour, "SetColourParams", {50, 60, 60});
    set_lamp(device, lamp);
}

void clear_button(winusb::Device& device)
{
    write(device, write_micro_port, "Clear snapshot latch", {3, 0xdf, 0xdf, 0});
    write(device, write_micro_port, "Re-arm snapshot latch", {3, 0xff, 0xff, 0});
}

void report(const SessionOptions& options, SessionState state, std::string text)
{
    if (options.on_status) {
        options.on_status(state, std::move(text));
    }
}

winusb::DeviceInfo capture_device()
{
    const auto devices = winusb::discover();
    if (devices.empty()) {
        throw std::runtime_error("Intel QX3 (0813:0001) not detected. Check the USB connection.");
    }
    if (devices.size() != 1) {
        throw std::runtime_error("Multiple QX3 units detected. Connect the one you want to use.");
    }
    const auto& device = devices.front();
    if (!device.uses_winusb()) {
        throw std::runtime_error("The QX3 is present but is not bound to WinUSB. Check the setup guide.");
    }
    if (device.paths.empty()) {
        throw std::runtime_error("The QX3 is bound to WinUSB but has no published device interface. Check the setup guide.");
    }
    return device;
}

} // namespace

CameraInfo probe_camera(winusb::Device& device)
{
    const auto version = read(device, firmware_version, "GetCPIAVersion");
    const auto id = read(device, plug_and_play_id, "GetPnPID");
    const auto status = read(device, camera_status, "GetCameraStatus");
    const auto word = [&id](std::size_t offset) {
        return static_cast<std::uint16_t>(id[offset] | (id[offset + 1] << 8));
    };
    return {version[0], version[1], version[2], version[3], word(0), word(2), word(4),
            {status.begin(), status.end()}};
}

void run_session(std::stop_token stop, const std::atomic<Lamp>& lamp, const SessionOptions& options)
{
    CaptureLock lock;
    std::optional<winusb::Device> opened;
    try {
        opened.emplace(capture_device());
    } catch (const winusb::DeviceRemoved&) {
        report(options, SessionState::device_removed, removal_message);
        return;
    }
    auto& device = *opened;
    report(options, SessionState::opened, "QX3 opened through WinUSB.");
    const auto pipe = device.select_iso_pipe();

    SessionMetrics metrics;
    cpia::FrameAssembler assembler;
    Clock::time_point started{};
    bool powered = false;
    bool stream_initialized = false;
    std::exception_ptr failure;
    try {
        if (!stop.stop_requested()) {
            powered = true;
            initialize_power(device);
            auto applied_lamp = lamp.load();
            configure(device, applied_lamp);
            const bool use_gpio = static_cast<bool>(options.on_controls);
            if (use_gpio) {
                clear_button(device);
            }
            report(options, SessionState::configured,
                   "320 x 240, interface " + std::to_string(pipe.interface_number) +
                   " alt " + std::to_string(pipe.alternate_setting) + ", endpoint " +
                   hex(pipe.pipe.address) + ", " + std::to_string(pipe.pipe.maximum_bytes_per_interval) +
                   " bytes/interval, " + std::to_string(pipe.packets_per_request) + " packets/request.");

            if (!stop.stop_requested()) {
                device.start_iso(pipe, [&] {
                    write(device, init_stream, "InitStreamCap", {0, 120});
                    stream_initialized = true;
                    write(device, start_stream, "StartStreamCap");
                });
                started = Clock::now();
                report(options, SessionState::streaming, "Receiving QX3 video.");
            }

            auto last_frame = started;
            auto next_gpio = started;
            bool controls_seen = false;
            bool cradle = false;
            bool button_down = false;
            const cpia::FrameSink publish = [&](cpia::Frame frame) {
                last_frame = Clock::now();
                if (!stop.stop_requested()) {
                    auto image = std::make_shared<const Image>(
                        Image{frame.width, frame.height, cpia::to_bgra(frame)});
                    ++metrics.decoded_frames;
                    if (options.on_frame) {
                        options.on_frame(std::move(image));
                    }
                }
            };
            while (started != Clock::time_point{} && !stop.stop_requested() && !device.was_removed()) {
                const auto now = Clock::now();
                if (options.duration.count() && now - started >= options.duration) {
                    break;
                }
                if (now - last_frame >= 5s) {
                    throw std::runtime_error("No complete QX3 image arrived in 5 seconds. "
                                             "Try reconnecting the microscope and record a diagnostic stream.");
                }
                const auto previous_frames = assembler.stats().frames;
                device.read_iso(50ms, [&](const winusb::IsoPacket& packet) {
                    ++metrics.packets;
                    metrics.bytes += packet.bytes.size();
                    if (options.on_packet) {
                        options.on_packet(packet);
                    }
                    if (packet.status != 0) {
                        ++metrics.packet_errors;
                        assembler.discontinuity();
                    } else {
                        assembler.feed(packet.bytes, publish);
                    }
                });
                if (stop.stop_requested() || assembler.stats().frames == previous_frames) {
                    continue;
                }
                if (const auto selected = lamp.load(); selected != applied_lamp) {
                    set_lamp(device, selected);
                    applied_lamp = selected;
                }
                if (use_gpio && Clock::now() >= next_gpio) {
                    const auto gpio = read<4>(device, read_micro_ports, "ReadMCPorts");
                    const bool pressed = (gpio[1] & 0x02) == 0;
                    const bool in_cradle = (gpio[2] & 0x40) == 0;
                    if (pressed) {
                        clear_button(device);
                    }
                    const bool new_press = pressed && !button_down;
                    if (new_press || !controls_seen || in_cradle != cradle) {
                        options.on_controls(in_cradle, new_press);
                    }
                    button_down = pressed;
                    controls_seen = true;
                    cradle = in_cradle;
                    next_gpio = Clock::now() + 400ms;
                }
            }
        }
    } catch (...) {
        failure = std::current_exception();
    }

    if (started != Clock::time_point{}) {
        metrics.elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started);
    }
    metrics.received_frames = assembler.stats().frames;
    metrics.malformed_frames = assembler.stats().malformed;
    metrics.discontinuities = assembler.stats().discontinuities;
    metrics.overflows = assembler.stats().overflows;
    if (options.metrics) {
        *options.metrics = metrics;
    }

    bool removal_reported = false;
    const auto removed = [&] {
        if (!removal_reported && device.was_removed()) {
            removal_reported = true;
            report(options, SessionState::device_removed, removal_message);
        }
        return removal_reported;
    };
    if (!removed()) {
        report(options, SessionState::stopping, "Stopping QX3 capture.");
    }
    const auto cleanup = [&failure](auto operation) {
        try {
            operation();
        } catch (...) {
            if (!failure) {
                failure = std::current_exception();
            }
        }
    };
    if (stream_initialized && !removed()) {
        cleanup([&] { write(device, end_stream, "EndStreamCap"); });
    }
    removed();
    cleanup([&] { device.stop_iso(); });
    if (stream_initialized && !removed()) {
        cleanup([&] { write(device, fini_stream, "FiniStreamCap"); });
    }
    if (powered && !removed()) {
        cleanup([&] { set_lamp_gpio(device, Lamp::off); });
    }
    if (powered && !removed()) {
        cleanup([&] { write(device, low_power, "GotoLoPower (stop)"); });
    }

    if (removed()) {
        return;
    }
    if (failure) {
        report(options, SessionState::faulted, "QX3 capture stopped after an error.");
        std::rethrow_exception(failure);
    }
    report(options, SessionState::disconnected, "QX3 capture stopped.");
}

} // namespace qx3
