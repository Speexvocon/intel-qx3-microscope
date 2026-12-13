#include "session/session.hpp"

#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cwchar>
#include <exception>
#include <filesystem>
#include <iomanip>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#ifdef _MSC_VER
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#endif

namespace {

constexpr wchar_t window_class[] = L"Qx3RevivalViewer";
constexpr UINT_PTR update_timer = 1;
constexpr int start_id = 100;
constexpr int stop_id = 101;
constexpr int lamp_id = 102;
constexpr int snapshot_id = 103;
constexpr int preview_id = 104;
using Clock = std::chrono::steady_clock;

std::wstring wide(const std::string& text)
{
    if (text.empty()) {
        return {};
    }

    const auto length = static_cast<int>(text.size());
    UINT code_page = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    int count = MultiByteToWideChar(code_page, flags, text.data(), length, nullptr, 0);
    if (count == 0) {
        code_page = CP_ACP;
        flags = 0;
        count = MultiByteToWideChar(code_page, flags, text.data(), length, nullptr, 0);
    }

    std::wstring converted(static_cast<std::size_t>(count), L'\0');
    if (count != 0) {
        MultiByteToWideChar(code_page, flags, text.data(), length, converted.data(), count);
    }
    return converted;
}

std::wstring snapshot_name()
{
    SYSTEMTIME time{};
    GetLocalTime(&time);
    std::array<wchar_t, 48> name{};
    std::swprintf(name.data(), name.size(), L"qx3-%04u%02u%02u-%02u%02u%02u-%03u.bmp",
                  static_cast<unsigned>(time.wYear), static_cast<unsigned>(time.wMonth),
                  static_cast<unsigned>(time.wDay), static_cast<unsigned>(time.wHour),
                  static_cast<unsigned>(time.wMinute), static_cast<unsigned>(time.wSecond),
                  static_cast<unsigned>(time.wMilliseconds));
    return name.data();
}

std::filesystem::path pictures_folder()
{
    std::array<wchar_t, MAX_PATH> path{};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_MYPICTURES, nullptr, SHGFP_TYPE_CURRENT, path.data()))) {
        return {};
    }
    return path.data();
}

struct CaptureUpdate {
    qx3::SessionState state = qx3::SessionState::disconnected;
    std::string message = "Connect the microscope, then start preview.";
    std::shared_ptr<const qx3::Image> image;
    std::uint64_t frame_count = 0;
    std::optional<bool> in_cradle;
    bool snapshot_pending = false;
    bool done = false;
};

class Viewer {
public:
    ~Viewer()
    {
        capture_worker_.request_stop();
        if (font_) {
            DeleteObject(font_);
        }
    }

    void set_dpi(int dpi)
    {
        dpi_ = dpi;
    }

    int scale(int logical) const
    {
        return MulDiv(logical, dpi_, USER_DEFAULT_SCREEN_DPI);
    }

    static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
    {
        auto* self = reinterpret_cast<Viewer*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
            self = static_cast<Viewer*>(create->lpCreateParams);
            self->window_ = window;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) {
            return DefWindowProcW(window, message, wparam, lparam);
        }

        try {
            return self->handle(message, wparam, lparam);
        } catch (const std::exception& error) {
            const auto description = wide(error.what());
            if (message == WM_CREATE) {
                MessageBoxW(window, description.c_str(), L"QX3 viewer", MB_OK | MB_ICONERROR);
                return -1;
            }
            SetWindowTextW(self->save_status_, description.c_str());
            return 0;
        }
    }

