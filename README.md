# Raspberry Pi Pico Watara Supervision emulator

Watara Supervision emulator for MURMULATOR-family RP2040/RP2350 boards, based on the Potator emulator core.

## Builds

A release has a file for every line of this table and every video and sound
output in it: `<prefix>-watara-<video>-<sound>-<version>.uf2`.

| Prefix | Board | Chip | Video | Sound |
| --- | --- | --- | --- | --- |
| `m1p1` | MURMULATOR 1.x | RP2040 | HDMI, VGA, TV-SOFT | I2S, PWM |
| `m1p2` | MURMULATOR 1.x | RP2350 | the same | I2S, PWM |
| `m2p1` | MURMULATOR 2.0 | RP2040 | the same | I2S, PWM |
| `m2p2` | MURMULATOR 2.0 | RP2350 | the same | I2S, PWM |
| `PCp1` | Olimex RP2040-PICO-PC | RP2040 | HDMI | PWM |
| `PCp2` | Olimex RP2040-PICO-PC | RP2350 | HDMI | PWM |
| `z0p2` | Waveshare RP2350-PiZero | RP2350B | HDMI | I2S, PWM |

- Video: `HDMI`, `VGA`, `TV-SOFT` (software-generated composite PAL / NTSC).
- Sound: `I2S` - TDA1387 (PCM5102A on the PiZero); `PWM` - no DAC.
- The build type is `MinSizeRel`, as in `build_all.bat`.
- Releases use the recorded launcher revision (`-DLAUNCHER_FOLLOW_MAIN=OFF`).
- Obsolete and not built any more: `I2S_CS4334` and `m1p2launcher`.

## TODO:

Not in the releases:

- [ ] TV (`-DTV=ON`: R, G, B and sync at the line rate of a TV, for an RGB
  input; the composite output is TV-SOFT): the game is drawn in one tint.
  `drivers/tv/tv.c:496` takes `pixel >> 6`, and a pixel is a shade (2 bits)
  with a ghosting level (5 bits) under it. The picture is drawn without
  `shift_y` and the height of the buffer (`drivers/tv/tv.c:490`), so the lines
  below the picture come from the memory behind the frame. On MURMULATOR 2.0
  the output is on GP6..13 (`drivers/tv/tv.h:8`), the pins of the SD card, the
  PSRAM and the sound; the connector is on GP12..19. NTSC only.
- [ ] TFT (`-DTFT=ON`, ST7789 and ILI9341): wrong colours of every built-in
  palette. `RGB888()` gives RGB565 in this build
  (`drivers/st7789/st7789.h:34`), and `apply_rgb()` takes the value of
  `src/main.cpp:649` apart as 24 bits. `lcd_set_window()` never writes the
  high bytes of the columns (`drivers/st7789/st7789.c:105`). The palette and
  `refresh_lcd()` are in SCRATCH_Y (`drivers/st7789/st7789.c:45`, `:228`): as
  `Release` it does not link. The SPI clock is clk_sys / 6
  (`drivers/st7789/st7789.c:32`).
- [ ] TV and TFT have no scaling (1:1), no gray lines and no Demo title,
  countdown and REC timer.
- [ ] Olimex PICO-PC with VGA and TV-SOFT: they do not build, pico-launcher
  has only HDMI for this board. Its audio jack is PWM.
- [ ] Waveshare RP2350-PiZero with VGA and TV-SOFT: the board has only an
  HDMI connector. Waveshare RP2040-PiZero (`z0p1`): pico-launcher has no
  profile for it.
- [ ] `build_all.bat` is older than the launcher inside the firmware: it asks
  for the PICO-PC with VGA and TV-SOFT and for `z0p1`, and stops at the first
  of them.

## ROMs and SD-card layout

ROM files are loaded from:

```text
/WATARA/
```

Supported ROM extensions are `.sv` and `.bin`.

Save states and input recordings are persistent emulator data stored separately from ROMs:

```text
/.config/watara/             Save states (.save)
/.config/watara/replay/      Input recordings (.wvr)
```

