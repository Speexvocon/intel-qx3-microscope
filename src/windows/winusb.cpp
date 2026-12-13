#include "winusb.hpp"

#include <windows.h>
#include <cfgmgr32.h>
#include <objbase.h>
#include <setupapi.h>
#include <winusb.h>

#include <algorithm>
#include <array>
#include <cwchar>
#include <exception>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>

namespace qx3::winusb {
namespace {

constexpr std::wstring_view qx3_id{L"USB\\VID_0813&PID_0001\\"};
constexpr std::uint16_t qx3_vid = 0x0813;
constexpr std::uint16_t qx3_pid = 0x0001;
constexpr std::uint16_t packets_per_request = 32;
constexpr std::size_t request_count = 4;
constexpr unsigned max_consecutive_missed_requests = 4;
constexpr ULONG scheduling_lead_frames = 20;
constexpr DWORD control_timeout_ms = 1'500;
constexpr DWORD io_completed = WAIT_OBJECT_0 + 1;
constexpr std::uint32_t invalid_packet_range = 0xc0000008; // USBD_STATUS_DATA_OVERRUN
constexpr ULONG untouched_packet = (std::numeric_limits<ULONG>::max)();
constexpr USBD_STATUS untouched_status = static_cast<USBD_STATUS>(-1);

[[noreturn]] void os_error(const std::string& operation, DWORD error = GetLastError()) {
    throw std::system_error(static_cast<int>(error), std::system_category(),
                            operation + " (Win32 " + std::to_string(error) + ')');
}

struct CloseHandleOnExit {
    void operator()(void* handle) const noexcept { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleOnExit>;

struct FreeWinUsbOnExit {
    void operator()(void* handle) const noexcept { WinUsb_Free(handle); }
};
using UsbHandle = std::unique_ptr<void, FreeWinUsbOnExit>;

struct UnregisterNotification {
    void operator()(HCMNOTIFICATION notification) const noexcept {
        CM_Unregister_Notification(notification);
    }
};
using Notification = std::unique_ptr<std::remove_pointer_t<HCMNOTIFICATION>, UnregisterNotification>;

DWORD CALLBACK device_notification(HCMNOTIFICATION, PVOID removal_event, CM_NOTIFY_ACTION action,
                                   PCM_NOTIFY_EVENT_DATA, DWORD) {
    if (action == CM_NOTIFY_ACTION_DEVICEINSTANCEREMOVED) {
        SetEvent(removal_event);
    }
    return ERROR_SUCCESS;
}

struct DestroyDeviceListOnExit {
    void operator()(void* records) const noexcept { SetupDiDestroyDeviceInfoList(records); }
};

struct CloseRegistryKeyOnExit {
    void operator()(HKEY key) const noexcept { RegCloseKey(key); }
};

std::wstring device_property(HDEVINFO devices, SP_DEVINFO_DATA& record, DWORD property) {
    DWORD bytes = 0;
    if (!SetupDiGetDeviceRegistryPropertyW(devices, &record, property, nullptr, nullptr, 0, &bytes)
        && GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        return {};
    }
    std::wstring value(bytes / sizeof(wchar_t) + 1, L'\0');
    if (!SetupDiGetDeviceRegistryPropertyW(devices, &record, property, nullptr,
                                            reinterpret_cast<PBYTE>(value.data()), bytes, nullptr)) {
        return {};
    }
    value.resize(std::wcslen(value.c_str()));
    return value;
}

void append_interface_paths(GUID guid, DeviceInfo& info) {
    for (int attempt = 0; attempt < 2; ++attempt) {
        ULONG size = 0;
        if (CM_Get_Device_Interface_List_SizeW(&size, &guid, info.instance_id.data(),
                                               CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS
            || size < 2) {
            return;
        }
        std::wstring paths(size, L'\0');
        const auto result = CM_Get_Device_Interface_ListW(&guid, info.instance_id.data(), paths.data(),
                                                           size, CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
        if (result == CR_BUFFER_SMALL) {
            continue;
        }
        if (result != CR_SUCCESS) {
            return;
        }
        for (const wchar_t* path = paths.c_str(); *path; path += std::wcslen(path) + 1) {
            if (std::find(info.paths.begin(), info.paths.end(), path) == info.paths.end()) {
                info.paths.emplace_back(path);
            }
        }
        return;
    }
}

void discover_interfaces(HDEVINFO devices, SP_DEVINFO_DATA& record, DeviceInfo& info) {
    const auto key = SetupDiOpenDevRegKey(devices, &record, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_QUERY_VALUE);
    if (key == INVALID_HANDLE_VALUE) {
        return;
    }
    const std::unique_ptr<std::remove_pointer_t<HKEY>, CloseRegistryKeyOnExit> close_key(key);
    for (const auto* name : {L"DeviceInterfaceGUIDs", L"DeviceInterfaceGUID"}) {
        constexpr DWORD string_types = RRF_RT_REG_SZ | RRF_RT_REG_MULTI_SZ;
        DWORD bytes = 0;
        if (RegGetValueW(key, nullptr, name, string_types, nullptr, nullptr, &bytes) != ERROR_SUCCESS) {
            continue;
        }
        std::wstring values(bytes / sizeof(wchar_t) + 2, L'\0');
        if (RegGetValueW(key, nullptr, name, string_types, nullptr, values.data(), &bytes) != ERROR_SUCCESS) {
            continue;
        }
        for (const wchar_t* value = values.c_str(); *value; value += std::wcslen(value) + 1) {
            GUID guid{};
            if (SUCCEEDED(IIDFromString(value, &guid))) {
                append_interface_paths(guid, info);
            }
        }
    }
}

Handle make_event() {
    Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event) {
        os_error("CreateEvent for WinUSB transfer");
    }
    return event;
}

bool is_iso_in(const Pipe& pipe) {
    return pipe.type == PipeType::isochronous && (pipe.address & 0x80) != 0;
}

bool offers_bandwidth(const Pipe& pipe) {
    return is_iso_in(pipe) && pipe.maximum_bytes_per_interval != 0;
}

struct Slot {
    Slot(std::size_t size) : buffer(size), event(make_event()) {}

    std::vector<std::uint8_t> buffer;
    Handle event;
    OVERLAPPED overlap{};
    std::array<USBD_ISO_PACKET_DESCRIPTOR, packets_per_request> packets{};
    WINUSB_ISOCH_BUFFER_HANDLE registration{};
    std::optional<ULONG> scheduled_frame;
    ULONG frame_number{};
    bool pending{};
};

std::string describe_control(std::uint8_t request, std::uint16_t value, std::uint16_t index) {
    std::ostringstream out;
    out << std::hex << "CPiA USB control 0x" << static_cast<unsigned>(request)
        << " (wValue=0x" << value << ", wIndex=0x" << index << ')';
    return out.str();
}

std::string describe_iso_completion(std::size_t index, const Slot& slot) {
    std::ostringstream out;
    out << "Complete QX3 USB isochronous read in slot " << index;
    if (slot.scheduled_frame) {
        out << " at frame " << *slot.scheduled_frame;
    }
    out << " [offset/length/status:";
    for (const auto& packet : slot.packets) {
        if (packet.Offset == untouched_packet && packet.Length == untouched_packet
            && packet.Status == untouched_status) {
            out << " -";
        } else {
            out << ' ' << packet.Offset << '/' << packet.Length << "/0x" << std::hex << packet.Status << std::dec;
        }
    }
    out << ']';
    return out.str();
}

bool is_empty_missed_request(DWORD error, const Slot& slot) {
    if (!slot.scheduled_frame || (error != ERROR_GEN_FAILURE && error != ERROR_INVALID_PARAMETER)) {
        return false;
    }
    bool missed_frame = false;
    for (const auto& packet : slot.packets) {
        if (packet.Length != 0) {
            return false;
        }
        switch (packet.Status) {
        case USBD_STATUS_SUCCESS:
            break;
        case USBD_STATUS_ISO_NOT_ACCESSED_BY_HW:
        case USBD_STATUS_ISO_NA_LATE_USBPORT:
        case USBD_STATUS_ISO_NOT_ACCESSED_LATE:
            missed_frame = true;
            break;
        default:
            return false;
        }
    }
    return missed_frame;
}

} // namespace

bool DeviceInfo::uses_winusb() const {
    return _wcsicmp(service.c_str(), L"WinUSB") == 0;
}

std::vector<DeviceInfo> discover() {
    const auto devices = SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (devices == INVALID_HANDLE_VALUE) {
        os_error("Enumerate connected USB devices");
    }
    const std::unique_ptr<void, DestroyDeviceListOnExit> destroy_list(devices);
    std::vector<DeviceInfo> result;
    for (DWORD i = 0;; ++i) {
        SP_DEVINFO_DATA record{};
        record.cbSize = sizeof(record);
        if (!SetupDiEnumDeviceInfo(devices, i, &record)) {
            const auto error = GetLastError();
            if (error == ERROR_NO_MORE_ITEMS) {
                return result;
            }
            os_error("Read a connected USB device record", error);
        }

        wchar_t instance[MAX_DEVICE_ID_LEN]{};
        if (!SetupDiGetDeviceInstanceIdW(devices, &record, instance, MAX_DEVICE_ID_LEN, nullptr)
            || _wcsnicmp(instance, qx3_id.data(), qx3_id.size()) != 0) {
            continue;
        }

        DeviceInfo info;
        info.instance_id = instance;
        info.description = device_property(devices, record, SPDRP_FRIENDLYNAME);
        if (info.description.empty()) {
            info.description = device_property(devices, record, SPDRP_DEVICEDESC);
        }
        info.service = device_property(devices, record, SPDRP_SERVICE);
        ULONG status = 0;
        CM_Get_DevNode_Status(&status, &info.problem_code, record.DevInst, 0);
        if (info.uses_winusb()) {
            discover_interfaces(devices, record, info);
        }
        result.push_back(std::move(info));
    }
}

class Device::Impl {
public:
    explicit Impl(const DeviceInfo& info);
    ~Impl();

    void read_descriptors();
    IsoPipe candidate() const;
    void submit(Slot& slot, bool continuous);
    void drain(OVERLAPPED& overlap) const noexcept;
    void stop_iso();
    bool was_removed() const noexcept;
    bool confirm_removal(DWORD error) noexcept;
    [[noreturn]] void io_error(const std::string& operation, DWORD error = GetLastError());
    DWORD wait_for_io(HANDLE event, DWORD timeout) const noexcept;

    std::wstring instance_id;
    Handle removal_event = make_event();
    Notification removal_notification;
    Handle file;
    std::vector<UsbHandle> handles;
    std::vector<std::uint8_t> interface_numbers;
    UsbDescriptor descriptor;
    std::vector<Interface> interfaces;
    std::uint8_t speed{};

    std::vector<std::unique_ptr<Slot>> slots;
    std::vector<std::uint8_t> completed_buffer;
    std::size_t next_slot{};
    unsigned consecutive_missed_requests{};
    std::uint32_t capacity{};
    WINUSB_INTERFACE_HANDLE active{};
    UCHAR active_address{};
    UCHAR idle_alternate{};
    std::optional<ULONG> next_usb_frame;
    std::chrono::steady_clock::time_point stream_started;
};

Device::Impl::Impl(const DeviceInfo& info) : instance_id(info.instance_id) {
    if (!info.uses_winusb()) {
        throw std::runtime_error("The Intel QX3 is present but its bound driver is not WinUSB.");
    }
    if (info.problem_code != 0) {
        throw std::runtime_error("Windows reports QX3 Device Manager problem code "
                                 + std::to_string(info.problem_code) + '.');
    }
    if (info.paths.empty()) {
        throw std::runtime_error("WinUSB is bound but no QX3 interface is published. Check DeviceInterfaceGUIDs and reconnect the QX3.");
    }

    CM_NOTIFY_FILTER filter{};
    filter.cbSize = sizeof(filter);
    filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEINSTANCE;
    if (!instance_id.empty() && instance_id.size() < std::size(filter.u.DeviceInstance.InstanceId)) {
        std::copy(instance_id.begin(), instance_id.end(), filter.u.DeviceInstance.InstanceId);
        HCMNOTIFICATION notification{};
        if (CM_Register_Notification(&filter, removal_event.get(), device_notification, &notification) == CR_SUCCESS) {
            removal_notification.reset(notification);
        }
    }

    DWORD open_error = ERROR_FILE_NOT_FOUND;
    DWORD init_error = ERROR_SUCCESS;
    for (const auto& path : info.paths) {
        const auto handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            open_error = GetLastError();
            continue;
        }
        file.reset(handle);
        WINUSB_INTERFACE_HANDLE first{};
        if (WinUsb_Initialize(file.get(), &first)) {
            UsbHandle opened(first);
            handles.push_back(std::move(opened));
            break;
        }
        init_error = GetLastError();
        file.reset();
    }
    if (!file) {
        if (init_error != ERROR_SUCCESS) {
            io_error("Initialize WinUSB on the published QX3 interface", init_error);
        }
        io_error("Open the QX3 interface (close other QX3 programs and check the device connection)", open_error);
    }
    try {
        read_descriptors();
    } catch (const std::system_error& error) {
        if (confirm_removal(static_cast<DWORD>(error.code().value()))) {
            throw DeviceRemoved();
        }
        throw;
    }
}

Device::Impl::~Impl() {
    try {
        stop_iso();
    } catch (...) {
        // Outstanding transfers and registrations are released before stop_iso reports an error.
    }
}

bool Device::Impl::was_removed() const noexcept {
    return WaitForSingleObject(removal_event.get(), 0) == WAIT_OBJECT_0;
}

bool Device::Impl::confirm_removal(DWORD error) noexcept {
    if (was_removed()) {
        return true;
    }
    DEVINST instance{};
    if (error == ERROR_DEVICE_NOT_CONNECTED || error == ERROR_NO_SUCH_DEVICE || error == ERROR_DEVICE_REMOVED ||
        (!instance_id.empty() && CM_Locate_DevNodeW(&instance, instance_id.data(), CM_LOCATE_DEVNODE_NORMAL)
                                     == CR_NO_SUCH_DEVNODE)) {
        SetEvent(removal_event.get());
        return true;
    }
    return false;
}

void Device::Impl::io_error(const std::string& operation, DWORD error) {
    if (confirm_removal(error)) {
        throw DeviceRemoved();
    }
    // A failed I/O completion can arrive just before the PnP notification.
    if (removal_notification &&
        (error == ERROR_OPERATION_ABORTED || error == ERROR_GEN_FAILURE || error == ERROR_INVALID_HANDLE) &&
        WaitForSingleObject(removal_event.get(), 150) == WAIT_OBJECT_0) {
        throw DeviceRemoved();
    }
    os_error(operation, error);
}

DWORD Device::Impl::wait_for_io(HANDLE event, DWORD timeout) const noexcept {
    const HANDLE events[]{removal_event.get(), event};
    return WaitForMultipleObjects(static_cast<DWORD>(std::size(events)), events, FALSE, timeout);
}

void Device::Impl::read_descriptors() {
    ULONG bytes = 0;
    USB_DEVICE_DESCRIPTOR device{};
    USB_CONFIGURATION_DESCRIPTOR config{};
    const auto first = handles.front().get();
    if (!WinUsb_GetDescriptor(first, USB_DEVICE_DESCRIPTOR_TYPE, 0, 0, reinterpret_cast<PUCHAR>(&device),
                              sizeof(device), &bytes)) {
        os_error("Read QX3 USB device descriptor");
    }
    if (bytes != sizeof(device) || device.idVendor != qx3_vid || device.idProduct != qx3_pid) {
        throw std::runtime_error("The opened USB interface did not report the original Intel QX3 descriptor.");
    }
    if (device.bNumConfigurations != 1) {
        throw std::runtime_error("The QX3 reports an unexpected number of USB configurations.");
    }
    if (!WinUsb_GetDescriptor(first, USB_CONFIGURATION_DESCRIPTOR_TYPE, 0, 0,
                              reinterpret_cast<PUCHAR>(&config), sizeof(config), &bytes)) {
        os_error("Read QX3 USB configuration descriptor");
    }
    if (bytes != sizeof(config) || config.bNumInterfaces == 0) {
        throw std::runtime_error("The QX3 returned an incomplete USB configuration descriptor.");
    }
    descriptor = {device.idVendor, device.idProduct, device.bcdUSB, device.bcdDevice,
                  config.bConfigurationValue, config.bNumInterfaces, config.wTotalLength,
                  config.bmAttributes, config.MaxPower};

    bytes = sizeof(speed);
    if (!WinUsb_QueryDeviceInformation(first, DEVICE_SPEED, &bytes, &speed)) {
        os_error("Query QX3 USB speed");
    }
    if (bytes != sizeof(speed)) {
        throw std::runtime_error("WinUSB returned an invalid USB speed response.");
    }

    for (unsigned i = 1; i < config.bNumInterfaces; ++i) {
        WINUSB_INTERFACE_HANDLE associated{};
        if (!WinUsb_GetAssociatedInterface(first, static_cast<UCHAR>(i - 1), &associated)) {
            os_error("Open an associated QX3 USB interface");
        }
        UsbHandle opened(associated);
        handles.push_back(std::move(opened));
    }

    for (const auto& handle : handles) {
        for (unsigned i = 0; i <= 255; ++i) {
            USB_INTERFACE_DESCRIPTOR value{};
            const auto index = static_cast<UCHAR>(i);
            if (!WinUsb_QueryInterfaceSettings(handle.get(), index, &value)) {
                const auto error = GetLastError();
                if (i != 0 && error == ERROR_NO_MORE_ITEMS) {
                    break;
                }
                os_error("Read QX3 USB alternate interface setting", error);
            }
            if (i == 0) {
                interface_numbers.push_back(value.bInterfaceNumber);
            }
            Interface setting{value.bInterfaceNumber, value.bAlternateSetting, value.bInterfaceClass,
                              value.bInterfaceSubClass, value.bInterfaceProtocol, {}};
            for (UCHAR ordinal = 0; ordinal < value.bNumEndpoints; ++ordinal) {
                WINUSB_PIPE_INFORMATION_EX pipe{};
                if (!WinUsb_QueryPipeEx(handle.get(), index, ordinal, &pipe)) {
                    os_error("Read QX3 USB pipe description");
                }
                setting.pipes.push_back({pipe.PipeId, static_cast<PipeType>(pipe.PipeType), pipe.Interval,
                                         pipe.MaximumPacketSize, pipe.MaximumBytesPerInterval});
            }
            interfaces.push_back(std::move(setting));
        }
    }
}

IsoPipe Device::Impl::candidate() const {
    // USB 1.x and isochronous support imply full speed even when DEVICE_SPEED
    // reports a different value for the QX3 on a modern USB host controller.
    if (descriptor.usb_version >= 0x0200 && speed != 1) {
        throw std::runtime_error("The opened device reports an unsupported USB speed for QX3 streaming.");
    }
    IsoPipe best;
    for (const auto& setting : interfaces) {
        for (const auto& pipe : setting.pipes) {
            if (offers_bandwidth(pipe) && pipe.interval == 1 && pipe.maximum_bytes_per_interval <= 1023
                && pipe.maximum_bytes_per_interval > best.pipe.maximum_bytes_per_interval) {
                best = {setting.number, setting.alternate_setting, pipe, packets_per_request};
            }
        }
    }
    if (best.packets_per_request == 0) {
        throw std::runtime_error("The QX3 has no usable full-speed isochronous IN endpoint.");
    }
    return best;
}

void Device::Impl::submit(Slot& slot, bool continuous) {
    if (was_removed()) {
        throw DeviceRemoved();
    }
    if (!ResetEvent(slot.event.get())) {
        os_error("Reset the QX3 USB transfer event");
    }
    slot.overlap = {};
    slot.overlap.hEvent = slot.event.get();
    slot.packets.fill({untouched_packet, untouched_packet, untouched_status});
    const auto length = static_cast<ULONG>(slot.buffer.size());
    const auto count = static_cast<ULONG>(slot.packets.size());
    slot.scheduled_frame = next_usb_frame;
    BOOL succeeded;
    if (slot.scheduled_frame) {
        slot.frame_number = *slot.scheduled_frame;
        succeeded = WinUsb_ReadIsochPipe(slot.registration, 0, length, &slot.frame_number,
                                        count, slot.packets.data(), &slot.overlap);
    } else {
        succeeded = WinUsb_ReadIsochPipeAsap(slot.registration, 0, length, continuous,
                                            count, slot.packets.data(), &slot.overlap);
    }
    if (!succeeded) {
        const auto error = GetLastError();
        if (error != ERROR_IO_PENDING) {
            if (slot.scheduled_frame) {
                io_error("Schedule QX3 USB isochronous read at frame " + std::to_string(*slot.scheduled_frame), error);
            }
            io_error(continuous ? "QX3 USB stream lost scheduling continuity; restart capture"
                                : "Submit initial QX3 USB isochronous read", error);
        }
        slot.pending = true;
    }
    if (next_usb_frame) {
        // The returning frame number may use WinUSB's incorrect high-speed
        // geometry. Each packet on this full-speed endpoint occupies one frame.
        *next_usb_frame += count;
    }
}

void Device::Impl::drain(OVERLAPPED& overlap) const noexcept {
    DWORD transferred = 0;
    while (!GetOverlappedResult(file.get(), &overlap, &transferred, TRUE)
           && GetLastError() == ERROR_IO_INCOMPLETE) {
        // Keep the request alive until Windows confirms it has completed.
    }
}

void Device::Impl::stop_iso() {
    if (!active) {
        return;
    }
    bool abort_needed = false;
    for (const auto& slot : slots) {
        if (slot->pending && !CancelIoEx(file.get(), &slot->overlap)) {
            const auto error = GetLastError();
            if (error != ERROR_NOT_FOUND && !confirm_removal(error)) {
                abort_needed = true;
            }
        }
    }
    if (abort_needed && !was_removed()) {
        WinUsb_AbortPipe(active, active_address);
    }
    for (const auto& slot : slots) {
        if (slot->pending) {
            drain(slot->overlap);
            slot->pending = false;
        }
    }
    DWORD unregister_error = ERROR_SUCCESS;
    for (const auto& slot : slots) {
        if (slot->registration && !WinUsb_UnregisterIsochBuffer(slot->registration)) {
            unregister_error = GetLastError();
        }
    }
    DWORD idle_error = ERROR_SUCCESS;
    if (unregister_error != ERROR_SUCCESS) {
        // Release the driver handles before freeing memory that it may still have registered.
        handles.clear();
        file.reset();
    } else if (!was_removed() && !WinUsb_SetCurrentAlternateSetting(active, idle_alternate)) {
        idle_error = GetLastError();
    }
    active = nullptr;
    next_usb_frame.reset();
    slots.clear();
    completed_buffer.clear();
    if (unregister_error != ERROR_SUCCESS && !confirm_removal(unregister_error)) {
        os_error("Unregister QX3 USB buffer; the interface was closed", unregister_error);
    }
    if (idle_error != ERROR_SUCCESS && !confirm_removal(idle_error)) {
        os_error("Return QX3 USB interface to its idle setting", idle_error);
    }
}

Device::Device(const DeviceInfo& info) : impl_(std::make_unique<Impl>(info)) {}
Device::~Device() = default;
const UsbDescriptor& Device::descriptor() const { return impl_->descriptor; }
const std::vector<Interface>& Device::interfaces() const { return impl_->interfaces; }
std::uint8_t Device::device_speed() const { return impl_->speed; }
IsoPipe Device::select_iso_pipe() const { return impl_->candidate(); }
bool Device::was_removed() const noexcept { return impl_->was_removed(); }

std::size_t Device::control(std::uint8_t request_type, std::uint8_t request, std::uint16_t value,
                            std::uint16_t index, std::span<std::uint8_t> payload) {
    if (was_removed()) {
        throw DeviceRemoved();
    }
    if (impl_->handles.empty()) {
        throw std::runtime_error("The QX3 USB interface must be reopened.");
    }
    if (payload.size() > 4096) {
        throw std::invalid_argument("The QX3 control transfer exceeds the WinUSB 4096-byte limit.");
    }
    const WINUSB_SETUP_PACKET packet{request_type, request, value, index, static_cast<USHORT>(payload.size())};
    const auto event = make_event();
    OVERLAPPED overlap{};
    overlap.hEvent = event.get();
    ULONG transferred = 0;
    const auto first = impl_->handles.front().get();
    if (WinUsb_ControlTransfer(first, packet, payload.data(), static_cast<ULONG>(payload.size()),
                              &transferred, &overlap)) {
        return transferred;
    }
    const auto submit_error = GetLastError();
    if (submit_error != ERROR_IO_PENDING) {
        impl_->io_error(describe_control(request, value, index), submit_error);
    }
    const auto wait = impl_->wait_for_io(event.get(), control_timeout_ms);
    if (wait != io_completed) {
        const auto error = wait == WAIT_OBJECT_0 ? ERROR_DEVICE_NOT_CONNECTED
                         : wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError();
        CancelIoEx(impl_->file.get(), &overlap);
        impl_->drain(overlap);
        impl_->io_error(describe_control(request, value, index), error);
    }
    if (!WinUsb_GetOverlappedResult(first, &overlap, &transferred, TRUE)) {
        impl_->io_error(describe_control(request, value, index));
    }
    return transferred;
}

void Device::start_iso(const IsoPipe& requested, const std::function<void()>& before_submit) {
    if (was_removed()) {
        throw DeviceRemoved();
    }
    if (impl_->active || impl_->handles.empty()) {
        throw std::runtime_error("Cannot start QX3 USB reads on an active or closed interface.");
    }
    const auto found = std::find(impl_->interface_numbers.begin(), impl_->interface_numbers.end(),
                                 requested.interface_number);
    if (found == impl_->interface_numbers.end() || !offers_bandwidth(requested.pipe)
        || requested.packets_per_request != packets_per_request || requested.pipe.maximum_bytes_per_interval > 1023) {
        throw std::invalid_argument("Invalid QX3 USB stream descriptor.");
    }
    const auto handle = impl_->handles[static_cast<std::size_t>(found - impl_->interface_numbers.begin())].get();
    UCHAR idle{};
    if (!WinUsb_GetCurrentAlternateSetting(handle, &idle)) {
        impl_->io_error("Query the current QX3 USB alternate setting");
    }
    const auto idle_setting = std::find_if(impl_->interfaces.begin(), impl_->interfaces.end(),
        [&](const Interface& setting) {
            return setting.number == requested.interface_number
                && std::none_of(setting.pipes.begin(), setting.pipes.end(), offers_bandwidth);
        });
    if (idle_setting != impl_->interfaces.end()) {
        idle = idle_setting->alternate_setting;
    }
    if (!WinUsb_SetCurrentAlternateSetting(handle, requested.alternate_setting)) {
        impl_->io_error("Activate QX3 USB alternate setting " + std::to_string(requested.alternate_setting)
                 + " (try connecting directly to a USB port if bandwidth is unavailable)");
    }

    impl_->active = handle;
    impl_->active_address = requested.pipe.address;
    impl_->idle_alternate = idle;
    impl_->capacity = requested.pipe.maximum_bytes_per_interval;
    impl_->next_slot = 0;
    impl_->consecutive_missed_requests = 0;
    try {
        const auto size = static_cast<std::size_t>(impl_->capacity) * packets_per_request;
        impl_->completed_buffer.resize(size);
        for (std::size_t i = 0; i < request_count; ++i) {
            impl_->slots.push_back(std::make_unique<Slot>(size));
            auto& slot = *impl_->slots.back();
            if (!WinUsb_RegisterIsochBuffer(handle, requested.pipe.address, slot.buffer.data(),
                                           static_cast<ULONG>(slot.buffer.size()), &slot.registration)) {
                impl_->io_error("Register QX3 USB isochronous buffer");
            }
        }
        if (before_submit) {
            before_submit();
        }
        if (impl_->speed == 3 && impl_->descriptor.usb_version < 0x0200) {
            // The QX3 is full speed. On some hosts WinUSB reports high speed
            // and its ASAP continuation starts each transfer too early.
            ULONG current{};
            LARGE_INTEGER timestamp{};
            if (!WinUsb_GetCurrentFrameNumber(impl_->handles.front().get(), &current, &timestamp)
                || !WinUsb_GetAdjustedFrameNumber(&current, timestamp)) {
                impl_->io_error("Read the current USB bus frame for QX3 scheduling");
            }
            impl_->next_usb_frame = current + scheduling_lead_frames;
        }
        impl_->stream_started = std::chrono::steady_clock::now();
        for (std::size_t i = 0; i < impl_->slots.size(); ++i) {
            impl_->submit(*impl_->slots[i], i != 0);
        }
    } catch (...) {
        const auto start_error = std::current_exception();
        try {
            impl_->stop_iso();
        } catch (const std::exception& cleanup_error) {
            try {
                std::rethrow_exception(start_error);
            } catch (const std::exception& error) {
                throw std::runtime_error(std::string(error.what()) + " (cleanup: " + cleanup_error.what() + ')');
            }
        }
        std::rethrow_exception(start_error);
    }
}

bool Device::read_iso(std::chrono::milliseconds timeout,
                      const std::function<void(const IsoPacket&)>& consume) {
    if (was_removed()) {
        throw DeviceRemoved();
    }
    if (!impl_->active) {
        throw std::runtime_error("QX3 USB streaming has not started.");
    }
    auto& slot = *impl_->slots[impl_->next_slot];
    if (slot.pending) {
        const auto wait_ms = std::clamp<decltype(timeout.count())>(timeout.count(), 0, INFINITE - 1);
        const auto wait = impl_->wait_for_io(slot.event.get(), static_cast<DWORD>(wait_ms));
        if (wait == WAIT_TIMEOUT) {
            if (!impl_->removal_notification && impl_->confirm_removal(ERROR_TIMEOUT)) {
                throw DeviceRemoved();
            }
            return false;
        }
        if (wait == WAIT_OBJECT_0) {
            throw DeviceRemoved();
        }
        if (wait != io_completed) {
            impl_->io_error("Wait for QX3 USB isochronous read");
        }
        DWORD bytes = 0;
        const BOOL succeeded = WinUsb_GetOverlappedResult(impl_->handles.front().get(), &slot.overlap,
                                                          &bytes, TRUE);
        if (!succeeded) {
            const DWORD error = GetLastError();
            if (error == ERROR_IO_INCOMPLETE) {
                // Leave ownership with Windows until the request is drained.
                impl_->io_error("Wait for completed QX3 USB request", error);
            }
            slot.pending = false;
            if (!is_empty_missed_request(error, slot)) {
                impl_->io_error(describe_iso_completion(impl_->next_slot, slot), error);
            }
            if (++impl_->consecutive_missed_requests > max_consecutive_missed_requests) {
                impl_->io_error("QX3 USB scheduling did not recover after consecutive missed requests. Restart capture. "
                                + describe_iso_completion(impl_->next_slot, slot), error);
            }
        }
        slot.pending = false;
    }

    const auto timestamp = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - impl_->stream_started).count();
    auto packets = slot.packets;
    std::size_t last_end = 0;
    for (auto& packet : packets) {
        const auto offset = static_cast<std::size_t>(packet.Offset);
        const auto length = static_cast<std::size_t>(packet.Length);
        if (packet.Status != 0 || length == 0) {
            continue;
        }
        if (offset < last_end || offset > slot.buffer.size() || length > slot.buffer.size() - offset
            || length > impl_->capacity) {
            packet.Status = invalid_packet_range;
            continue;
        }
        std::copy_n(slot.buffer.data() + offset, length, impl_->completed_buffer.data() + offset);
        last_end = offset + length;
    }
    if (last_end != 0) {
        impl_->consecutive_missed_requests = 0;
    }

    // Requeue before invoking the parser or diagnostics with the completed data.
    impl_->submit(slot, true);
    impl_->next_slot = (impl_->next_slot + 1) % impl_->slots.size();
    const std::span<const std::uint8_t> completed(impl_->completed_buffer);
    for (const auto& packet : packets) {
        std::span<const std::uint8_t> payload;
        if (packet.Status == 0 && packet.Length != 0) {
            payload = completed.subspan(packet.Offset, packet.Length);
        }
        consume({static_cast<std::uint32_t>(packet.Status), static_cast<std::uint64_t>(timestamp), payload,
                 static_cast<std::uint32_t>(packet.Offset), static_cast<std::uint32_t>(packet.Length)});
    }
    return true;
}

void Device::stop_iso() { impl_->stop_iso(); }

} // namespace qx3::winusb
