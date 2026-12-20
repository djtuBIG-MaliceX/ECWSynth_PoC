# ECWSynth (CLI POC for reviving the Creative S/W Synth)

**WARNING: This is a **proof-of-concept** codebase and is not intended for serious production use.**

ECWSynth is a cross-platform host for the Creative S/W Synth / Ensoniq AudioPCI 64 / SB PCI 128 **MIDI software synthesizer**. This repo exists and is intended for use without having to fire up an old Win9x virtual machine, emulator or your old box from the 90s/early 2000s.

The way this works is it takes the original Creative driver code and runs it either inside an emulated x86 environment (Unicorn) or natively in a 32-bit Windows process (direct-linked into the C++ CLI/VST2, or via `native/bin/ecwsynth-worker.exe` for the Python CLI and 64-bit/POSIX C++ CLI builds). Both the Win9x VxD (`CTAUD9X.VXD`, default) and the WDM driver (`CTAUD2K.SYS`, selectable with `--driver wdm`) contain the ECW sample-bank loader and software synthesizer; either driver loads and parses `DEFAULT.ECW` itself. There is no reimplemented ECW parser in this project. MIDI input is taken from a live MIDI port through `python-rtmidi` (WinMM on Windows, CoreMIDI on macOS, ALSA/JACK on Linux) or a Standard MIDI File. The rendered 22,050 Hz stereo PCM is sent to an audio output device and/or captured to a WAV file.

Front-ends provided:

- **Python CLI** (`synth_cli.py`) — Unicorn or native-worker backend, existing behavior unchanged.
- **C++ CLI** (`ecwsynth`) — native C++ port with a direct-linked 32-bit Windows build (no worker) and worker-backed 64-bit/POSIX builds; supports live MIDI/audio and offline WAV/MIDI-file rendering.
- **VST2 instrument** (`ECWSynth.dll`) — 32-bit Windows VST 2.4 DLL built directly against the native core.

`CTAUDFX.DLL` is Creative's DirectX/DMO effects plug-in ("Creative SB FX Plug-in"), not the WDM wavetable synth. The WDM synth engine lives in `CTAUD2K.SYS`.