A save state uses the original ROM filename (including `.sv` or `.bin`):
`<rom-filename>.save` for slot 0, or `<rom-filename>_<slot>.save` for numbered slots.
A recording is named `<rom-filename>.wvr`. Starting a new recording for the
same ROM replaces its existing `.wvr` file.

Per-platform/per-video emulator settings are stored in:

```text
/.config/watara/<platform>/<video>/emulator.cfg
```

Platform names:

```text
m1p1  MURMULATOR 1.x / RP2040
m2p1  MURMULATOR 2.0 / RP2040
pcp1  Olimex RP2040-PICO-PC / RP2040
z0p1  Waveshare RP2040-PiZero
m1p2  MURMULATOR 1.x / RP2350
m2p2  MURMULATOR 2.0 / RP2350
pcp2  Olimex RP2040-PICO-PC / RP2350
z0p2  Waveshare RP2350-PiZero
```

Video names are `vga`, `hdmi` and `softtv`.

`/tmp` is reserved for temporary filesystem objects. Persistent emulator data must not be stored there.

## ROM storage

On RP2350 boards with supported QSPI PSRAM, ROMs are loaded directly into PSRAM. The file browser shows `PSRAM` when this path is active.

When PSRAM is unavailable, ROMs use the flash storage area. Flash programming compares sectors first and erases/programs only sectors that actually changed. Programmed sectors are verified after writing; a failed load is reported instead of being treated as a valid cartridge. The file browser shows `FLASH` for this path.

## Display modes

VGA supports:

- Native
- Bezel

HDMI and TV-SOFT support:

- Native
- Bezel
- 4:3 fullscreen

The built-in Watara/Supervision bezel is preserved; no external Gamate-style backplane is used.

VGA also supports vertical/horizontal gray-line simulation with configurable intensity. HDMI supports horizontal gray lines. TV-SOFT intentionally does not use gray lines because composite resampling/chroma processing makes the logical pattern unsuitable for that output path.

## TV-SOFT

TV-SOFT supports PAL and NTSC with persistent TV-system selection. The `Colors` setting is also persistent. The software composite renderer includes the corrected text-mode width and color/phase handling used by the current menu/file-browser UI.

## Demo mode

Demo mode automatically walks through the cartridges of a directory in alphabetical order: the directory the browser shows (`B` there, or Start Demo in the menu opened from the browser) or the one of the running cartridge (Start Demo in a game). The selected duration is persistent. Available per-game durations are:

- 15 seconds
- 30 seconds
- 45 seconds
- 1 minute
- 2 minutes
- 3 minutes
- 5 minutes
- 10 minutes

The active cartridge name is shown along the bottom of the output while Demo mode is running. If a cartridge cannot be loaded, Demo mode briefly shows the load error, skips that cartridge and continues with the next one. Entering the file browser clears the active Demo state so Demo cannot remain latched after an unrelated exit from emulation.

## File browser controls

The file browser and the SD, keyboard and gamepad services come from the `launcher` submodule (pico-launcher Common), as in the Game Boy, WonderSwan and Gamate emulators. USB gamepads (XInput, DualShock 4 / DualSense, HID pads) are read by Common too and act as an SNES pad on port 1. Murmulator I2C joysticks on the NES connector (Wii, PCF8574/PCF8575 and MCP23017 button boards, NES and SEGA pads through them) are found at power-on and read the same way. Select a `.sv` or `.bin` cartridge and use:

