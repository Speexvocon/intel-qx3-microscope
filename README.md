# Intel Play QX3 for Windows

The Intel Play QX3 from around 99-2000, was a kids toy microscope. This project lets you use the original model (`0813:0001`) on a modern Windows PC through Microsoft's WinUSB driver.

- Use **qx3-viewer** to examine specimens and adjust focus with a 320 × 240 live preview. Control the built-in top and bottom lamps and save still images as BMP files.
- Use **qx3-cli** to check the USB connection, capture images from scripts, or record USB video data for troubleshooting. Replay a recording later with the microscope disconnected.

<img src="docs/images/intel-play-qx3.webp" alt="Blue Intel Play QX3 microscope in its black stand" width="240">

## Quick start

1. Download and extract the Windows x64 ZIP. [Releases](https://github.com/Speexvocon/intel-qx3-microscope/releases)
2. Connect the QX3 and set up WinUSB if needed. [Windows setup](docs/setup-windows.md)
3. Open `qx3-viewer.exe` and select **Start preview**.

Tested on Windows 11 x64 with QX3 firmware 1.33. [Validation results](docs/validation-report.md)

## Build from source

The preset uses CMake 3.20 or newer, Visual Studio 2019 with C++ tools, and a Windows SDK.

```powershell
cmake --preset windows-x64
cmake --build --preset windows-x64
ctest --preset windows-x64
```
