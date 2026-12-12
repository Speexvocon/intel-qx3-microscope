#include "cpia/cpia.hpp"

#include <array>
#include <iostream>
#include <stdexcept>
#include <utility>

using namespace qx3::cpia;

namespace {

constexpr Format tiny_format{0, 0, 1, 0, 1};
constexpr std::array<std::uint8_t, 128> tiny_frame{
    // Header: QCIF, 4:2:0, YUYV, 8x4 ROI, uncompressed, no decimation.
    0x19, 0x68,  0, 0, 0, 0, 0, 0,  0, 0, 0, 0, 0, 0, 0, 0,
       0,    0,  0, 0, 0, 0, 0, 0,  0, 1, 0, 1, 0, 0, 0, 0,
       0,    0,  0, 0, 0, 0, 0, 0,  0, 0, 0, 0, 0, 0, 0, 0,
       0,    0,  0, 0, 0, 0, 0, 0,  0, 0, 0, 0, 0, 0, 0, 0,
    // Two little-endian length bytes, luma/chroma or luma, then EOL.
    17, 0,  16, 128, 235, 128,  81, 90, 81, 240,  19, 128, 104, 128,  253, 128, 255, 128,  0xfd,
     9, 0, 235, 16, 81, 81, 255, 255, 255, 255,  0xfd,
    17, 0, 145, 54, 145, 34,  41, 240, 41, 110,  32, 128, 48, 128,  64, 128, 96, 128,  0xfd,
     9, 0, 145, 145, 41, 41, 128, 144, 160, 176,  0xfd,
    0xff, 0xff, 0xff, 0xff,
};

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void test_setup_words() {
    constexpr auto write = setup(false, 0xc9, {2, 42, 6, 66});
    static_assert(write.bytes() == std::array<std::uint8_t, 8>{0x40, 0xc9, 2, 42, 6, 66, 0, 0});
    static_assert(write.value == 0x2a02 && write.index == 0x4206);

    constexpr auto read = setup(true, 0x27, {0x11, 0x82, 0x33, 0xa4}, 0x0123);
    static_assert(read.bytes() == std::array<std::uint8_t, 8>{0xc0, 0x27, 0x11, 0x82, 0x33, 0xa4, 0x23, 1});
    static_assert(read.value == 0x8211 && read.index == 0xa433 && read.length == 0x0123);

    constexpr auto write_with_data = setup(false, 0xa2, {1, 2, 3, 4}, 8);
    static_assert(write_with_data.bytes() == std::array<std::uint8_t, 8>{0x40, 0xa2, 1, 2, 3, 4, 8, 0});
    static_assert(qx3_format.width() == 320 && qx3_format.height() == 240);
}

void check_planes(const Frame& frame) {
    const std::vector<std::uint8_t> expected_y{
        16, 235, 81, 81, 19, 104, 253, 255,
        235, 16, 81, 81, 255, 255, 255, 255,
        145, 145, 41, 41, 32, 48, 64, 96,
        145, 145, 41, 41, 128, 144, 160, 176,
    };
    const std::vector<std::uint8_t> expected_u{128, 90, 128, 128, 54, 240, 128, 128};
    const std::vector<std::uint8_t> expected_v{128, 240, 128, 128, 34, 110, 128, 128};
    require(frame.width == 8 && frame.height == 4, "ROI dimensions are incorrect");
    require(frame.y == expected_y && frame.u == expected_u && frame.v == expected_v,
            "Decoded planes do not match the independent fixture values");
}

void check_pixel(const std::vector<std::uint8_t>& bgra, std::size_t x, std::size_t y,
                 const std::array<std::uint8_t, 4>& expected) {
    const auto pixel_offset = static_cast<std::ptrdiff_t>((y * 8 + x) * 4);
    const auto pixel = bgra.begin() + pixel_offset;
    for (std::size_t channel = 0; channel < expected.size(); ++channel) {
        const int difference = pixel[static_cast<std::ptrdiff_t>(channel)] - expected[channel];
        require(difference >= -2 && difference <= 2, "Unexpected BGRA channel or chroma placement");
    }
}

void test_fixture_and_every_split() {
    const std::span<const std::uint8_t> bytes = tiny_frame;
    for (std::size_t split = 1; split < bytes.size(); ++split) {
        FrameAssembler assembler(tiny_format);
        unsigned frames = 0;
        const FrameSink sink = [&](Frame frame) {
            ++frames;
            check_planes(frame);
        };
        assembler.feed(bytes.first(split), sink);
        assembler.feed({}, sink);
        assembler.feed(bytes.subspan(split), sink);
        assembler.finish();
        require(frames == 1 && assembler.stats().frames == 1 && assembler.stats().malformed == 0,
                "Frame did not survive a packet split or empty packet");
    }

    FrameAssembler assembler(tiny_format);
    const FrameSink sink = [](Frame frame) {
        check_planes(frame);
        auto bgra = to_bgra(frame);
        require(bgra.size() == 8 * 4 * 4, "Unexpected BGRA buffer size");
        check_pixel(bgra, 0, 0, {0, 0, 0, 255});
        check_pixel(bgra, 1, 0, {255, 255, 255, 255});
        check_pixel(bgra, 2, 0, {0, 0, 255, 255});
        check_pixel(bgra, 3, 1, {0, 0, 255, 255});
        check_pixel(bgra, 1, 3, {0, 255, 0, 255});
        check_pixel(bgra, 3, 2, {255, 0, 0, 255});
    };
    for (const auto& byte : bytes) {
        assembler.feed({&byte, 1}, sink);
    }
    assembler.finish();
    require(assembler.stats().frames == 1 && assembler.stats().malformed == 0,
            "Fixture did not survive single-byte chunking");
}

void test_multiple_frames_and_noise() {
    const unsigned expected_first_y = 16;
    const unsigned expected_second_y = 200;
    auto second_frame = tiny_frame;
    second_frame[66] = expected_second_y;
    std::vector<std::uint8_t> two_frames(tiny_frame.begin(), tiny_frame.end());
    two_frames.insert(two_frames.end(), {0xff, 0xff, 0x01, 0x19});
    two_frames.insert(two_frames.end(), second_frame.begin(), second_frame.end());

    FrameAssembler assembler(tiny_format, tiny_frame.size());
    std::vector<unsigned> first_pixels;
    assembler.feed(two_frames, [&](Frame frame) { first_pixels.push_back(frame.y.front()); });
    assembler.finish();
    require(first_pixels == std::vector<unsigned>{expected_first_y, expected_second_y},
            "Complete frames were not published in input order");
    require(assembler.stats().malformed == 0 && assembler.stats().overflows == 0,
            "Padding or multiple frames were incorrectly counted as invalid input");
}

void test_corruption_and_resynchronization() {
    constexpr std::array<std::pair<std::size_t, std::uint8_t>, 11> corruptions{{
        {16, 3}, {17, 1}, {18, 1}, {24, 3}, {25, 0}, {28, 1}, {29, 1},
        {64, 0}, {65, 0xff}, {82, 0}, {127, 0},
    }};
    for (const auto& [offset, value] : corruptions) {
        auto damaged = tiny_frame;
        damaged[offset] = value;
        FrameAssembler assembler(tiny_format);
        const FrameSink sink = [](Frame frame) { check_planes(frame); };
        assembler.feed(damaged, sink);
        require(assembler.stats().frames == 0 && assembler.stats().malformed == 1,
                "An unsupported or malformed record was not rejected");
        assembler.feed(tiny_frame, sink);
        require(assembler.stats().frames == 1, "Parser did not resynchronize after corruption");
    }

    const std::span<const std::uint8_t> bytes = tiny_frame;
    FrameAssembler truncated(tiny_format);
    const FrameSink sink = [](Frame frame) { check_planes(frame); };
    truncated.feed(bytes.first(72), sink);
    truncated.feed(bytes, sink);
    require(truncated.stats().frames == 1 && truncated.stats().malformed == 1,
            "Parser lost the new header after an overlapping partial row");

    FrameAssembler gap(tiny_format);
    gap.feed(bytes.first(86), sink);
    gap.discontinuity();
    gap.feed(bytes.subspan(86), sink);
    require(gap.stats().frames == 0 && gap.stats().discontinuities == 1,
            "Parser assembled data across a failed USB packet");
    gap.feed(bytes, sink);
    require(gap.stats().frames == 1, "Parser did not resynchronize after a failed packet");

    FrameAssembler end_of_input(tiny_format);
    end_of_input.feed(bytes.first(127), sink);
    end_of_input.finish();
    require(end_of_input.stats().frames == 0 && end_of_input.stats().malformed == 1,
            "A frame without its entire terminator was not rejected");
}

void test_assembly_bound_and_roi() {
    FrameAssembler too_small(tiny_format, tiny_frame.size() - 1);
    const FrameSink no_output = [](Frame) { throw std::runtime_error("Unexpected frame"); };
    std::vector<std::uint8_t> noise(max_encoded_frame_bytes * 2, 0xa0);
    noise.back() = 0x19;
    too_small.feed(noise, no_output);
    too_small.feed(tiny_frame, no_output);
    require(too_small.stats().overflows == 1 && too_small.stats().frames == 0,
            "Encoded frame larger than the configured bound was not rejected");

    bool invalid_roi_rejected = false;
    try {
        FrameAssembler invalid(Format{0, 0, 23, 0, 1});
    } catch (const std::invalid_argument&) {
        invalid_roi_rejected = true;
    }
    require(invalid_roi_rejected, "Out-of-range ROI was accepted");
}

} // namespace

int main() {
    try {
        test_setup_words();
        test_fixture_and_every_split();
        test_multiple_frames_and_noise();
        test_corruption_and_resynchronization();
        test_assembly_bound_and_roi();
        std::cout << "CPiA protocol tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
