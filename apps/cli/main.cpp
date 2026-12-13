#include "diagnostics.hpp"

#ifdef QX3_HAVE_WINUSB
#include "session/session.hpp"
#include "windows/winusb.hpp"
#endif

#include <charconv>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

using Path = std::filesystem::path;
using Arguments = std::span<const Path>;

void help()
{
    std::cout << "Intel Play QX3 (0813:0001)\n\n"
                 "  qx3-cli list\n"
                 "  qx3-cli probe\n"
                 "  qx3-cli capture --output <image.bmp> [--lamp off|top|bottom]\n"
                 "  qx3-cli stream --seconds <1-600> [--diagnostics <file.qx3iso>]\n"
                 "                 [--lamp off|top|bottom] [--controls]\n"
                 "  qx3-cli replay <file.qx3iso>\n"
                 "\nDefaults: top lamp, GPIO polling off for the CLI. Recording includes image payloads.\n"
                 "Without WinUSB support, only replay is available.\n";
}

int replay(const Path& path)
{
    const auto result = qx3::diagnostics::replay(path);
    std::cout << "Packets: " << result.packets << "; errors: " << result.packet_errors
              << "; payload bytes: " << result.bytes << "\n"
              << "Received frames: " << result.parser.frames << "; decoded: " << result.decoded
              << "; malformed: " << result.parser.malformed
              << "; discontinuities: " << result.parser.discontinuities
              << "; overflows: " << result.parser.overflows << "\n";
    if (result.incomplete_at_end) {
        std::cout << "Incomplete frames discarded at end of recording: " << result.incomplete_at_end << "\n";
    }
    return result.decoded ? 0 : 1;
}

#ifdef QX3_HAVE_WINUSB
void print_devices(std::span<const qx3::winusb::DeviceInfo> devices)
{
    for (const auto& device : devices) {
        std::wcout << device.description << L" [" << device.instance_id << L"]\n"
                   << L"  Driver service: " << (device.service.empty() ? L"(none)" : device.service)
                   << L"; PnP problem code: " << device.problem_code << L"\n";
        if (!device.uses_winusb()) {
            std::wcout << L"  The QX3 is not bound to WinUSB.\n";
        } else if (device.paths.empty()) {
            std::wcout << L"  WinUSB is bound but its device interface could not be found.\n";
        }
        for (const auto& path : device.paths) {
            std::wcout << L"  Interface: " << path << L"\n";
        }
    }
}

std::string_view pipe_type(qx3::winusb::PipeType type)
{
    switch (type) {
    case qx3::winusb::PipeType::control: return "control";
    case qx3::winusb::PipeType::isochronous: return "isochronous";
    case qx3::winusb::PipeType::bulk: return "bulk";
    case qx3::winusb::PipeType::interrupt: return "interrupt";
    }
    return "unknown";
}

