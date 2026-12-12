# QX3 protocol and transport notes

## References and provenance

| Source | Revision used | Evidence |
| --- | --- | --- |
| [CPiA Software Developer's Guide](https://webcam.sourceforge.net/docs/developer.pdf) | Release 1.0, 2 November 1998 | Vendor setup packets, capture format, status, image rows |
| [CPiA Command Usage for QX3 Microscope](https://webcam.sourceforge.net/docs/qx3_cmd.pdf) | Revision 1.4, dated 01-03-00 in the document | QX3 1.33 initialization values, lamp GPIO and colour, button latch, cradle |
| [Linux gspca/cpia1.c](https://code.googlesource.com/linux/torvalds/linux/%2B/5a5409d90bd05f87fe5623a749ccfbf3f7c7d400/drivers/media/usb/gspca/cpia1.c) | Commit `5a5409d90bd05f87fe5623a749ccfbf3f7c7d400`, blob `46ed95483e2222fc60e87078ea3316271d85f538` | Exact device ID, warm-boot recovery, 320 × 240 crop, USB stream startup, lamp mapping |
| [FFmpeg CPiA decoder](https://raw.githubusercontent.com/FFmpeg/FFmpeg/n8.0.1/libavcodec/cpia.c) | Tag `n8.0.1`, commit `894da5ca7d742e4429ffb2af534fcda0103ef593` | Independent decoder for comparison |
| [Microsoft WinUSB isochronous transfers](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/getting-set-up-to-use-windows-devices-usb) and [endpoint scheduling](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/transfer-data-to-isochronous-endpoints) | Live documentation checked 12 December 2026 | Native registered buffers and full-speed packet scheduling |

The implementation uses protocol values and behaviors from these references in original source code. FFmpeg is used only as an independent validation tool. Project source is private and carries no public redistribution license.

## Capture configuration

CPiA control requests use vendor/device request types `0x40` and `0xc0`. Four setup bytes populate the two little-endian value/index fields. Reads check the full returned length. Startup enters low power, validates the reported identity, resets the stream state, and waits for confirmed high power before configuring the sensor. The warm-boot recovery follows the Linux sequence conditionally.

The mode is CIF with centered ROI columns `2..42` and rows `6..66`, in eight-pixel and four-line units respectively. The stream uses uncompressed 4:2:0 YUYV without decimation. The 7.5 Hz setting configures the sensor. Captured frames per second are measured from decoded images.

The developer guide calls for `StartStreamCap` after `InitStreamCap`. The Linux USB driver uses only `InitStreamCap`, with line 120. This QX3 reported stream state zero immediately after initialization. The validated sequence sends both commands after selecting the alternate setting and before queuing reads. Normal stop asks CPiA to end capture, drains WinUSB before switching alternate settings, then finalizes CPiA and enters low power.

The opened QX3 exposes 448, 704, and 960 bytes per 1 ms interval on endpoint `0x81`, and this PC selected interface 0, alternate 3. Four outstanding requests each hold 32 packets (30,720 bytes per request). The hub reported USB full speed, while WinUSB returned speed code `0x03`. ASAP continuation overlapped requests on this host. The second 32-packet request reported 28 late packets. For that descriptor and speed-code combination, the transport schedules each request at an explicit USB frame, advancing one 1 ms frame per packet. For a matching full-speed report it uses strict ASAP continuation. [Microsoft frame-scheduled reads](https://learn.microsoft.com/en-us/windows/win32/api/winusb/nf-winusb-winusb_readisochpipe), [Microsoft current USB frame API](https://learn.microsoft.com/en-us/windows/win32/api/winusb/nf-winusb-winusb_getcurrentframenumber)

An explicitly scheduled request with a recognized missed-frame status and no usable payload is counted as packet loss. The assembler drops the partial image and can resume at a validated frame header. The transport keeps the existing clock schedule and accepts up to four missed requests before requiring a restart. Fresh payload resets that recovery budget.

The parser checks the 64-byte header, declared format, expected per-row lengths and terminators, and final four-byte marker before publishing. A failed packet discards the current candidate. Encoded storage is capped at 262,144 bytes. Pixel conversion uses provisional BT.601 limited range rounded to BGRA. Independent decoder checks compare Y/U/V planes, leaving calibrated colour accuracy untested.

Illumination uses the QX3's active-low port 2 outputs and lamp-specific colour settings. Preview sessions poll the button latch and cradle after completed frames, at most once every 400 ms. Polling occurs on the owning session thread. The viewer saves a physical-button snapshot on a separate worker.
