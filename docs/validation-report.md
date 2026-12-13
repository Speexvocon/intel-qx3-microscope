# Validation report

Validation on 12 December 2026 used the connected original Intel Play QX3 and Windows 11 Pro x64, build 26100.

## Implemented

- Shared original CPiA framing and decoding, a descriptor-driven WinUSB capture session, and native Win32 preview.
- CLI discovery, descriptor and firmware probing, BMP capture, timed acquisition, bounded USB packet recording, and portable replay.
- Off, top and bottom lamp selection, cradle status, and BMP snapshots from the viewer and physical button.

## Portable tests

- `cmake --preset portable`, `cmake --build --preset portable`, and `ctest --preset portable` passed both tests with MinGW-w64 GCC 15.2 on Windows. The tests exercise setup packing, known planes and pixels, split records, malformed frames, discontinuity recovery, size bounds, and CLI replay.
- The portable Debug build and the same tests passed in WSL Ubuntu 24.04 with GCC 13.3, AddressSanitizer and UndefinedBehaviorSanitizer.

## Windows build

- `cmake --preset windows-x64` and `cmake --build --preset windows-x64` produced x64 Release CLI and viewer binaries with CMake 4.3.1, MSVC 19.29.30159 and Windows SDK 10.0.19041.0. `ctest --preset windows-x64` passed both tests.
- The WinUSB transport also compiled with MSVC 19.44 and the same SDK with `/W4 /WX`. Windows 10 was untested.

## Windows execution

- MSVC Release binaries ran on the validation machine. The CLI opened and probed the microscope, captured one BMP, rejected an existing output path without altering the file, and replayed the six-second recording.
- The viewer rendered 320 × 240 frames and continued acquisition after switching among Top, Bottom and Off. Ten start/stop cycles displayed 5.3–6.3 fps. Stops took 91–127 ms and process handles returned to 155 after each stop. The connected unit reported that it was in the cradle.
- The viewer's native Save As dialog wrote 320 × 240, 32-bit BMPs from the actual microscope. The early top-lit viewer image was very dark. A bottom-lit image saved after a five-second settling period showed a bright field with measurable pixel variation.
- Continuous bottom-lit preview ran for 600.4 seconds after the Save As dialog closed. An automation check sampled the responsive window 1,168 times and saw 320 × 240 preview with displayed rates of 5.0–8.0 fps. Private memory stayed between 10.14 and 11.61 MiB and process handles ranged from 615 to 670 during the run. Stop completed in 104 ms and the viewer exited with code 0.

## QX3 hardware

| Check | Observed result |
| --- | --- |
| Identity and binding | USB `0813:0001`, bcdUSB `0x0100`, bcdDevice `0x0160`. Interface discovered and opened through WinUSB. |
| Firmware | CPiA 1.33, controller 2.10, CPiA PnP revision `0x0106`. Eight status bytes returned. |
| USB topology and scheduling | Direct xHCI root-hub port 1. Windows hub query reported 12 Mbps. WinUSB returned raw speed code `0x03`, and ASAP continuation reported late packets. Explicit 1 ms frame scheduling succeeded on interface 0, alternate 3, endpoint `0x81`, with 960 bytes per interval and 32 packets per request. |
| Six-second acquisition | 39 received and decoded frames (6.50 fps), 5,984 packets, 4,523,596 payload bytes, zero packet errors, discontinuities, malformed frames, or overflows during live acquisition. Replay decoded the same 39 frames and discarded a partial image at the end of the recording. |
| 45-second acquisition | GPIO polling off. 331 received and decoded frames (7.35 fps), 44,992 packets and zero packet errors. |
| Ten-minute CLI acquisition | `stream --seconds 600 --controls --lamp top` ran for 600.017 seconds. 4,461 received and decoded frames (7.43 fps), 600,000 packets, 517,525,252 payload bytes, zero packet errors, malformed frames, discontinuities, or overflows. With recording off, 119 samples after start showed 1.75–2.23 MiB private memory and 126 handles. |
| BMP and pixel decoding | The CLI saved a 320 × 240, 32-bit BMP. An independently decoded frame from the USB recording matched FFmpeg's 115,200 YUV plane bytes exactly. Limited-range BT.601 BGRA differed by at most 2 levels per byte from FFmpeg with nearest-neighbor chroma sampling. |
| Optical target | The unit produced dark top-lit images and a bright bottom-lit image. A focused, known subject and calibrated colour were untested. |
| Physical controls and interruptions | Physical button presses, cradle transitions, direct observation of lamp output, USB removal during shutdown, and suspend/resume were untested. The USB removal checks below cover unplugging during preview. |

## Installation

The device arrived bound to WinUSB with installed package `oem212.inf`, published interface GUID `{7810A012-CA1B-4282-885C-716BA0DBADAD}`, and driver binary version `10.0.26100.1150`. Discovery, control transfers and video ran with that existing binding. Fresh binding and rollback were untested. The project carries no installer or driver catalog.

## USB removal regression checks

On 13 December 2026, the Windows x64 build passed all three CTest cases. The session test simulated removal during a read and during Stop, and confirmed that the session released the transport without issuing further camera commands. Normal Stop and an unrelated USB fault retained their usual results.

On Windows 11, unplugging the physical QX3 during live preview cleared the image and left the original viewer window open with the unplug message. After reconnecting the same microscope and selecting **Start preview**, that window resumed 320 × 240 video. Manual close exited with code 0.

Simulated removal tests also verified that a BMP write in progress finished and that an open Save As dialog could still save the selected frame. The same window stayed open and could restart capture in both cases.