void print_probe(const qx3::winusb::DeviceInfo& info)
{
    if (!info.uses_winusb()) {
        throw std::runtime_error("The QX3 is not bound to WinUSB. See docs/setup-windows.md.");
    }
    if (info.paths.empty()) {
        throw std::runtime_error("The installed driver has no discoverable QX3 interface. See docs/setup-windows.md.");
    }
    qx3::winusb::Device device(info);
    const auto& descriptor = device.descriptor();
    std::wcout << L"USB VID:PID " << std::hex << std::setfill(L'0') << std::setw(4) << descriptor.vendor_id
               << L":" << std::setw(4) << descriptor.product_id << std::setfill(L' ')
               << L"; bcdUSB 0x" << descriptor.usb_version << L"; bcdDevice 0x" << descriptor.device_version
               << std::dec << L"; raw WinUSB DEVICE_SPEED " << +device.device_speed() << L"\n"
               << L"Config " << +descriptor.configuration_value << L"; descriptor bytes "
               << descriptor.configuration_length << L"; interfaces " << +descriptor.interface_count
               << L"; attributes 0x" << std::hex << +descriptor.configuration_attributes
               << std::dec << L"; max bus power " << descriptor.max_power_2ma * 2 << L" mA\n";
    for (const auto& interface : device.interfaces()) {
        std::wcout << L"  Interface " << +interface.number << L" alt " << +interface.alternate_setting
                   << L"; class 0x" << std::hex << +interface.interface_class << L"/" << +interface.subclass
                   << L"/" << +interface.protocol << std::dec << L"\n";
        for (const auto& pipe : interface.pipes) {
            const auto type = pipe_type(pipe.type);
            std::wcout << L"    Pipe 0x" << std::hex << +pipe.address << std::dec << L" "
                       << std::wstring(type.begin(), type.end()) << L"; interval " << +pipe.interval
                       << L"; packet " << pipe.maximum_packet_size << L"; "
                       << pipe.maximum_bytes_per_interval << L" bytes/interval\n";
        }
    }
    const auto iso = device.select_iso_pipe();
    std::wcout << L"Selected interface " << +iso.interface_number << L" alt " << +iso.alternate_setting
               << L" pipe 0x" << std::hex << +iso.pipe.address << std::dec
               << L"; " << iso.packets_per_request << L" packets/request\n";
    const auto camera = qx3::probe_camera(device);
    std::wcout << L"CPiA firmware " << +camera.firmware_major << L"." << std::setfill(L'0')
               << std::setw(2) << +camera.firmware_minor << std::setfill(L' ')
               << L"; controller " << +camera.controller_major << L"." << +camera.controller_minor
               << L"; CPiA PnP " << std::hex << std::setfill(L'0') << std::setw(4) << camera.vendor
               << L":" << std::setw(4) << camera.product << std::setfill(L' ')
               << L" revision 0x" << camera.device_revision << L"\nStatus bytes:";
    for (const auto value : camera.status) {
        std::wcout << L" " << std::setfill(L'0') << std::setw(2) << +value;
    }
    std::wcout << std::dec << std::setfill(L' ') << L"\n";
}

struct CaptureArgs {
    Path destination;
    int seconds{};
    qx3::Lamp lamp{qx3::Lamp::top};
    bool controls{};
};

CaptureArgs parse_capture_arguments(Arguments arguments, bool still)
{
    CaptureArgs parsed;
    bool lamp_seen = false;
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        const auto option = arguments[i].string();
        if (option == "--controls" && !still && !parsed.controls) {
            parsed.controls = true;
            continue;
        }
        if (i + 1 == arguments.size()) {
            throw std::invalid_argument("Missing value or unexpected option " + option);
        }
        const auto& value = arguments[++i];
        if (option == "--lamp" && !lamp_seen) {
            if (value == "off") {
                parsed.lamp = qx3::Lamp::off;
            } else if (value == "bottom") {
                parsed.lamp = qx3::Lamp::bottom;
            } else if (value != "top") {
                throw std::invalid_argument("--lamp must be off, top, or bottom.");
            }
            lamp_seen = true;
        } else if (option == (still ? "--output" : "--diagnostics") &&
                   parsed.destination.empty() && !value.empty()) {
            parsed.destination = value;
        } else if (option == "--seconds" && !still && parsed.seconds == 0) {
            const auto number = value.string();
            const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), parsed.seconds);
            if (error != std::errc{} || end != number.data() + number.size() || parsed.seconds < 1 ||
                parsed.seconds > 600) {
                throw std::invalid_argument("--seconds must be a whole number from 1 to 600.");
            }
        } else {
            throw std::invalid_argument("Unexpected or repeated option " + option);
        }
    }
    if ((still && parsed.destination.empty()) || (!still && parsed.seconds == 0)) {
        throw std::invalid_argument(still ? "capture requires --output." : "stream requires --seconds.");
    }
    if (!parsed.destination.empty() && std::filesystem::exists(parsed.destination)) {
        throw std::runtime_error("Output already exists. Choose a different filename.");
    }
    return parsed;
}

