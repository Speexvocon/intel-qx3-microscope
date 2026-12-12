#include "cpia.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace qx3::cpia {
namespace {

constexpr std::size_t header_length = 64;
constexpr std::size_t end_length = 4;
constexpr std::array<std::uint8_t, 2> magic{0x19, 0x68};
constexpr std::uint8_t end_of_line = 0xfd;
constexpr std::uint8_t end_of_frame = 0xff;

bool header_matches(std::span<const std::uint8_t> header, const Format& format) noexcept {
    return header[16] == format.video_size && header[17] == 0 && header[18] == 0 &&
           header[24] == format.col_start && header[25] == format.col_end &&
           header[26] == format.row_start && header[27] == format.row_end &&
           header[28] == 0 && header[29] == 0;
}

bool has_chroma(std::size_t row) noexcept {
    return row % 2 == 0;
}

std::size_t line_length(std::size_t width, std::size_t row) noexcept {
    return width * (has_chroma(row) ? 2 : 1) + 1;
}

Frame decode_valid_frame(std::span<const std::uint8_t> bytes, const Format& format) {
    Frame frame{format.width(), format.height(), {}, {}, {}};
    const auto pixels = static_cast<std::size_t>(frame.width) * frame.height;
    frame.y.resize(pixels);
    frame.u.resize(pixels / 4);
    frame.v.resize(pixels / 4);

    std::size_t offset = header_length;
    for (std::size_t row = 0; row < frame.height; ++row) {
        const auto* source = bytes.data() + offset + 2;
        auto* y = frame.y.data() + row * frame.width;
        if (has_chroma(row)) {
            const auto chroma_offset = (row / 2) * (frame.width / 2);
            auto* u = frame.u.data() + chroma_offset;
            auto* v = frame.v.data() + chroma_offset;
            for (std::size_t pair = 0; pair < frame.width / 2; ++pair) {
                y[pair * 2] = source[pair * 4];
                y[pair * 2 + 1] = source[pair * 4 + 2];
                u[pair] = source[pair * 4 + 1];
                v[pair] = source[pair * 4 + 3];
            }
        } else {
            std::copy_n(source, frame.width, y);
        }
        offset += 2 + line_length(frame.width, row);
    }
    return frame;
}

std::uint8_t rounded_channel(int scaled) noexcept {
    return static_cast<std::uint8_t>(std::clamp((scaled + 128) / 256, 0, 255));
}

} // namespace

std::vector<std::uint8_t> to_bgra(const Frame& frame) {
    const auto width = static_cast<std::size_t>(frame.width);
    const auto height = static_cast<std::size_t>(frame.height);
    if (width == 0 || height == 0 || width > 352 || height > 288 || width % 2 || height % 2) {
        throw std::invalid_argument("Invalid CPiA image dimensions");
    }
    const auto pixels = width * height;
    if (frame.y.size() != pixels || frame.u.size() != pixels / 4 || frame.v.size() != pixels / 4) {
        throw std::invalid_argument("CPiA image plane sizes do not match its dimensions");
    }

    std::vector<std::uint8_t> bgra(pixels * 4);
    for (std::size_t row = 0; row < height; ++row) {
        for (std::size_t column = 0; column < width; ++column) {
            const auto pixel = row * width + column;
            const auto chroma = (row / 2) * (width / 2) + column / 2;
            const int y = 298 * (static_cast<int>(frame.y[pixel]) - 16);
            const int cb = static_cast<int>(frame.u[chroma]) - 128;
            const int cr = static_cast<int>(frame.v[chroma]) - 128;
            bgra[pixel * 4] = rounded_channel(y + 516 * cb);
            bgra[pixel * 4 + 1] = rounded_channel(y - 100 * cb - 208 * cr);
            bgra[pixel * 4 + 2] = rounded_channel(y + 409 * cr);
            bgra[pixel * 4 + 3] = 255;
        }
    }
    return bgra;
}