With `--engine auto` (the default), the CLI uses the native worker when `native/bin/ecwsynth-worker.exe` is present, and otherwise falls back to Unicorn. `--engine native` forces the worker; `--engine unicorn` forces emulation. The native worker is built from the portable C++ core in `native/` (same design idea as SYXG100-Hybrid: map the original driver at fixed addresses, service its OS imports, and reuse the driver's real synth code).

## Requirements

- Python environment: dependencies are declared in `pyproject.toml`/`uv.lock`. A Windows `.venv` is included for immediate use; on Linux, let uv create/use the matching environment or recreate it with pip. The dependency list is:
  - `unicorn` — x86 emulation
  - `capstone` — call-site stack-cleanup detection for stub returns
  - `numpy` — PCM handling
  - `sounddevice` — PortAudio output on Windows and Linux
  - `mido` — Standard MIDI File parsing for `--midi-file`
  - `python-rtmidi` — live MIDI input
- Optional native engine: `native/bin/ecwsynth-worker.exe`, a 32-bit Windows console executable built from `native/`. On Windows it runs directly; on Linux/macOS it runs under Wine (`wine`/`wine64`). If it is absent, `--engine auto` uses the Unicorn path. Build it with a MinGW-w64 i686 toolchain and CMake:
  ```bash
  # MSYS2 MinGW32 shell on Windows (or cross-compile with i686-w64-mingw32-*)
  cd native
  cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
  cmake --build build -j4
  ```
  CMake installs the worker to `native/bin/ecwsynth-worker.exe`; set `ECWSYNTH_NATIVE_WORKER` to an alternate binary path if needed.
- Required files to be placed in `driver/` folder:
  - `driver/CTAUD9X.VXD` — Creative AudioPCI VxD containing the ECW loader and software synth.
  - `driver/CTAUD2K.SYS` — Creative WDM audio driver containing the equivalent ECW loader/software synth (`--driver wdm`).
  - `driver/DEFAULT.ECW` — default 2 MB ECW sound bank.
  - `driver/eapci4m.ecw` — (Optional) 4 MB ECW sound bank.
  - `driver/eapci8m.ecw` — (Optional) 8 MB ECW sound bank.
  The scripts default to `driver/CTAUD9X.VXD` (or `driver/CTAUD2K.SYS` with `--driver wdm`) and `driver/DEFAULT.ECW`; no external driver installation or paths are needed. Select another bank with `--ecw`, e.g. `--ecw driver\eapci8m.ecw`.
- Tested with:
  - Windows 11 x64
  - Debian 13 Linux with an ALSA sequencer/JACK MIDI source.

Using [uv](https://github.com/astral-sh/uv) (if installed, this creates/uses `.venv` from `pyproject.toml` and `uv.lock`):

```bash
# Windows or Linux
uv run python synth_cli.py --run
```

Recreating with pip:

```bash
python -m venv .venv
.venv\Scripts\python.exe -m pip install capstone mido numpy sounddevice unicorn python-rtmidi
```

On Linux/macOS the equivalent paths are `.venv/bin/python`:

```bash
python -m venv .venv
.venv/bin/python -m pip install capstone mido numpy sounddevice unicorn python-rtmidi
```

Debian/Ubuntu systems may also need PortAudio and ALSA/JACK development headers if `python-rtmidi` must build from source: `sudo apt install libportaudio2 libasound2-dev libjack-jackd2-dev`.

`python synth_cli.py --run` also works with your system Python: if a required module is missing, the script automatically re-executes itself with the local `.venv` interpreter when one exists.

## C++ CLI and VST2 DLL

The root `CMakeLists.txt` builds the C++ host. Use MinGW-w64 i686 for the recommended 32-bit Windows build:

```bash
# 32-bit Windows: direct-linked CLI + 32-bit VST2 DLL + native worker for Python
cmake -S . -B build-win32 -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=i686-w64-mingw32-g++ \
  -DCMAKE_ASM_COMPILER=i686-w64-mingw32-gcc
cmake --build build-win32 -j4
```

Outputs:

- `build-win32/bin/ecwsynth.exe` — 32-bit C++ CLI linked directly against the native driver core.
- `build-win32/bin/ECWSynth.dll` — 32-bit Windows VST2 instrument (VST 2.4 ABI).
- `native/bin/ecwsynth-worker.exe` — 32-bit worker used by Python and 64-bit/POSIX CLI builds.

A 64-bit Windows CLI build compiles without the 32-bit core and runs the 32-bit worker (`ecwsynth-worker.exe`). It has **no Unicorn fallback**: if the worker cannot be found/started, the CLI fails to start. The VST2 DLL is only built for 32-bit Windows targets.

```bash
# 64-bit Windows worker-mode CLI (requires native/bin/ecwsynth-worker.exe)
cmake -S . -B build-win64 -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++
cmake --build build-win64 -j4
```

Linux/macOS builds are supported for the CLI (the VST2 target is Windows-only). On POSIX the 32-bit worker is run under Wine (`wine`/`wine64`) and uses the same fixed-address native core:

```bash
# Debian/Ubuntu may need libasound2-dev for live ALSA audio/MIDI
cmake -S . -B build-linux -DCMAKE_BUILD_TYPE=Release
cmake --build build-linux -j4
```

C++ CLI examples:

```bash
# Offline test note to WAV (32-bit direct or worker-backed depending on build)
./build-win32/bin/ecwsynth.exe --driver wdm --wav out.wav --test-note --seconds 1.0 --no-audio

# Standard MIDI File offline render
./build-win32/bin/ecwsynth.exe --wav song.wav --midi-file song.mid --no-audio

# Live MIDI/audio (--midi/--audio indices or substrings from --list-devices)
./build-win32/bin/ecwsynth.exe --list-devices
./build-win32/bin/ecwsynth.exe --run --midi "loopMIDI Port" --reverb 2 --chorus 1
```

The C++ CLI accepts the same main options as the Python CLI (`--driver`, `--vxd`, `--wdm`, `--ecw`, `--wav`, `--midi-file`, `--tail`, `--test-note`, `--note`, `--velocity`, `--hold`, `--seconds`, `--reverb`, `--chorus`, `--spatial`, `--samplerate`, `--prebuffer-ms`, `--no-audio`, `--midi`, `--audio`, `--sysex`, `--run`, `--list-devices`). `--engine auto|native` selects native; `--engine unicorn` is Python-only and is a no-op for C++ builds (they always use the native engine). Realtime waveOut playback prebuffers `--prebuffer-ms` milliseconds (default 100) before starting and uses a 1 ms timer period to avoid 22050 Hz underruns.

Both the CLI and VST2 DLL resolve `driver/` assets (and `config.ini`) relative to the executable/DLL directory and its ancestors first, then the current working directory as a fallback. `config.ini` supplies defaults; CLI options override it (VST2 environment variables `ECWSYNTH_*` override it). Supported keys: `driver=vxd|wdm`, `engine=auto|native|unicorn` (`unicorn` is a no-op for all C++ builds; only the Python CLI uses Unicorn), `vxd=`, `wdm=`, `ecw=`, `midi_backend=`, `midi=`, `audio=`, `samplerate=`, `prebuffer_ms=`, `reverb=0..3`, `chorus=0..3`, `spatial=0..3`, and for the VST `gain=0..100` (percent). Relative paths in `config.ini` resolve from the config file's directory. `ECWSYNTH_CONFIG` can point at an explicit config file.

### VST2 DLL (`ECWSynth.dll`)

- 32-bit Windows VST 2.4 instrument (`VSTPluginMain` export, no editor UI).
- Uses the real Creative driver directly in-process; no worker or Unicorn dependency in the 32-bit DLL.
- Default bank/driver lookup searches `driver/` relative to `ECWSynth.dll` and its ancestors first, then the current directory as a fallback (shared resolver with the CLI). Override with `config.ini` next to the DLL or:
  - `ECWSYNTH_DRIVER=vxd|wdm` (default `vxd`)
  - `ECWSYNTH_VXD`, `ECWSYNTH_WDM`, `ECWSYNTH_ECW`
  - `ECWSYNTH_CONFIG` (explicit config.ini path)
- Parameters: `Reverb` (0..3), `Chorus` (0..3), `Spatial` (0..3), `Gain` (0..1 linear). Chunk save/restore stores these parameters. `config.ini` initializes these parameters (and `samplerate` as the initial host-rate fallback) for hosts without a UI; `engine=unicorn` is a no-op for C++ builds. MIDI input is accepted via `processEvents` (short channel messages and GM reset SysEx); the host must be a synth host (`isSynth`, 16 MIDI input channels, 2 float outputs).
- The synthetic sample rate is resampled from 22,050 Hz to the host rate set via `effSetSampleRate`.
- VST2 supports multiple simultaneous in-process synth instances (used by VST MIDI Driver and foo_midi, which create 2-3 copies of the same plugin) with no artificial instance cap; the only limit is the 32-bit process address space (each instance reserves a 64 MiB arena). Each instance maps its driver image and arena at allocation time and applies LE/PE relocations for the chosen base; the first instance tries the canonical `0x30000000` image / `0x40000000` arena first for byte-identical parity, while all other instances (and the first on collision) use arbitrary `VirtualAlloc` addresses. Output for the first instance remains byte-identical to the single-instance path.

## Quick start

`uv run python synth_cli.py` (or `.venv/bin/python synth_cli.py`).

From this folder:

```powershell
# No arguments: print the full usage/help prompt
uv run synth_cli.py

# See all supported arguments and examples (same as no arguments)
uv run synth_cli.py --help

# See available MIDI inputs and audio outputs
uv run synth_cli.py --list-devices

# Run with automatic MIDI input selection
uv run synth_cli.py --run

# Force the native worker (or emulator)
uv run synth_cli.py --engine native --test-note --seconds 1 --no-audio --wav native.wav
uv run synth_cli.py --engine unicorn --test-note --seconds 1 --no-audio --wav emu.wav
```

By default, `--midi` and `--audio` both use numeric index `0` into the currently available device lists. Run `--list-devices` to query the current 0-based MIDI input and stereo audio output lists. Name substrings are also accepted for convenience.

## WAV logging during real-time runs

Press `W` in the terminal while a real-time run is active to toggle WAV logging:

- Starting logging creates `ecwsynth_output_YYYYMMDD_N.wav` in the current working directory. `N` starts at `1` and increases past the highest matching date/index file already present.
- Pressing `W` again stops and finalizes the file. Pressing `W` a third time starts a new auto-numbered file.
- If `--wav PATH` was supplied, that file starts recording immediately; pressing `W` stops it, and pressing `W` again starts an auto-numbered file.
- `Ctrl+C` stops the run and finalizes any active WAV file.

Recorded WAVs are always the synth's native stereo 16-bit 22,050 Hz output, even if speakers are playing a resampled rate.

## Software post-effects

The driver's software synth has real post-processing DSP after the voice mix: chorus, reverb, and two stereo/spatializer modes. These are not loaded from the ECW bank and the driver does not respond to MIDI CC91/CC93 directly, so the CLI exposes the driver's renderer flags:

| Option | Values | Effect |
|---|---|---|
| `--reverb 0-3` | `0` off; `1` low, `2` medium, `3` high | Multi-tap comb/allpass reverb with feedback |
| `--chorus 0-3` | `0` off; `1` low gain, `2` full gain, `3` same as `1` | LFO-modulated delayed stereo chorus |
| `--spatial 0-3` | `0` off; `1`/`2` stereo modes; `3` bypass | Stereo/spatializer modes |

Examples:

```powershell
# Reverb and chorus while running live
.venv\Scripts\python.exe synth_cli.py --run --reverb 2 --chorus 1

# Offline MIDI-file render with effects
.venv\Scripts\python.exe synth_cli.py --wav song.wav --midi-file song.mid --reverb 3 --chorus 2
```

With effects off, the driver output is dry and left/right are identical. Reverb adds a decaying tail after note-off; chorus/spatializer make left and right differ.

## MIDI pitch-bend range (RPN 0/0)

The driver implements standard MIDI RPN 0/0 pitch-bend sensitivity natively:

```text
CC101 = 0     (RPN MSB)
CC100 = 0     (RPN LSB)
CC6   = N     (pitch-bend range in semitones)
```

- Default range is `2` semitones.
- `CC6` is a 7-bit data byte, so accepted values are `0..127`. The driver does **not** clamp to 24; values above 24 are stored and applied (extreme values can hit the synth's frequency clamp/alias).
- Data Entry LSB (`CC38`) is ignored; range is integer semitones only.
- The host passes these CC messages straight through, including for `--midi-file` and live MIDI input.

## SysEx and GM Reset

The CLI accepts SysEx from live MIDI inputs (RtMidi SysEx events on Windows, macOS, and Linux) and from Standard MIDI Files. Neither `CTAUD9X.VXD` nor `CTAUD2K.SYS` has a SysEx dispatcher, so general SysEx cannot be rendered by the drivers directly. The host handles General MIDI reset SysEx:

```text
F0 7E 7F 09 01 F7   (GM System On / GM reset)
F0 7E 7F 09 03 F7   (GM2 System On)
F0 7E 7F 09 02 F7   (GM System Off)
```

When one of these arrives, `send_sysex()` translates it into driver-supported short messages: all sound off / all notes off, reset controllers, GM channel defaults (volume `100`, pan center `64`, expression `127`, modulation/breath/pedals off), pitch-bend center, Bank 0 / Program 0, and pitch-bend range `2` semitones for every channel.

To transmit SysEx explicitly from the CLI at startup:

```powershell
python synth_cli.py --run --sysex "F0 7E 7F 09 01 F7"
```

Other SysEx messages are accepted by the input layers and passed to `send_sysex()`, but are not implemented by the driver synth engines; the CLI reports an unhandled-SysEx note instead of silently pretending they rendered. MIDI-file SysEx messages are included in the event timeline (not skipped).

## Common commands

```powershell
# Explicit MIDI input and audio output (indices from --list-devices)
.venv\Scripts\python.exe synth_cli.py --midi 0 --audio 0

# Select a MIDI backend explicitly
.venv\Scripts\python.exe synth_cli.py --run --midi-backend auto

# Play a scheduled test note (no MIDI input required)
.venv\Scripts\python.exe synth_cli.py --test-note --seconds 2 --note 60 --velocity 100 --hold 0.8

# Play a test note and record it (also plays to speakers if available)
.venv\Scripts\python.exe synth_cli.py --wav test_note.wav --test-note --seconds 2 --note 60

# Run live MIDI, play to speakers if available, and record to a WAV until Ctrl+C
.venv\Scripts\python.exe synth_cli.py --wav midi_capture.wav --run

# Run live MIDI and record to a WAV without opening an audio output device
.venv\Scripts\python.exe synth_cli.py --wav midi_capture.wav --run --no-audio

# Render a Standard MIDI File offline to a WAV
.venv\Scripts\python.exe synth_cli.py --wav song.wav --midi-file song.mid

# Render with software reverb/chorus
.venv\Scripts\python.exe synth_cli.py --wav song.wav --midi-file song.mid --reverb 3 --chorus 2

# Transmit a GM reset SysEx at startup
.venv\Scripts\python.exe synth_cli.py --run --sysex "F0 7E 7F 09 01 F7"

# Force an output sample rate (the CLI resamples from 22,050 Hz)
.venv\Scripts\python.exe synth_cli.py --test-note --seconds 1.2 --samplerate 48000

# Point at different driver/bank files
.venv\Scripts\python.exe synth_cli.py --vxd "D:\path\CTAUD9X.VXD" --ecw "D:\path\DEFAULT.ECW"

# Use the WDM driver engine instead of the VxD
.venv\Scripts\python.exe synth_cli.py --driver wdm --wav wdm_out.wav --test-note --seconds 1.2 --no-audio

# Run the WDM engine natively and render without Unicorn
.venv\Scripts\python.exe synth_cli.py --driver wdm --engine native --wav wdm_native.wav --test-note --seconds 1.2 --no-audio
```

Press `Ctrl+C` to stop a realtime session.

## Options

| Option | Description |
|---|---|
| `-h`, `--help` | Print the full usage/help message with all supported arguments and examples, then exit. |
| `--usage` | Alias for `--help` listing all supported arguments and examples. (`-?` and `/?` are also accepted.) |
| `--list-devices` | Print currently available MIDI inputs (`python-rtmidi`: WinMM on Windows, CoreMIDI on macOS, ALSA/JACK on Linux) and stereo audio outputs with 0-based indices, then exit. |
| `--run` | Start playback using default MIDI/audio indices (`0`) or explicit `--midi`/`--audio` values. Required when no other run option is given, because invoking `synth_cli.py` with no arguments prints the usage/help prompt. |
| `--midi-backend BACKEND` | MIDI backend: `auto` or `rtmidi`. `python-rtmidi` is the only backend on all platforms; `auto` and `rtmidi` are equivalent. |
| `--midi SPEC` | MIDI input device index (0-based) or name substring within the selected backend. Default: `0`. |
| `--sysex HEX` | Transmit a SysEx message at startup (hex bytes including `F0`/`F7`; repeatable). GM System On/Off is translated to driver messages. |
| `--audio SPEC` | Audio output device index (0-based) or name substring. Default: `0`. |
| `--samplerate HZ` | Output sample rate. Default: 22,050 if supported, else a supported rate with linear resampling. |
| `--driver vxd|wdm` | Synth driver engine: `vxd` (`CTAUD9X.VXD`, default) or `wdm` (`CTAUD2K.SYS`). |
| `--engine auto|unicorn|native` | Execution backend: `auto` (default) uses `native/bin/ecwsynth-worker.exe` when available and otherwise Unicorn; `unicorn` forces emulation; `native` requires the native worker. |
| `--vxd PATH` | Path to `CTAUD9X.VXD` for `--driver vxd`. Defaults to `driver\CTAUD9X.VXD` beside this script. |
| `--wdm PATH` | Path to `CTAUD2K.SYS` for `--driver wdm`. Defaults to `driver\CTAUD2K.SYS` beside this script. |
| `--ecw PATH` | Path to the ECW bank. Defaults to `driver\DEFAULT.ECW` beside this script. |
| `--wav PATH` | Record to WAV while running. Live runs also play audio when available and continue until `Ctrl+C` unless `--seconds` is set. With `--midi-file`, renders offline. |
| `--no-audio` | Do not open an audio output device. Useful with `--wav` for live capture or offline rendering. |
| `--midi-file PATH` | Render a Standard MIDI File offline to the `--wav` path. Requires `--wav`; live `--midi` input is ignored. |
| `--tail SECONDS` | Seconds to render after the last MIDI-file event in offline mode (default `1.5`). |
| `--test-note` | Send a scheduled note-on/note-off instead of using MIDI input. |
| `--note N` | Test note number (default `60`, middle C). |
| `--velocity V` | Test note velocity (default `100`). |
| `--hold SECONDS` | Test note hold duration before note-off (default `0.8`). |
| `--seconds SECONDS` | Run duration. `0` means run until `Ctrl+C`; `--test-note` defaults to 2 seconds; MIDI-file mode defaults to file length plus `--tail`. |
| `--reverb 0-3` | Software reverb level: `0` off, `1..3` increasing wet level (default `0`). |
| `--chorus 0-3` | Software chorus level: `0` off, `1` low, `2` full, `3` same as `1` (default `0`). |
| `--spatial 0-3` | Stereo/spatializer mode: `0` off, `1`/`2` modes, `3` bypass (default `0`). |

## How it works

`CTAUD9X.VXD` contains the ECW sample-bank loader and software synthesizer implementation; `CTSYN.DRV` is the small MME wrapper around that VxD. The WDM driver `CTAUD2K.SYS` contains the same synthesizer implementation behind a 32-bit WDM/COM-style object. This POC drives either driver's synth object directly:

1. Boots `CTAUD9X.VXD` in Unicorn using minimal Win9x VxD/COS shims, or maps `CTAUD2K.SYS` as a PE image and stubs its kernel pool imports (`ExAllocatePoolWithTag`/`ExFreePool`).
2. Creates the driver's ECW synth object through its own factory (`0x30560` in the VxD, `0x37093` in the WDM driver) using fake IFA/IFB/IFC/ENG/STR service interfaces.
3. Initializes the synth state and calls its ECW-loading start path, letting the driver open and parse `DEFAULT.ECW` through the same shimmed file APIs.
4. Sends short MIDI messages from the selected live `python-rtmidi` input port into the driver's synth dispatcher. SysEx messages are accepted from RtMidi; GM reset is translated into driver short messages.
5. Calls the driver's render routine to produce 256-frame stereo 16-bit blocks at 22,050 Hz.
6. Writes those blocks to the audio device or a WAV file.

The **native engine** (`native/`) implements the same driver shims in C++ instead of Python/Unicorn. `native/src/synth_core.cpp` is the reusable `ecw_synth.h` core (`Synth::Impl::create/start/sendMidi/setEffects/render`), with `native/src/image_loader.cpp` loading either the LE VxD or the relocated PE WDM driver. Each instance maps the driver image and a 64 MiB lazily committed arena with `VirtualAlloc`, relocates the driver image for the actual base, and allocates import stubs dynamically; the first instance prefers the canonical `0x30000000` image / `0x40000000` arena bases for byte-identical parity, with arbitrary addresses used for additional instances and on collision. (`VirtualAlloc` mappings are owned by `std::unique_ptr` with a `VirtualFree` deleter; the other shim state uses standard RAII containers.) `ecwsynth-worker.exe` wraps the core in a line/binary stdio protocol; `native_engine.py` is the Python client and exposes the same `CreativeSynth` interface as the Unicorn classes. The native worker does not link Unicorn or Python and is intended as the reusable base for a future VST/plugin loader.

For the same ECW bank, MIDI input, and effect flags, the VxD and WDM engines produce identical PCM output in verification runs, and the native and Unicorn backends are byte-identical (including software effects and the 8 MB ECW bank).

Short MIDI messages supported by the host path include notes, control changes, program changes, and pitch bend. RPN 0/0 (pitch-bend sensitivity) is handled by the driver itself; the host does not parse or rewrite it. The drivers ignore CC91/CC93 for effects, so use `--reverb`/`--chorus` for post-effects. GM reset SysEx is supported via host-side translation; arbitrary SysEx is not handled by the driver synth engines.

## Files

| File | Purpose |
|---|---|
| `synth_cli.py` | Command-line interface, realtime audio, WAV capture/toggle, MIDI-file offline rendering, device/backend selection, resampling. |
| `synth_engine.py` | Unicorn boot sequences, VxD/COS and WDM service stubs, `CreativeSynth`/`CreativeWdmSynth` lifecycle, MIDI send and render API. |
| `midiio.py` | Portable live-MIDI input through `python-rtmidi` (WinMM/CoreMIDI/ALSA/JACK). |
| `le_image.py` | Linear Executable (LE) image loader with relocations/fixups. |
| `pe_image.py` | Minimal 32-bit PE image/import loader used for `CTAUD2K.SYS`. |
| `native_engine.py` | Python client/worker launcher for the native C++ engine (`NativeCreativeSynth`, `NativeCreativeWdmSynth`). |
| `native/CMakeLists.txt` | Build definition for the 32-bit native worker (MinGW-w64 i686). |
| `native/src/ecw_synth.h` | Reusable C++ synth core API for the native worker and future VST/plugin integration. |
| `native/src/synth_core.cpp` | Native VxD/WDM boot, COM/COS/import/int20 shims, MIDI and render paths. |
| `native/src/image_loader.cpp` | LE and PE image loaders, relocations/fixups, and import parsing. |
| `native/src/worker_main.cpp` | Stdio request/response worker entry point. |
| `native/src/x86_helpers.S` | i386 relocatable-import stubs and VxD int20 dispatch helpers. |
| `CMakeLists.txt` | Root C++ build: `ecwsynth` CLI, 32-bit `ECWSynth.dll` VST2, and optional worker target. |
| `cpp/src/` | C++ CLI host, backend (direct/worker), option parser, WAV writer, SMF parser, audio/MIDI backends. |
| `cpp/vst2/` | Minimal independent VST 2.4 ABI header and 32-bit Windows VST2 plugin wrapper. |
| `driver/CTAUD9X.VXD` | Creative AudioPCI VxD used by the emulator. |
| `driver/CTAUD2K.SYS` | Creative WDM driver used with `--driver wdm`. |
| `driver/DEFAULT.ECW` | Default ECW sound bank loaded by the driver. |
| `pyproject.toml` | Project metadata and Python dependencies for uv/pip environments. |
| `uv.lock` | Locked dependency versions generated by uv. |
| `AGENTS.md` | Internal architecture and reverse-engineering notes for agents working on this code. |

## Verification / troubleshooting

If no sound is produced:

1. Run `--list-devices` and confirm the 0-based MIDI input index matches the RtMidi device list. If python-rtmidi failed to import, the listing prints the import error; on Linux, install a C++ toolchain and ALSA/JACK development headers if your Python version has no prebuilt wheel.
2. Test the synth and audio output without MIDI:
   ```powershell
   .venv\Scripts\python.exe synth_cli.py --test-note --seconds 1.2 --note 60
   ```
3. Test offline rendering:
   ```powershell
   .venv\Scripts\python.exe synth_cli.py --wav out.wav --test-note --seconds 1.2 --note 60 --no-audio
   ```
   A working C4 test note produces stereo 22,050 Hz audio with a fundamental near 260–262 Hz and audible release after the note-off.
4. Test offline MIDI-file rendering:
   ```powershell
   .venv\Scripts\python.exe synth_cli.py --wav out.wav --midi-file song.mid --no-audio
   ```
5. Check driver/bank paths with `--vxd`/`--wdm` and `--ecw`. The internal addresses and file API behavior are currently specific to `CTAUD9X.VXD` and `CTAUD2K.SYS`. Try `--driver wdm` to compare against the VxD engine.

C++ CLI/VST smoke checks:

```powershell
# 32-bit direct CLI should produce byte-identical WAV to Python native engine
.\build-win32\bin\ecwsynth.exe --driver wdm --wav cpp.wav --test-note --seconds 0.4 --reverb 2 --chorus 1 --spatial 1 --no-audio
.venv\Scripts\python.exe synth_cli.py --driver wdm --engine native --wav py.wav --test-note --seconds 0.4 --reverb 2 --chorus 1 --spatial 1 --no-audio
fc /b cpp.wav py.wav

# 64-bit CLI must use the worker and fail cleanly when it is unavailable
.\build-win64\bin\ecwsynth.exe --driver wdm --wav cpp64.wav --test-note --seconds 0.4 --no-audio
$env:ECWSYNTH_NATIVE_WORKER = "C:\does\not\exist\ecwsynth-worker.exe"
.\build-win64\bin\ecwsynth.exe --test-note --seconds 0.1 --wav x.wav --no-audio
```

Linux notes:

- Offline rendering, `--test-note`, and MIDI-file rendering use only Python/Unicorn/numpy (or the native worker) and work without a sound card.
- On Linux/macOS, the native worker requires Wine (`wine` or `wine64`) and a worker binary built for 32-bit Windows. If Wine or the worker is unavailable, use `--engine unicorn` or let `auto` fall back to Unicorn. Cross-compile with `i686-w64-mingw32-g++`/`i686-w64-mingw32-gcc` and `-DCMAKE_SYSTEM_NAME=Windows -DCMAKE_CXX_COMPILER=i686-w64-mingw32-g++ -DCMAKE_ASM_COMPILER=i686-w64-mingw32-gcc`.
- Verified in Debian 13 WSL with Wine 10 and a WSL-cross-compiled worker: VxD/WDM native output, effects, and the 8 MB ECW bank are byte-identical to the Windows native worker and Unicorn path.
- The native worker/CLI/VST core maps each instance's driver image and 64 MiB arena at allocation time and relocates the image for the actual base; the first instance prefers canonical `0x30000000` / `0x40000000` bases for parity while additional instances use arbitrary `VirtualAlloc` addresses, and import stubs are dynamically allocated and deduplicated. Driver execution is serialized by a global recursive mutex while per-instance state stays isolated, so the 32-bit C++ CLI and VST2 DLL have no fixed simultaneous-instance cap (limited only by 32-bit virtual address space/allocation success); the Python CLI and 64-bit/POSIX C++ CLI still use the 32-bit worker process.
- Live MIDI uses RtMidi with ALSA by default. A JACK build can also be used when the installed `python-rtmidi` package exposes it; backend probing chooses an API with available ports.
- If ALSA reports `open /dev/snd/seq failed`, the system has no ALSA sequencer endpoint. Enable/load ALSA sequencing, use JACK/virtual MIDI, or test with `--test-note`/`--midi-file` first.
- If `sounddevice` reports `PortAudio library not found`, install PortAudio (`libportaudio2` on Debian/Ubuntu).
- `python-rtmidi` has prebuilt wheels for Python 3.10–3.12; on newer Python versions (including 3.13/3.14) it is built from source. If that build fails, `--list-devices` shows the import error. Install `libasound2-dev` (and optionally `libjack-jackd2-dev`) plus a C++ toolchain on Linux, or use a Python version with a wheel.
- On Windows, the same diagnostic appears if `python-rtmidi` has no wheel for your Python version and no C++ build tools are installed.

Known limitations:

- Live MIDI requires `python-rtmidi` and a working native MIDI endpoint (WinMM on Windows, CoreMIDI on macOS, ALSA sequencer/JACK on Linux).
- General SysEx is not handled by either driver's synth engine (their MIDI dispatchers only accept short channel messages). GM System On/Off reset is translated to driver messages; other SysEx is reported as unhandled. RtMidi SysEx capture is implemented.
- WAV captures are always native 22,050 Hz stereo, even when audio playback uses linear resampling.
- Hardcoded `CTAUD9X.VXD` and `CTAUD2K.SYS` addresses/objects; not a generic VxD/WDM loader. Other driver variants are not supported (yet).
- If the audio device rejects 22,050 Hz, output is linearly resampled rather than using a high-quality resampler.
- The ECW bank path is wired to the source driver `driver/DEFAULT.ECW`; alternate bank loading is possible by passing `--ecw`, but bank-selection MIDI semantics are not exposed as CLI options.
- The WDM driver path uses internal function addresses specific to the source driver `CTAUD2K.SYS`; a different WDM build requires re-mapping those landmarks.
- The native worker is currently 32-bit Windows PE only (Windows native or Wine). A native macOS/Linux Mach-O/ELF port would require a separate execution/calling-convention backend for the x86 driver code.

## AI disclosure and acknowledgements

**Q. This is AI slop isn't it?**

A. Yes it is, so what - it works. Use it or don't.

Much of the analysis was heavily assisted with the following models and tools:
- OpenUncensored variant of Mistral 5's NemoChonk-Nano-95B-A7B
- DeepSeek-4.1-Flash 1214 (both local and opencode console)
- Qwen4-35B-A3B
- oMLX 0.8.7 running on my Mac Studio M3 Ultra 256GB on macOS Tahoe
- oh-my-pi (omp/19.8.2)
- REA 7.0.0
- Ghidra 12.2
- [SYXG100-Hybrid](https://github.com/OnjLouis/syxg100-hybrid), particularly for inspiration around the VXD shims to interface with audio/MIDI and the native fixed-address 32-bit worker/loader architecture.
