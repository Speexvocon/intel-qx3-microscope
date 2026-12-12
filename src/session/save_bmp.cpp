#include "session/session.hpp"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <system_error>

namespace qx3 {

void write_new_file(const std::filesystem::path& path, std::span<const std::uint8_t> bytes)
{
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS) {
            throw std::system_error(error, std::system_category(), "Output already exists. Choose a different filename");
        }
        throw std::system_error(error, std::system_category(), "Could not create output file");
    }

    while (!bytes.empty()) {
        DWORD written = 0;
        const auto chunk = static_cast<DWORD>(std::min<std::size_t>(bytes.size(), 1u << 20));
        const BOOL ok = WriteFile(file, bytes.data(), chunk, &written, nullptr);
        if (!ok || written == 0) {
            const DWORD error = ok ? ERROR_WRITE_FAULT : GetLastError();
            FILE_DISPOSITION_INFO disposition{TRUE};
            SetFileInformationByHandle(file, FileDispositionInfo, &disposition, sizeof disposition);
            CloseHandle(file);
            throw std::system_error(error, std::system_category(), "Could not write output file");
        }
        bytes = bytes.subspan(written);
    }
    CloseHandle(file);
}

void save_bmp(const std::filesystem::path& path, const Image& image)
{
    static_assert(sizeof(BITMAPFILEHEADER) == 14);
    static_assert(sizeof(BITMAPINFOHEADER) == 40);
    constexpr auto data_offset = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    constexpr auto signed_limit = (std::numeric_limits<LONG>::max)();
    const auto pixels = static_cast<std::uint64_t>(image.width) * image.height;
    if (!image.width || !image.height || image.width > signed_limit || image.height > signed_limit ||
        pixels > ((std::numeric_limits<DWORD>::max)() - data_offset) / 4 ||
        pixels * 4 != image.bgra.size()) {
        throw std::invalid_argument("Invalid BMP dimensions or pixel buffer size.");
    }
    const auto size = static_cast<DWORD>(data_offset + image.bgra.size());
    const BITMAPFILEHEADER file{0x4d42, size, 0, 0, data_offset};
    BITMAPINFOHEADER info{};
    info.biSize = sizeof info;
    info.biWidth = static_cast<LONG>(image.width);
    info.biHeight = -static_cast<LONG>(image.height);
    info.biPlanes = 1;
    info.biBitCount = 32;
    info.biCompression = BI_RGB;
    info.biSizeImage = static_cast<DWORD>(image.bgra.size());

    std::vector<std::uint8_t> bytes(size);
    std::memcpy(bytes.data(), &file, sizeof file);
    std::memcpy(bytes.data() + sizeof file, &info, sizeof info);
    std::ranges::copy(image.bgra, bytes.begin() + data_offset);
    write_new_file(path, bytes);
}

} // namespace qx3
