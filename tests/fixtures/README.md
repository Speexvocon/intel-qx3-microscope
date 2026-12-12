# CPiA fixture provenance

`tiny_frame` in [`cpia_tests.cpp`](../cpia_tests.cpp) is a hand-authored 8 × 4 synthetic CPiA frame based on sections 3.9–3.10 of the [CPiA Software Developer's Guide, release 1.0](https://webcam.sourceforge.net/docs/developer.pdf). Its bytes document the expected even-row YUYV packing, odd-row luma packing, little-endian lengths and end markers. The tests independently specify the resulting planes and check standard limited-range BT.601 black, white, red, green, and blue sample values.

Test variations split the header, row records and terminator, inject malformed fields and an acquisition gap, and put four end-marker bytes inside a row's pixel data. These fixtures contain synthetic data. See the [validation report](../../docs/validation-report.md) for physical capture results.

`tiny-synthetic.qx3iso` packages the same bytes in six QX3ISO2 diagnostic records with synthetic timestamps. It contains a partial frame interrupted by a failed packet and then a complete frame. The failed packet reports a length of 32 bytes and has an empty saved payload. Run `qx3-cli replay tests/fixtures/tiny-synthetic.qx3iso` to check that only the complete frame decodes and that replay reports the discontinuity.

FFmpeg build `2025-04-23-git-25b0a8e295` independently decoded the 128 fixture bytes to the same 48 planar Y/U/V bytes expected by the test. To repeat the comparison, write the last 128 bytes of `tiny-synthetic.qx3iso` to `tiny.cpia`. The raw-video demuxer uses the `bgra` packet size of 128 bytes for an 8 × 4 image. The explicit CPiA decoder interprets the packet payload.

```sh
ffmpeg -f rawvideo -pixel_format bgra -video_size 8x4 -c:v cpia -i tiny.cpia \
  -frames:v 1 -pix_fmt yuv420p -threads 1 -c:v rawvideo -f rawvideo tiny.yuv
```
