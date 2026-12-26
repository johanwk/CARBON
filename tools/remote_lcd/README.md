# CARBON LCD for OBS

Use a matching firmware checkout: the client reads the three bitmap tables in `src/text` at startup. Both LCD layouts use the same 320×480 canvas; CARBON supplies positions and font IDs, including the scene-mask characters 1–4. No layout selection or Mac fonts are needed.

1. With the generated release Makefile and ARM tools on PATH, run `make -B -j6 CC='arm-none-eabi-gcc -DGFX_REMLCD_MODE'` and check `arm-none-eabi-nm main | grep gfx_remlcd_get_byte` prints a symbol. Flash that `main.bin` before any other build. The flag is experimental and off by default; use `make -B` to return to a normal build. Use sequencer mode and connect USB to the Mac.
2. From the repository root (Python 3.11–3.13 recommended):

   ```sh
   python3 -m venv /tmp/carbon-lcd
   source /tmp/carbon-lcd/bin/activate
   python -m pip install 'PySide6-Essentials>=6.6,<7' 'python-rtmidi>=1.5,<2'
   python tools/remote_lcd/lcd.py
   python tools/remote_lcd/lcd.py --port 1 --scale 2 --borderless
   ```

   Replace `1` with the listed **input index** for CARBON's second USB output. If building RtMidi from source on macOS, install Xcode Command Line Tools; for missing C++ headers try `export CPLUS_INCLUDE_PATH="$(xcrun --show-sdk-path)/usr/include/c++/v1"` before pip.
3. **Hold Shift and press Song Mode** on CARBON to redraw without toggling song mode. Repeat after lost updates. Older experimental firmware toggles song mode when refreshing. After USB reconnection restart the client and refresh again.
4. Capture **CARBON LCD** in OBS with macOS Screen Capture → Window. Use `--scale 1`, `2`, `3` or `4` (Qt logical pixels; Retina capture may be larger). Avoid fractional rescaling in OBS. Drag to move, Escape to quit. Omit `--borderless` for a title bar.

## Limits and verification

The client is receive-only. There is no subscription, runtime firmware switch, snapshot request, sequence number or acknowledgement. Quitting does not stop transmission. The 16 KiB ring now drops whole commands on overflow instead of overwriting queued data. Wait for a burst to drain before refreshing. At the unchanged 48 bytes/ms ceiling, a full ring needs at least 341 ms to drain. USB-MIDI framing adds overhead: even 48 bytes in complete triples consume 16 four-byte USB events, before any short final packets. The ordinary first cable is serviced before the display, but both share the USB endpoint. The timer stops draining when the MIDI queue fills; it never waits for the host.

Run `python tools/remote_lcd/test_lcd.py` with a C compiler. The fixture compares the simulated physical LCD writes of `src/gfx.c` byte-for-byte against Qt rendering of its actual SysEx, including overflow/wraparound, all fonts, inversion and custom glyphs. This bypasses USB.

Hardware check still required: on each layout, connect mid-song, refresh, compare playback, step edits, scenes, masks and menus, then reconnect during heavy redraws. Compare captured clock/note timing and missing events on the ordinary output against a build without the flag. Check for stale pixels after a redraw before recording.
