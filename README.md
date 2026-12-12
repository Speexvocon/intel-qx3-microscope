# Intel Play QX3 microscope

Native Windows viewer and capture CLI for the original Intel Play QX3 USB microscope (`0813:0001`). Both use the existing Microsoft WinUSB driver and the same CPiA capture session.

## Run on Windows

Build with CMake 3.20 or later, an x64 MSVC C++20 toolset, and the Windows SDK. The preset uses Visual Studio 2019. For Visual Studio 2022, use `cmake -S . -B build/windows-vs2022 -G "Visual Studio 17 2022" -A x64` and build that directory with `--config Release`.

```powershell
cmake --preset windows-x64
cmake --build --preset windows-x64
ctest --preset windows-x64
.\build\windows-x64\Release\qx3-cli.exe probe
.\build\windows-x64\Release\qx3-viewer.exe
```

In the viewer, choose **Start preview**, select a lamp, and use **Save snapshot** to write a 320 × 240 BMP.

See the [Windows setup and diagnostics guide](docs/setup-windows.md), [protocol notes](docs/protocol-notes.md), and [validation report](docs/validation-report.md).