- `Start` / `Enter`: run the selected ROM normally.
- `R`: run the selected ROM and start a new input recording (overwrites its existing `.wvr`).
- `P`: run the selected ROM and play back its saved `.wvr` recording.
- `B` / `X` (`A` / `Z` with Swap AB): Demo mode of this directory.
- `Select` / `Backspace` / `Esc`: back to the running game (over a game).
- `F10` / `Start+Select`: settings (over a running game: then the game).
- `PageUp` / `PageDown`, `Home` / `End`, `F1` help, `F3` / `F4` view / edit, `F8` delete.
- A `.uf2` file: flashed by the launcher. When the launcher started this firmware, it gets control at once (settings saved, SD unmounted, reset). Otherwise (flashed by BOOTSEL) the copy of the launcher inside this firmware (RP2040 and RP2350) is used: it stays in the lower flash and is copied to the top 256 KB only when a `.uf2` is chosen, where it flashes the file; starting the emulator writes nothing there (as pico-nes). The top flash is identified first: Murmulator OS / MOS2 is kept (run the `.uf2` from the OS or by BOOTSEL), unknown data is overwritten only after a "Yes". A cartridge in flash never reaches the last 260 KB of the chip; its size is read from the JEDEC ID.
- `Ctrl+Home`: restart with the firmware's default clock settings.
 `P` continues to act as the in-game `B` key **outside** the file browser.

## Input recording and playback

Recording stores **input changes indexed by emulated frame**, not timestamps from the
wall clock. Input from the keyboard and controller is combined before it is sent
to the Supervision core. During playback, recorded input drives the emulated game;
live game-button input does not replace it. At the end of the recorded frames,
normal live input resumes.

Recording displays `REC HH:MM:SS` in the existing title-overlay area, updated
from emulated frame count (60 frames per displayed second). There is no `PLAY`
overlay. Demo mode retains its original cartridge-name display.

The recording is periodically synchronized to the SD card every 60 emulated
frames and when recording ends. A watchdog reset can therefore lose the most
recent, not-yet-synchronized portion. A recording belongs to a specific ROM
filename and size; playback checks both against the recording header.

## Save states and replay timeline

The emulator supports numbered save-state slots in the menu and keyboard quick
save/load shortcuts:

- `Ctrl+F1` through `Ctrl+F8`: save to the corresponding slot.
- `Alt+F1` through `Alt+F8`: load the corresponding slot.
- Gamepad `Start+Down` / `Start+Up`: quick save / load of the current slot (as in pico-nes). Hold the direction first, then press Start; Start, Up and Down are hidden from the game until released.

## Palette hotkeys

- `F1` ... `F4`: a new random colour of one shade (RGB0 ... RGB3); nothing is saved or linked, the Palette setting stays as it is.
- `F6`: new random colours of all four shades on the fly; the Palette setting stays as it is, nothing is saved.
- `F7`: new random colours as Palette: CUSTOM, saved for this game.
- `F8`: save the current game's palette as its `.ini`.
- `F9`: the default palette.

A game's `.ini` palette applies to that cartridge only: the next one (in Demo mode too) starts from the Palette setting again, and the settings never take a game's colours.

## Settings menu

The same order as the other murmHandheld emulators: Return to game, Save state / Load state, Reset to ROM select, Start recording game / Play recording game (as R / P in the browser: the cartridge under the browser cursor when the menu was opened from the browser, otherwise the running one), Demo game time, Demo name OSD, Start Demo, the settings, Clocks, **Unlink all sticky game palettes** (every `/.config/watara/<game>.ini` is moved to `/.config/watara/unlinked/`, kept on the card) and **Hard Reset** last (Return to launcher with `/.firmware`).

## Activity LED

The built-in LED is on only while the SD card is accessed or the flash is erased or programmed (a cartridge written to the flash, the settings and saves on the card); XIP reads of the flash and the PSRAM do not light it.

Files are read and written in `/.config/watara/`, not `/WATARA/`. The directory
is created when necessary. Existing `.save` files previously written to
`/WATARA/` must be moved manually if they are still needed.

While recording, a save state also contains the recording session ID, emulated
frame and `.wvr` file position. Loading a state **from the same recording
session** restores that position, truncates input events from the abandoned
future and continues recording a new branch. Loading a state without compatible
recording metadata does not preserve the current recording timeline. The normal
Supervision state remains the first part of the `.save` file, with replay
metadata appended afterward.

Quick save/load does not remount FatFs while a recording file is open. Entering
the file browser ends the current recording or playback session; leaving Demo
mode via quick save/load continues to clear Demo state.

