# Intel Play QX3

A Windows viewer for the original Intel Play QX3 USB microscope (`0813:0001`). It provides 320 × 240 live preview, lamp controls, and BMP snapshots. The included CLI can probe the device, capture images, and record or replay USB diagnostics.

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
