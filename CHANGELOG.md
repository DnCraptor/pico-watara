# v2.3.4

First release since v2.2.1, for wide testing: builds for every supported board, video and sound output (README, "Builds").

- Waveshare RP2350-PiZero (`z0p2`): the `.uf2` no longer writes a block to the last sector of the flash. Flashed by BOOTSEL it made the top flash "unknown data" for the launcher, and a launcher or Murmulator OS standing there lost that sector

# v2.3.3

- The launcher is no longer written to the top flash when the emulator starts: it stays inside the firmware and is copied there only to flash another `.uf2` chosen in the browser (as pico-nes; pico-launcher ce9395a)
- The top flash is checked first: Murmulator OS / MOS2 is kept, unknown data is overwritten only after a "Yes"
- "Return to launcher" only when a launcher started the firmware (a `/.firmware` left on the card is ignored after flashing by BOOTSEL)
- ROMs in flash: the size of the chip is read from its JEDEC ID and the last 260 KB are never written (before: no limit by the real size)
- fix: TV-SOFT artifacts on RP2040 (lines shown twice, text mode even in NTSC): the line handler was too slow for the line
- `CMakeLists.txt`: no forced `set(SOFTTV ON)`; with it a VGA configuration (`build_all.bat` too) was built as TV-SOFT

# v2.3.2

- RP2040: the launcher inside the firmware, as on RP2350

# v2.3.1

- USB gamepads (XInput, DualShock 4 / DualSense, HID pads) act as an SNES pad
- Murmulator I2C joysticks on the NES connector: Wii, PCF8574 / PCF8575 and MCP23017 button boards, NES and SEGA pads through them
- fix: the Demo countdown ("0s") stayed over the file browser when Demo ran out of cartridges

# v2.3.0

- pico-launcher inside the firmware: its file browser and its SD, keyboard and gamepad services (the `launcher` submodule)
- The settings menu in the order of the other murmHandheld emulators: "Start recording game" / "Play recording game", quick save / load, "Unlink all", "Hard Reset"; `F1`..`F4`, `F6`, `F7`
- The palette saved for one game no longer sticks to the next one
- Activity LED: on only while the SD card is accessed or the flash is erased or programmed

# v2.2.2 .. v2.2.4

- Waveshare RP2350-PiZero (`z0p2`): I2S sound
- `F10`: game / file browser / settings; `Ctrl+Home`: restart with the default clock settings of the firmware
- Overclocking screen; 252 MHz; RXDELAY adjusted

# v2.2.1

- Added per-ROM input recording (`R`) and replay playback (`P`) from the file browser, without changing the existing Demo shortcut or in-game `P` mapping.
- Added deterministic input-event playback indexed by emulated frame; live gameplay input is ignored during playback and restored when it finishes.
- Added `.wvr` replay files under `/.config/watara/replay/`, with ROM identity checks and periodic header updates and synchronization every 60 emulated frames.
- Added the `REC HH:MM:SS` indicator to the existing title OSD during recording, without adding a playback overlay.
- Extended save states with replay-session timeline metadata; loading a matching quick-save restores the recording position and truncates the abandoned recording branch.
- Moved save-state files from `/WATARA/` to `/.config/watara/`; previous `.save` files must be moved manually if they are still needed.
- Removed repeated FatFs remounts during quick-save, quick-load and configuration saving to avoid invalidating an open recording.
- Added allocation, file-open and complete read/write checks to save-state operations.
- Updated the README and release notes for version 2.1.9, the current save-data paths and replay controls.

# v2.1.6

- Added RP2040 and RP2350 release matrix support for VGA, HDMI and TV-SOFT.
- Added QSPI PSRAM ROM loading on supported RP2350 boards with Flash fallback.
- Flash ROM updates now compare sectors and skip unchanged erase/program operations.
- Added persistent per-platform/per-video configuration under `/.config/watara/...`.
- Added persistent PAL/NTSC selection for TV-SOFT.
- Reworked TV-SOFT PAL/NTSC timing, text rendering and color/phase handling.
- Added consistent Native/Bezel display semantics and 4:3 fullscreen mode for HDMI/TV-SOFT.
- Added VGA gray-line modes and HDMI horizontal gray lines.
- Added Demo mode with automatic cartridge cycling and cartridge-name overlay.
- Added file-browser PSRAM/FLASH storage indication and Demo shortcut.
- Added I2S underrun HOLD behavior and output pause during browser/menu/ROM transitions.
- Added robust ROM-load validation so the shell/menu remains usable without a loaded cartridge.
- Fixed menu/browser transition handling and active-area clearing without blanking the bezel.
- Added release build automation for the 48 supported RP2040/RP2350 VGA/HDMI/TV-SOFT x PWM/I2S variants.

# v1.1.0

- Save/Load
- TV-Link supervision background
- Palette names

# v1.0.0

- Everything is working