## Configuration format

The current settings format is **version 4**. It includes Demo duration,
TV-SOFT `Colors`, and custom-palette preset indices alongside the other
settings. Configuration reads are strict: settings files with an older version
or an unexpected size are not accepted. Configuration writes are considered
successful only if the complete settings block is written and the file closes
successfully. Saving configuration does not remount an already mounted SD
volume, so an open replay file is not invalidated.

## Clocking

The normal default system clock is 366 MHz for VGA and TV-SOFT builds. HDMI builds use 378 MHz, which gives an exact 1.5 divider for the 252 MHz HDMI PIO clock. The special RP2040 `CPU_FREQ` build path remains unchanged.

The Clocks screen replaces Overclocking. Select CPU frequency, flash limit
(RP2350) or flash divider (RP2040), PSRAM limit when available, and RP2350
core voltage (Auto or 1.30 to 1.80 V). Actual clock rates are shown below
the settings. Left/Right changes a value; A/Start applies the selection
and B/Select returns, saving successfully applied clocks.

Clock settings are stored in `/.config/watara/<platform>/<video>/clocks.cfg`,
independently of the existing `emulator.cfg`. Ctrl+Home or holding Select
at power-on restores and saves the firmware defaults. Overclocking and
overvoltage are outside rated operating conditions and may damage hardware.

Opening the file browser stops recording/playback, as before. Returning
to the same game via settings preserves the emulator state and pauses the
Demo countdown for the entire browser/settings visit.

## MURMULATOR 2 audio

For MURMULATOR 2, PWM stereo uses GP10/GP11. This avoids GP8, which is used as the RP2350A QSPI PSRAM CS1 pin. The audio default configuration now derives the PWM data/clock pair from `AUDIO_PWM_PIN` when PWM output is selected.

## Building

The project uses Raspberry Pi Pico SDK 2.2.0, CMake and the ARM GCC toolchain supplied by the Pico VS Code environment. Initialize the pinned `launcher` submodule first:

```sh
git submodule update --init --recursive
```

Configure then checks out the current pico-launcher `main` in `launcher/`
(CMake option `LAUNCHER_FOLLOW_MAIN`, ON by default), so a launcher change
needs no new submodule revision here. Without network or with local changes
in `launcher/` the build uses what is checked out; `-DLAUNCHER_FOLLOW_MAIN=OFF`
builds the recorded revision (release builds).

One build is chosen by `PICO_PLATFORM`, `PICO_BOARD` and the options `VGA`,
`HDMI`, `SOFTTV` and `I2S` (PWM when it is off), for example:

```bat
cmake -S . -B build\m2p2-hdmi-i2s -G Ninja -DCMAKE_BUILD_TYPE=MinSizeRel ^
  -DPICO_PLATFORM=rp2350 -DPICO_BOARD=murmulator2 -DLAUNCHER_FOLLOW_MAIN=OFF ^
  -DHDMI=ON -DVGA=OFF -DSOFTTV=OFF -DI2S=ON
cmake --build build\m2p2-hdmi-i2s
```

`build_all.bat` (Windows) locates CMake and Ninja from PATH or the Pico SDK
installation under `%USERPROFILE%\.pico-sdk` and builds a matrix in
independent build directories; see "TODO" for what it still asks for.

## Firmware file names

`<prefix>-watara-<video>-<sound>-<version>.uf2`; the prefixes, the video and
the sound outputs are listed in "Builds". Examples:

```text
m1p1-watara-VGA-PWM-2.3.4.uf2
m2p2-watara-HDMI-I2S-2.3.4.uf2
m2p1-watara-TV-SOFT-I2S-2.3.4.uf2
z0p2-watara-HDMI-PWM-2.3.4.uf2
```

## Credits

Based on the [Potator](https://git.libretro.com/libretro/potator) Watara Supervision emulator core.

MURMULATOR hardware project: [MURMULATOR classical scheme](https://github.com/AlexEkb4ever/MURMULATOR_classical_scheme).
