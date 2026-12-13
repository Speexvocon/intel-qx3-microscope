# Windows setup and diagnostics

## Connect and verify

1. Plug in the original Intel Play QX3. In Device Manager, open the device's properties and look under **Details → Hardware Ids** for `USB\VID_0813&PID_0001`.
2. If WinUSB is already installed, run `qx3-cli list` followed by `qx3-cli probe`. A successful probe shows the USB descriptors, chosen isochronous endpoint, CPiA firmware, and camera status.
3. If the QX3 has another driver, open [Zadig](https://zadig.akeo.ie/) and enable **Options → List All Devices** if needed. Confirm the selection shows `0813:0001`, choose **WinUSB**, and install or replace the driver for that device. Reconnect and repeat the probe.

WinUSB must publish a device interface to be usable by a desktop app. The CLI and viewer use the installed GUIDs and match paths to the actual QX3 device instance. If Windows reports WinUSB but the CLI reports no interface, use the Zadig binding or follow Microsoft's device-interface registration steps, then reconnect to the same USB port. [Microsoft WinUSB installation guide](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/winusb-installation)

To restore a previous binding for this device, stop the viewer and open **Device Manager → Intel Play QX3 → Properties → Driver → Roll Back Driver**. If rollback is unavailable, use **Update driver → Browse my computer** to select the original driver package, if you have it. A driver restore on the validation unit has yet to be exercised. This project uses the existing WinUSB package and includes only application source and local build outputs.

## Capture an image

```powershell
$qx3 = ".\build\windows-x64\Release\qx3-cli.exe"
& $qx3 list
& $qx3 probe
& $qx3 capture --lamp top --output first-image.bmp
```

Close any other capture session first. Use a new output path for each capture. For live use, open `qx3-viewer.exe`, choose **Start preview**, and select **Top**, **Bottom**, or **Off**. **Save snapshot** writes the current preview as a BMP. A latched physical snapshot press uses the most recent snapshot folder or Windows Pictures. The viewer retains the selected lamp across preview restarts. Normal stop turns both lamps off.

If the QX3 is unplugged during preview, the viewer releases the USB session, clears the live image, and stays open with a disconnect message. You can finish saving a frame already selected in Save As. Reconnect the QX3 and select **Start preview** in the same window. A timed CLI capture ends early with a nonzero exit status and saves any requested packet recording collected so far.

## Record and replay

```powershell
& $qx3 stream --seconds 12 --lamp bottom --diagnostics first-stream.qx3iso
& $qx3 replay first-stream.qx3iso
```

Add `--controls` when you need to log cradle changes or button presses. The `stream` command accepts 1–600 seconds. Optional recordings buffer up to 64 MiB and write once the USB session closes. They contain raw isochronous packet payloads, which can reveal what was under the microscope. Choose or share a recording accordingly.

The file starts with eight bytes `QX3ISO2\n`, then the CPiA size and four ROI bytes, followed by three format bytes set to zero (4:2:0, YUYV, uncompressed with decimation off). Each record is a little-endian 64-bit time in microseconds relative to stream setup, 32-bit USB status, 32-bit host-reported packet length, 32-bit saved payload length, and that many payload bytes in acquisition order. Failed packets can report a length while contributing zero saved bytes. Multiple packets from one completion can share a timestamp. Replay also accepts the earlier `QX3ISO1\n` version, which only stores the saved length.

## Troubleshooting

| Probe or capture result | Check |
| --- | --- |
| QX3 absent | Reconnect and confirm the hardware ID. Try a direct USB port if using a hub. |
| Wrong driver or missing interface | Verify the target binding and interface registration using the steps above. |
| Open failed | Close other QX3 tools and retry. Use the Windows error number and interface path in the probe output. |
| CPiA command or stream failed | Run `probe` and then collect one short diagnostic recording. If the probe also fails, reconnect the QX3 before retrying. |
| Black or blurry image | Select a lamp and place a high-contrast object in the field of view. Adjust the physical focus knob and check the light. |