FrameAssembler::FrameAssembler(Format expected, std::size_t max_encoded_size)
    : expected_(expected), max_encoded_size_(max_encoded_size), encoded_frame_size_(0) {
    const auto max_columns = expected.video_size == 0 ? 22 : 44;
    const auto max_rows = expected.video_size == 0 ? 36 : 72;
    if (expected.video_size > 1 || expected.width() == 0 || expected.height() == 0 ||
        expected.col_end > max_columns || expected.row_end > max_rows) {
        throw std::invalid_argument("CPiA ROI is outside the configured video mode");
    }
    if (max_encoded_size < header_length || max_encoded_size > max_encoded_frame_bytes) {
        throw std::invalid_argument("CPiA encoded frame limit is out of range");
    }
    const auto pixels = static_cast<std::size_t>(expected.width()) * expected.height();
    encoded_frame_size_ = header_length + end_length + expected.height() * 3 + pixels + pixels / 2;
    pending_.reserve(max_encoded_size_);
}

void FrameAssembler::feed(std::span<const std::uint8_t> bytes, const FrameSink& publish) {
    while (!bytes.empty()) {
        const auto count = std::min(bytes.size(), max_encoded_size_ - pending_.size());
        const auto chunk = bytes.first(count);
        pending_.insert(pending_.end(), chunk.begin(), chunk.end());
        bytes = bytes.subspan(count);
        parse(publish);
        // Trim once per batch. Row offsets are relative to the candidate start.
        pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(first_));
        first_ = 0;
    }
}

void FrameAssembler::parse(const FrameSink& publish) {
    const std::span<const std::uint8_t> pending = pending_;
    while (first_ < pending.size()) {
        if (cursor_ == 0) {
            const auto search = pending.subspan(first_);
            const auto start = std::search(search.begin(), search.end(), magic.begin(), magic.end());
            if (start == search.end()) {
                first_ = pending.size() - (pending.back() == magic[0] ? 1 : 0);
                return;
            }
            first_ += static_cast<std::size_t>(start - search.begin());
            const auto candidate = pending.subspan(first_);
            if (candidate.size() < header_length) {
                return;
            }
            if (!header_matches(candidate.first(header_length), expected_)) {
                ++stats_.malformed;
                reject_candidate();
                continue;
            }
            if (encoded_frame_size_ > max_encoded_size_) {
                ++stats_.overflows;
                reject_candidate();
                continue;
            }
            cursor_ = header_length;
        }

        const auto candidate = pending.subspan(first_);
        while (row_ < expected_.height()) {
            if (candidate.size() < cursor_ + 2) {
                return;
            }
            const auto declared_length = static_cast<std::size_t>(candidate[cursor_]) |
                                         (static_cast<std::size_t>(candidate[cursor_ + 1]) << 8);
            const auto expected_length = line_length(expected_.width(), row_);
            if (declared_length != expected_length) {
                break;
            }
            const auto line_end = cursor_ + 2 + expected_length;
            if (candidate.size() < line_end) {
                return;
            }
            if (candidate[line_end - 1] != end_of_line) {
                break;
            }
            cursor_ = line_end;
            ++row_;
        }
        if (row_ != expected_.height()) {
            ++stats_.malformed;
            reject_candidate();
            continue;
        }
        if (candidate.size() < cursor_ + end_length) {
            return;
        }
        const auto end = candidate.subspan(cursor_, end_length);
        if (!std::all_of(end.begin(), end.end(), [](auto byte) { return byte == end_of_frame; })) {
            ++stats_.malformed;
            reject_candidate();
            continue;
        }

        auto frame = decode_valid_frame(candidate.first(encoded_frame_size_), expected_);
        first_ += encoded_frame_size_;
        clear_candidate();
        ++stats_.frames;
        publish(std::move(frame));
    }
}

void FrameAssembler::reject_candidate() noexcept {
    // The next header may already be in buffered data if a frame was truncated.
    ++first_;
    clear_candidate();
}

void FrameAssembler::clear_candidate() noexcept {
    cursor_ = 0;
    row_ = 0;
}

void FrameAssembler::discontinuity() noexcept {
    ++stats_.discontinuities;
    pending_.clear();
    first_ = 0;
    clear_candidate();
}

void FrameAssembler::finish() noexcept {
    if (pending_.size() > first_) {
        ++stats_.malformed;
    }
    pending_.clear();
    first_ = 0;
    clear_candidate();
}

} // namespace qx3::cpia