private:
    LRESULT handle(UINT message, WPARAM wparam, LPARAM lparam)
    {
        switch (message) {
        case WM_CREATE:
            create_controls();
            return 0;
        case WM_SIZE:
            layout();
            return 0;
        case WM_GETMINMAXINFO: {
            auto* limits = reinterpret_cast<MINMAXINFO*>(lparam);
            limits->ptMinTrackSize = {scale(590), scale(450)};
            return 0;
        }
        case WM_COMMAND:
            command(LOWORD(wparam), HIWORD(wparam));
            return 0;
        case WM_TIMER:
            if (wparam == update_timer) {
                poll();
            }
            return 0;
        case WM_DRAWITEM: {
            const auto& draw = *reinterpret_cast<const DRAWITEMSTRUCT*>(lparam);
            if (draw.CtlID == preview_id) {
                draw_preview(draw.hDC, draw.rcItem);
                return TRUE;
            }
            break;
        }
        case WM_CLOSE:
            closing_ = true;
            stop_capture();
            poll();
            return 0;
        case WM_DESTROY:
            KillTimer(window_, update_timer);
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(window_, message, wparam, lparam);
    }

    HWND create_control(const wchar_t* type, const wchar_t* text, DWORD style, int id = 0)
    {
        const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(window_, GWLP_HINSTANCE));
        const auto menu = reinterpret_cast<HMENU>(static_cast<INT_PTR>(id));
        HWND control = CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style,
                                       0, 0, 0, 0, window_, menu, instance, nullptr);
        if (!control) {
            throw std::runtime_error("Could not create a QX3 viewer control.");
        }
        const auto font = font_ ? font_ : GetStockObject(DEFAULT_GUI_FONT);
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
        return control;
    }

    void create_controls()
    {
        NONCLIENTMETRICSW metrics{};
        metrics.cbSize = sizeof(metrics);
        if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0)) {
            font_ = CreateFontIndirectW(&metrics.lfMessageFont);
        }

        start_ = create_control(L"BUTTON", L"Start &preview", WS_TABSTOP, start_id);
        stop_ = create_control(L"BUTTON", L"S&top", WS_TABSTOP, stop_id);
        lamp_label_ = create_control(L"STATIC", L"&Light", SS_CENTERIMAGE);
        lamp_control_ = create_control(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, lamp_id);
        for (const auto* label : {L"Off", L"Top", L"Bottom"}) {
            SendMessageW(lamp_control_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
        }
        SendMessageW(lamp_control_, CB_SETCURSEL, 1, 0);
        snapshot_ = create_control(L"BUTTON", L"Save &snapshot", WS_TABSTOP, snapshot_id);
        connection_ = create_control(L"STATIC", L"", SS_LEFT | SS_NOPREFIX);
        preview_ = create_control(L"STATIC", L"", SS_OWNERDRAW, preview_id);
        metrics_ = create_control(L"STATIC", L"", SS_LEFT | SS_NOPREFIX);
        save_status_ = create_control(L"STATIC", L"", SS_LEFT | SS_NOPREFIX);
        if (!SetTimer(window_, update_timer, 33, nullptr)) {
            throw std::runtime_error("Could not start the QX3 viewer update timer.");
        }
        layout();
        poll();
    }

    void layout()
    {
        if (!preview_) {
            return;
        }

        RECT area{};
        GetClientRect(window_, &area);
        const int width = static_cast<int>(area.right);
        const int height = static_cast<int>(area.bottom);
        const int margin = scale(16);
        const int row = scale(28);
        const int content_width = (std::max)(0, width - 2 * margin);
        const int status_extra = show_diagnostics_ ? 25 : 0;

        MoveWindow(start_, margin, margin, scale(114), row, TRUE);
        MoveWindow(stop_, scale(138), margin, scale(72), row, TRUE);
        MoveWindow(lamp_label_, scale(228), margin, scale(41), row, TRUE);
        MoveWindow(lamp_control_, scale(270), margin, scale(110), scale(136), TRUE);
        MoveWindow(snapshot_, width - margin - scale(132), margin, scale(132), row, TRUE);
        MoveWindow(connection_, margin, scale(57), content_width, scale(39 + status_extra), TRUE);
        MoveWindow(preview_, margin, scale(103 + status_extra), content_width,
                   (std::max)(0, height - scale(177 + status_extra)), TRUE);
        MoveWindow(metrics_, margin, height - scale(65), content_width, scale(22), TRUE);
        MoveWindow(save_status_, margin, height - scale(39), content_width, scale(30), TRUE);
    }

    void command(int id, int notification)
    {
        if (closing_) {
            return;
        }
        if (id == lamp_id && notification == CBN_SELCHANGE) {
            constexpr std::array lamps{qx3::Lamp::off, qx3::Lamp::top, qx3::Lamp::bottom};
            const auto index = SendMessageW(lamp_control_, CB_GETCURSEL, 0, 0);
            if (index >= 0 && index < static_cast<LRESULT>(lamps.size())) {
                lamp_.store(lamps[static_cast<std::size_t>(index)]);
            }
            return;
        }
        if (notification != BN_CLICKED) {
            return;
        }

        switch (id) {
        case start_id:
            start_capture();
            break;
        case stop_id:
            stop_capture();
            break;
        case snapshot_id:
            choose_snapshot();
            break;
        }
    }

    void start_capture()
    {
        if (capture_worker_.joinable()) {
            return;
        }

        {
            std::scoped_lock lock(capture_mutex_);
            capture_ = {};
            capture_.message = "Connecting to the Intel Play QX3...";
        }

        preview_image_.reset();
        painted_image_.reset();
        displayed_count_ = 0;
        previous_frame_count_ = 0;
        rate_ = 0;
        rate_time_ = Clock::now();
        stopping_ = false;
        InvalidateRect(preview_, nullptr, FALSE);
        capture_worker_ = std::jthread([this](std::stop_token stop) {
            try {
                qx3::SessionOptions options{};
                options.on_status = [this](qx3::SessionState state, std::string message) {
                    std::scoped_lock lock(capture_mutex_);
                    if (capture_.state != qx3::SessionState::device_removed) {
                        capture_.state = state;
                        capture_.message = std::move(message);
                    }
                };
                options.on_frame = [this](std::shared_ptr<const qx3::Image> image) {
                    std::scoped_lock lock(capture_mutex_);
                    capture_.image = std::move(image);
                    ++capture_.frame_count;
                };
                options.on_controls = [this](bool in_cradle, bool snapshot_pressed) {
                    std::scoped_lock lock(capture_mutex_);
                    capture_.in_cradle = in_cradle;
                    capture_.snapshot_pending |= snapshot_pressed;
                };
                qx3::run_session(stop, lamp_, options);
                std::scoped_lock lock(capture_mutex_);
                if (capture_.state != qx3::SessionState::device_removed) {
                    capture_.state = qx3::SessionState::disconnected;
                    capture_.message = "Preview stopped. Press Start to reconnect.";
                }
                capture_.done = true;
            } catch (const std::exception& error) {
                std::scoped_lock lock(capture_mutex_);
                if (capture_.state != qx3::SessionState::device_removed) {
                    capture_.state = qx3::SessionState::faulted;
                    capture_.message = error.what();
                }
                capture_.done = true;
            }
        });
        poll();
    }

    void stop_capture()
    {
        if (capture_worker_.joinable()) {
            stopping_ = true;
            capture_worker_.request_stop();
        }
    }

    static BOOL CALLBACK close_snapshot_popup(HWND popup, LPARAM owner)
    {
        const auto viewer = reinterpret_cast<HWND>(owner);
        if (popup != viewer && GetAncestor(popup, GA_ROOTOWNER) == viewer &&
            IsWindowVisible(popup) && IsWindowEnabled(popup)) {
            PostMessageW(popup, WM_CLOSE, 0, 0);
        }
        return TRUE;
    }

    void poll()
    {
        CaptureUpdate capture;
        {
            std::scoped_lock lock(capture_mutex_);
            capture = capture_;
        }

        const bool removed = capture.state == qx3::SessionState::device_removed;
        if (removed) {
            if (!removal_close_at_) {
                closing_ = true;
                removal_close_at_ = Clock::now() + std::chrono::milliseconds(750);
                const auto reason = wide(capture.message) + L"\n";
                OutputDebugStringW(reason.c_str());
            }
            if (choosing_snapshot_) {
                EnumThreadWindows(GetCurrentThreadId(), close_snapshot_popup,
                                  reinterpret_cast<LPARAM>(window_));
            }
        }

        if (capture.done && capture_worker_.joinable()) {
            capture_worker_.join();
            stopping_ = false;
            if (capture.state == qx3::SessionState::faulted) {
                const auto error = wide(capture.message) + L"\n";
                OutputDebugStringW(error.c_str());
            }
            const auto counts = L"QX3 viewer decoded " + std::to_wstring(capture.frame_count) +
                                L" frames and displayed " + std::to_wstring(displayed_count_) + L".\n";
            OutputDebugStringW(counts.c_str());
        }

        if (writer_.joinable() && write_done_.load(std::memory_order_acquire)) {
            writer_.join();
            if (write_saved_) {
                ++saved_count_;
                const auto counts = L"QX3 viewer saved " + std::to_wstring(saved_count_) + L" snapshots.\n";
                OutputDebugStringW(counts.c_str());
            }
            SetWindowTextW(save_status_, write_status_.c_str());
        }

        auto next_status = stopping_ && !removed ? L"Stopping preview..." : wide(capture.message);
        const bool faulted = !stopping_ && capture.state == qx3::SessionState::faulted;
        if (faulted) {
            const auto cleanup = next_status.find(L" (cleanup:");
            if (cleanup != std::wstring::npos) {
                next_status.resize(cleanup);
            }
            next_status += L"\r\nRecord details with qx3-cli stream --seconds 10 --diagnostics capture.qx3iso";
        }
        if (show_diagnostics_ != faulted) {
            show_diagnostics_ = faulted;
            layout();
        }
        if (next_status != connection_text_) {
            connection_text_ = next_status;
            SetWindowTextW(connection_, connection_text_.c_str());
        }

        if (preview_image_ != capture.image) {
            preview_image_ = capture.image;
            InvalidateRect(preview_, nullptr, FALSE);
        }

        update_metrics(capture);
        if (!closing_ && !choosing_snapshot_ && capture.snapshot_pending && painted_image_ &&
            !writer_.joinable()) {
            {
                std::scoped_lock lock(capture_mutex_);
                capture_.snapshot_pending = false;
            }
            const auto folder = snapshot_folder_.empty() ? pictures_folder() : snapshot_folder_;
            if (folder.empty()) {
                SetWindowTextW(save_status_, L"Pictures folder unavailable. Choose a folder with Save snapshot.");
            } else {
                save_snapshot(folder / snapshot_name(), painted_image_);
            }
        }

        const bool active = capture_worker_.joinable();
        EnableWindow(start_, !closing_ && !active);
        EnableWindow(stop_, !closing_ && active && !stopping_);
        EnableWindow(lamp_control_, !closing_ && !stopping_);
        EnableWindow(snapshot_, !closing_ && painted_image_ && !writer_.joinable());

        if (closing_ && !choosing_snapshot_ && !active && !writer_.joinable() &&
            (!removal_close_at_ || Clock::now() >= *removal_close_at_)) {
            DestroyWindow(window_);
        }
    }

    void update_metrics(const CaptureUpdate& capture)
    {
        const auto now = Clock::now();
        const double elapsed = std::chrono::duration<double>(now - rate_time_).count();
        if (elapsed >= 0.75) {
            rate_ = static_cast<double>(capture.frame_count - previous_frame_count_) / elapsed;
            previous_frame_count_ = capture.frame_count;
            rate_time_ = now;
        }

        std::wostringstream text;
        if (painted_image_) {
            text << painted_image_->width << L" \u00d7 " << painted_image_->height << L" pixels";
            if (capture.state == qx3::SessionState::streaming && capture_worker_.joinable()) {
                text << L"   " << std::fixed << std::setprecision(1) << rate_ << L" frames/s";
            }
        }
        if (capture.in_cradle && capture_worker_.joinable()) {
            if (painted_image_) {
                text << L"   ";
            }
            text << (*capture.in_cradle ? L"In cradle" : L"Out of cradle");
        }

        const auto next_text = text.str();
        if (next_text != metrics_text_) {
            metrics_text_ = next_text;
            SetWindowTextW(metrics_, metrics_text_.c_str());
        }
    }

    void draw_preview(HDC dc, RECT target)
    {
        const auto background = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
        if (!preview_image_) {
            FillRect(dc, &target, background);
            const wchar_t* hint = capture_worker_.joinable() ? L"Waiting for a frame" : L"No preview";
            SetTextColor(dc, RGB(220, 220, 220));
            SetBkMode(dc, TRANSPARENT);
            DrawTextW(dc, hint, -1, &target, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            return;
        }

        const auto& image = *preview_image_;
        const auto source_width = static_cast<int>(image.width);
        const auto source_height = static_cast<int>(image.height);
        const int target_width = target.right - target.left;
        const int target_height = target.bottom - target.top;
        if (source_width <= 0 || source_height <= 0 || target_width <= 0 || target_height <= 0) {
            return;
        }

        const auto ratio = (std::min)(static_cast<double>(target_width) / source_width,
                                      static_cast<double>(target_height) / source_height);
        const int width = (std::max)(1, static_cast<int>(source_width * ratio));
        const int height = (std::max)(1, static_cast<int>(source_height * ratio));
        const int x = target.left + (target_width - width) / 2;
        const int y = target.top + (target_height - height) / 2;
        const int original_dc = SaveDC(dc);
        if (original_dc) {
            ExcludeClipRect(dc, x, y, x + width, y + height);
            FillRect(dc, &target, background);
            RestoreDC(dc, original_dc);
        }

        BITMAPINFO bitmap{};
        bitmap.bmiHeader.biSize = sizeof(bitmap.bmiHeader);
        bitmap.bmiHeader.biWidth = source_width;
        bitmap.bmiHeader.biHeight = -source_height;
        bitmap.bmiHeader.biPlanes = 1;
        bitmap.bmiHeader.biBitCount = 32;
        bitmap.bmiHeader.biCompression = BI_RGB;
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        const auto result = StretchDIBits(dc, x, y, width, height, 0, 0, source_width, source_height,
                                          image.bgra.data(), &bitmap, DIB_RGB_COLORS, SRCCOPY);
        if (result != 0 && result != static_cast<int>(GDI_ERROR) && painted_image_ != preview_image_) {
            painted_image_ = preview_image_;
            ++displayed_count_;
        }
    }

    void choose_snapshot()
    {
        const auto frame = painted_image_;
        if (!frame || writer_.joinable()) {
            return;
        }

        std::array<wchar_t, 32768> filename{};
        const auto basename = snapshot_name();
        std::copy(basename.begin(), basename.end(), filename.begin());
        const auto folder = snapshot_folder_.empty() ? pictures_folder() : snapshot_folder_;
        OPENFILENAMEW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = window_;
        dialog.lpstrFilter = L"Bitmap image (*.bmp)\0*.bmp\0";
        dialog.lpstrFile = filename.data();
        dialog.nMaxFile = static_cast<DWORD>(filename.size());
        dialog.lpstrInitialDir = folder.empty() ? nullptr : folder.c_str();
        dialog.lpstrDefExt = L"bmp";
        dialog.lpstrTitle = L"Save QX3 snapshot";
        dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST;
        choosing_snapshot_ = true;
        const BOOL selected = GetSaveFileNameW(&dialog);
        choosing_snapshot_ = false;
        if (selected) {
            if (closing_) {
                return;
            }
            const std::filesystem::path output(filename.data());
            const auto extension = output.extension();
            if (CompareStringOrdinal(extension.c_str(), -1, L".bmp", -1, TRUE) != CSTR_EQUAL) {
                SetWindowTextW(save_status_, L"Choose a .bmp filename for the snapshot.");
                return;
            }
            snapshot_folder_ = output.parent_path();
            save_snapshot(output, frame);
        } else if (CommDlgExtendedError()) {
            SetWindowTextW(save_status_, L"Could not open the snapshot save dialog.");
        }
    }

    void save_snapshot(std::filesystem::path path, std::shared_ptr<const qx3::Image> frame)
    {
        if (choosing_snapshot_ || writer_.joinable()) {
            return;
        }

        write_done_.store(false, std::memory_order_relaxed);
        SetWindowTextW(save_status_, L"Saving snapshot...");
        writer_ = std::jthread([this, path = std::move(path), frame = std::move(frame)] {
            try {
                qx3::save_bmp(path, *frame);
                write_status_ = L"Saved " + path.wstring();
                write_saved_ = true;
            } catch (const std::exception& error) {
                write_status_ = L"Could not save snapshot. " + wide(error.what());
                write_saved_ = false;
            }
            write_done_.store(true, std::memory_order_release);
        });
    }

    HWND window_{};
    HWND start_{};
    HWND stop_{};
    HWND lamp_label_{};
    HWND lamp_control_{};
    HWND snapshot_{};
    HWND connection_{};
    HWND preview_{};
    HWND metrics_{};
    HWND save_status_{};
    HFONT font_{};
    int dpi_ = USER_DEFAULT_SCREEN_DPI;
    bool stopping_ = false;
    bool closing_ = false;
    bool choosing_snapshot_ = false;
    bool show_diagnostics_ = false;
    std::optional<Clock::time_point> removal_close_at_;

    std::atomic<qx3::Lamp> lamp_{qx3::Lamp::top};
    std::mutex capture_mutex_;
    CaptureUpdate capture_;
    std::shared_ptr<const qx3::Image> preview_image_;
    std::shared_ptr<const qx3::Image> painted_image_;
    std::uint64_t displayed_count_ = 0;
    std::uint64_t saved_count_ = 0;
    std::uint64_t previous_frame_count_ = 0;
    Clock::time_point rate_time_ = Clock::now();
    double rate_ = 0;
    std::wstring connection_text_;
    std::wstring metrics_text_;
    std::filesystem::path snapshot_folder_;
    std::wstring write_status_;
    std::atomic_bool write_done_ = false;
    bool write_saved_ = false;

    std::jthread capture_worker_;
    std::jthread writer_;
};

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show)
{
    SetProcessDPIAware();

    Viewer viewer;
    HDC screen = GetDC(nullptr);
    if (screen) {
        viewer.set_dpi(GetDeviceCaps(screen, LOGPIXELSX));
        ReleaseDC(nullptr, screen);
    }

    WNDCLASSW window{};
    window.lpfnWndProc = Viewer::window_proc;
    window.hInstance = instance;
    window.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    window.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    window.lpszClassName = window_class;
    if (!RegisterClassW(&window)) {
        MessageBoxW(nullptr, L"Could not register the QX3 viewer window.", L"QX3 viewer", MB_OK | MB_ICONERROR);
        return 1;
    }

    constexpr DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
    RECT frame{0, 0, viewer.scale(800), viewer.scale(630)};
    AdjustWindowRect(&frame, style, FALSE);
    LONG width = frame.right - frame.left;
    LONG height = frame.bottom - frame.top;
    RECT work_area{};
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work_area, 0)) {
        width = (std::min)(width, work_area.right - work_area.left);
        height = (std::min)(height, work_area.bottom - work_area.top);
    }
    HWND handle = CreateWindowExW(WS_EX_CONTROLPARENT, window_class, L"Intel Play QX3", style,
                                  CW_USEDEFAULT, CW_USEDEFAULT, width, height,
                                  nullptr, nullptr, instance, &viewer);
    if (!handle) {
        return 1;
    }
    ShowWindow(handle, show);

    MSG message{};
    BOOL result = 0;
    while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        if (!IsDialogMessageW(handle, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    return result < 0 ? 1 : static_cast<int>(message.wParam);
}