int acquire(const CaptureArgs& args, bool still)
{
    std::atomic<qx3::Lamp> lamp{args.lamp};
    std::stop_source stop;
    std::shared_ptr<const qx3::Image> image;
    std::unique_ptr<qx3::diagnostics::Recording> recording;
    qx3::SessionMetrics metrics;
    bool device_removed = false;
    qx3::SessionOptions options;
    options.duration = std::chrono::seconds(still ? 6 : args.seconds);
    options.metrics = &metrics;
    options.on_status = [&](qx3::SessionState state, const std::string& status) {
        device_removed |= state == qx3::SessionState::device_removed;
        std::cout << status << '\n' << std::flush;
    };
    if (args.controls) {
        options.on_controls = [](bool cradle, bool snapshot) {
            std::cout << "Cradle: " << (cradle ? "in" : "out")
                      << (snapshot ? "; snapshot button pressed" : "") << '\n';
        };
    }
    if (still) {
        options.on_frame = [&](std::shared_ptr<const qx3::Image> frame) {
            image = std::move(frame);
            stop.request_stop();
        };
    } else if (!args.destination.empty()) {
        recording = std::make_unique<qx3::diagnostics::Recording>();
        options.on_packet = [&](const qx3::winusb::IsoPacket& packet) {
            recording->append(packet.timestamp_us, packet.status, packet.wire_length, packet.bytes);
        };
    }

    std::exception_ptr failure;
    try {
        qx3::run_session(stop.get_token(), lamp, options);
    } catch (...) {
        failure = std::current_exception();
    }
    if (recording) {
        qx3::write_new_file(args.destination, recording->bytes());
        std::cout << "Diagnostic file saved (" << recording->bytes().size() << " bytes)."
                  << (recording->reached_limit() ? " Packet recording reached the 64 MiB limit." : "") << '\n';
    }
    bool saved = false;
    if (image) {
        qx3::save_bmp(args.destination, *image);
        saved = true;
        std::cout << "Saved a " << image->width << " x " << image->height << " BMP.\n";
    }
    const double fps = metrics.elapsed.count() > 0 ?
                           metrics.decoded_frames * 1000.0 / metrics.elapsed.count() : 0.0;
    std::cout << "Elapsed: " << metrics.elapsed.count() << " ms; packets: " << metrics.packets
              << "; errors: " << metrics.packet_errors << "; payload bytes: " << metrics.bytes << "\n"
              << "Received frames: " << metrics.received_frames << "; decoded: " << metrics.decoded_frames
              << "; malformed: " << metrics.malformed_frames << "; discontinuities: " << metrics.discontinuities
              << "; overflows: " << metrics.overflows << "; saved: " << static_cast<int>(saved)
              << "; decoded FPS: " << std::fixed << std::setprecision(2) << fps << "\n";
    if (failure) {
        std::rethrow_exception(failure);
    }
    if (device_removed) {
        return still && saved ? 0 : 1;
    }
    if (!metrics.decoded_frames) {
        throw std::runtime_error("No complete image arrived during the requested capture.");
    }
    return 0;
}
#endif

int run(Arguments arguments)
{
    if (arguments.empty() || (arguments.size() == 1 && arguments.front() == "--help")) {
        help();
        return 0;
    }
    const auto command = arguments.front();
    if (command == "replay" && arguments.size() == 2) {
        return replay(arguments[1]);
    }
#ifdef QX3_HAVE_WINUSB
    if ((command == "list" || command == "probe") && arguments.size() == 1) {
        const auto devices = qx3::winusb::discover();
        if (devices.empty()) {
            throw std::runtime_error("No Intel QX3 (0813:0001) is present. Check the USB connection.");
        }
        print_devices(devices);
        if (command == "probe") {
            for (const auto& device : devices) {
                print_probe(device);
            }
        }
        return 0;
    }
    if (command == "capture" || command == "stream") {
        const bool still = command == "capture";
        return acquire(parse_capture_arguments(arguments.subspan(1), still), still);
    }
#endif
    throw std::invalid_argument("Unrecognized command or arguments. Run qx3-cli --help.");
}

} // namespace

#ifdef QX3_HAVE_WINUSB
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    try {
        const std::vector<Path> arguments(argv + 1, argv + argc);
        return run(arguments);
    } catch (const std::invalid_argument& error) {
        std::cerr << "Usage error: " << error.what() << '\n';
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "QX3 error: " << error.what() << '\n';
        return 1;
    }
}
