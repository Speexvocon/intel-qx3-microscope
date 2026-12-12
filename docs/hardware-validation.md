# QX3 hardware validation

Use the original Intel Play QX3 (`0813:0001`). Record the Windows edition, build and architecture, hardware and firmware revisions, WinUSB binding, USB topology, and selected alternate setting.

1. Run `qx3-cli probe` and record the firmware, status bytes, USB descriptor and endpoint.
2. Aim at a high-contrast reference with an obvious top edge. Start preview, focus, and save a BMP. Check the image dimensions, orientation, recognizable detail and absence of alternating row/chroma errors. Compare the saved image with the preview and a trusted capture if available.
3. Run ten minutes of continuous preview. Record frame counts and measured rate, check responsiveness, and sample process memory and handle count. Use `qx3-cli stream --seconds 600` to collect detailed transport counters in a separate run.
4. Start and stop preview ten times. Check that frames resume each time and that process handles return to their initial range.
5. Select top, bottom and off and observe the physical lamps. Verify that stopping the app turns them both off.
6. Place the microscope in the cradle and lift it out. Verify the reported state. Press and then hold the physical snapshot button and check that one press saves one image.
7. Unplug during a live preview. Check that the viewer surfaces an error and remains responsive. Reconnect and select Start. Repeat while a stop is in progress. Check suspend/resume separately if needed.
8. Use a fresh still path, then try to reuse it. Verify that the existing file is preserved. Record the exact error and a short diagnostic file for any transport failure.

See the [validation report](validation-report.md) for observed results on the connected unit.
