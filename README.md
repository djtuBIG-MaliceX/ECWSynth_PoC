# ECWSynth (CLI POC for reviving the Creative S/W Synth)

**WARNING: This is a **proof-of-concept** codebase and is not intended for serious production use.**

ECWSynth is a cross-platform host for the Creative S/W Synth / Ensoniq AudioPCI 64 / SB PCI 128 **MIDI software synthesizer**. This repo exists and is intended for use without having to fire up an old Win9x virtual machine, emulator or your old box from the 90s/early 2000s.

Front-ends provided:

- **Python CLI** (`synth_cli.py`) — Unicorn or native-worker backend; the default `--driver decompiled` mode uses the compiled CTAUD9X reconstruction through the worker.
- **C++ CLI** (`ecwsynth`) — native C++ port. Every build compiles the CTAUD9X reconstruction directly; 32-bit Windows links it as a direct native core, and 64-bit x86 Windows/Linux builds run it in-process by default, using the 32-bit worker process only for explicitly mapped VxD/WDM driver selections. Supports live MIDI/audio and offline WAV/MIDI-file rendering.
- **VST2 instrument** (`ECWSynth.dll`) — Windows VST 2.4 DLL for x86 32/64-bit and ARM64 hosts. All compile the decompiled CTAUD9X reconstruction directly; 64-bit x86 uses the 32-bit worker process only when config explicitly selects mapped VxD or WDM. ARM builds always use the compiled engine and cannot load the original driver files.
- **CLAP plugin** (`ECWSynth.clap`) — multiplatform CLAP instrument for Windows (x86/x64/ARM64), Linux (x86/x64/ARM64/ARMHF), and macOS (`.clap` bundle). No GUI; exposes the same Reverb/Chorus/Spatial/Gain settings, note/MIDI input, GM-reset SysEx, and shared state format as the VST2 plugin. Default compiled-VxD playback works natively on every platform; x86_64 Windows/Linux use the worker only for explicitly mapped VxD/WDM configurations.

`CTAUDFX.DLL` is Creative's DirectX/DMO effects plug-in ("Creative SB FX Plug-in"), not the WDM wavetable synth. The WDM synth engine lives in `CTAUD2K.SYS`.

For the Python CLI, `--driver decompiled` is the default and selects the compiled CTAUD9X reconstruction through the native worker (no `CTAUD9X.VXD` image or Unicorn fallback). `--driver vxd` selects CTAUD9X.VXD: with `--engine unicorn` it boots the original image; with `--engine native`/`auto` and a native worker, supplying an explicit `--vxd PATH` activates the mapped native VxD loader, while omitting the path uses the compiled reconstruction. `--driver wdm` selects CTAUD2K.SYS. `--engine auto` (the default) uses the native worker when `native/bin/ecwsynth-worker.exe` or `driver/ecwsynth-worker.exe` is present, and otherwise falls back to Unicorn for `vxd`/`wdm`; `--engine native` forces the worker; `--engine unicorn` forces emulation and is rejected by `--driver decompiled`. The native worker is built from the portable C++ core in `native/`: the VxD synth is compiled from the decompilation, while the WDM synth maps and relocates `CTAUD2K.SYS` and services its OS imports. C++ builds always use the native engine (no Unicorn fallback): 64-bit x86 Windows/Linux CLI runs the 32-bit worker; 32-bit Windows CLI/VST2 links the native driver core directly; 64-bit x86 VST2 compiles the decompiled VxD directly and uses the worker only for mapped VxD/WDM configs; 32-bit Linux, ARM, and macOS builds compile the CTAUD9X reconstruction directly. ARM builds cannot execute the original x86 driver images.

## Requirements

- Python environment: dependencies are declared in `pyproject.toml`/`uv.lock`. Use [uv](https://github.com/astral-sh/uv) (`uv sync`) or create a virtual environment and install the dependencies with pip (see Quick start). The dependency list is:
  - `unicorn` — x86 emulation
  - `capstone` — call-site stack-cleanup detection for stub returns
  - `numpy` — PCM handling
  - `sounddevice` — PortAudio output on Windows, Linux, and macOS
  - `mido` — Standard MIDI File parsing for `--midi-file`
  - `python-rtmidi` — live MIDI input
- Native engine worker: `ecwsynth-worker.exe`, a 32-bit Windows console executable built from `native/` (source builds place it at `native/bin/ecwsynth-worker.exe`; release archives place it at `driver/ecwsynth-worker.exe`). For the Python CLI it is required for the default `--driver decompiled` path, native WDM, and the explicit mapped native VxD path; `--driver vxd --engine unicorn` remains available for Python Unicorn reference rendering. The 64-bit x86 Windows/Linux C++ CLI and the VST2/CLAP plugins use it only for explicitly mapped VxD/WDM configurations. On Windows it runs directly; on 64-bit x86 Linux it runs under Wine (`wine`/`wine64`). 32-bit Windows/Linux, macOS, and ARM builds use the compiled CTAUD9X engine directly and need no worker. See the Python CLI quick start for a worker-only build, or the C++ section for a full 32-bit build that also produces it; set `ECWSYNTH_NATIVE_WORKER` to an alternate binary path if needed.
- MSYS MinGW installed.
  - probably need `libwinpthread-1.dll` from that to run. Get it [here](https://packages.msys2.org/packages/mingw-w64-x86_64-libwinpthread) if you cbf installing.
- Required files in `driver/`:
  - **Synth engine files:**
    - `driver/CTAUD9X.VXD` — Creative AudioPCI VxD containing the original ECW loader and software synth. Required by Unicorn VxD (`--driver vxd --engine unicorn`) and by the explicitly enabled mapped native VxD loader (`--driver vxd --vxd PATH`, or config `driver=vxd` with `vxd=PATH`); the default `--driver decompiled` path does not read this file.
    - `driver/CTAUD2K.SYS` — Creative WDM driver containing the equivalent ECW loader and software synth; required only when selecting `--driver wdm` (mapped/executed at runtime).
    - Either driver is sufficient on its own: the default `decompiled` engine needs no VxD file, and WDM needs `CTAUD2K.SYS` (for `--driver wdm` or Unicorn parity).
  - **ECW sound bank (provide at least one):**
    - `driver/DEFAULT.ECW` — default 2 MB ECW sound bank used unless another bank is selected.
    - `driver/eapci4m.ecw` — optional 4 MB ECW sound bank.
    - `driver/eapci8m.ecw` — optional 8 MB ECW sound bank.
    - Select an alternate bank with `--ecw PATH`, e.g. `--ecw driver\eapci8m.ecw`.
  No external driver installation or system paths are needed; the host reads the ECW bank directly.
- Tested with:
  - Windows 11 x64
  - Debian 13 Linux with an ALSA sequencer/JACK MIDI source.

## Nightly builds

A GitHub Actions workflow (`.github/workflows/nightly.yml`) builds on pushes to `master` and on manual dispatch. On `master` it replaces the [`Nightly`](https://github.com/djtuBIG-MaliceX/ECWSynth_PoC/releases/tag/nightly) latest release with fresh assets:

- `ECWSynth-windows-x86.zip` — 32-bit Windows CLI, VST2 DLL, and CLAP plugin (compiled engine; no worker)
- `ECWSynth-windows-x64.zip` — 64-bit Windows CLI, VST2 DLL, CLAP plugin, and the 32-bit worker at `driver/ecwsynth-worker.exe`
- `ECWSynth-windows-arm64.zip` — ARM64 Windows CLI, VST2 DLL, and CLAP plugin (compiled engine; no worker)
- `ECWSynth-linux-x86.tar.gz` — 32-bit Linux CLI and CLAP plugin (compiled engine; no worker)
- `ECWSynth-linux-x64.tar.gz` — 64-bit Linux CLI, CLAP plugin, and the 32-bit worker at `driver/ecwsynth-worker.exe` on x86 hosts (Wine required for mapped drivers)
- `ECWSynth-linux-arm64.tar.gz` — ARM64 Linux CLI and CLAP plugin (compiled engine; no worker)
- `ECWSynth-linux-armhf.tar.gz` — ARMHF Linux CLI and CLAP plugin (compiled engine; no worker)
- `ECWSynth-macos.tar.gz` — macOS CLI and CLAP bundle (compiled engine; no worker)
- `SHA256SUMS` — SHA-256 checksums

Every archive includes the sample default `config.ini`, `driver/PLACE_FILES_HERE.md`, and the CLAP plugin (`ECWSynth.clap`; a `.clap` bundle on macOS); place the ECW bank under `driver/`. ARM archives use only the compiled CTAUD9X engine, so original Creative driver files (`CTAUD9X.VXD`/`CTAUD2K.SYS`) are not usable on ARM.

## Quick start

### Python CLI

From this folder, initialize the Python environment once. Using [uv](https://github.com/astral-sh/uv) is recommended (it creates/uses `.venv` from `pyproject.toml` and `uv.lock`):

```powershell
# Option A: uv sync
uv sync

# Option B: standard venv + pip (Windows PowerShell)
python -m venv .venv
.venv\Scripts\Activate.ps1
pip install capstone mido numpy sounddevice unicorn python-rtmidi
```

On Linux/macOS:

```bash
python -m venv .venv
source .venv/bin/activate
pip install capstone mido numpy sounddevice unicorn python-rtmidi
```

Activate the venv whenever you open a new shell: `.venv\Scripts\Activate.ps1` (PowerShell), `.venv\Scripts\activate.bat` (cmd.exe), or `source .venv/bin/activate` (Linux/macOS). Later examples use `python synth_cli.py`; with `uv`, substitute `uv run synth_cli.py`.

Debian/Ubuntu may also need PortAudio and ALSA/JACK development headers if `python-rtmidi` builds from source: `sudo apt install libportaudio2 libasound2-dev libjack-jackd2-dev`.

Optional: build only the 32-bit native worker for the Python CLI (this does not build the C++ CLI or plugins):

```bash
# Run from the MSYS2 MinGW 32-bit shell (or another MinGW-w64 i686 environment)
cd native
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
cd ..
```

The worker lands at `native/bin/ecwsynth-worker.exe`. On Linux/macOS it runs under Wine (`wine`/`wine64`); cross-compile it with the `i686-w64-mingw32` toolchain (see the Linux notes below). Without the worker, `--engine auto` falls back to Unicorn for `vxd`/`wdm`; `--driver decompiled` and `--engine native` require the worker.

Run with `uv` (or activate the venv as above and substitute `python synth_cli.py`):

```powershell
# No arguments: print the full usage/help prompt
uv run synth_cli.py

# See all supported arguments and examples (same as no arguments)
uv run synth_cli.py --help

# See available MIDI inputs and audio outputs
uv run synth_cli.py --list-devices

# Run with automatic MIDI input selection
uv run synth_cli.py --run

# Force the native worker (or emulator), or select the explicit compiled VxD engine
uv run synth_cli.py --engine native --test-note --seconds 1 --no-audio --wav native.wav
uv run synth_cli.py --engine unicorn --test-note --seconds 1 --no-audio --wav emu.wav
uv run synth_cli.py --driver decompiled --test-note --seconds 1 --no-audio --wav decompiled.wav
```

By default, `--midi` and `--audio` both use numeric index `0` into the currently available device lists. Run `--list-devices` to query the current 0-based MIDI input and stereo audio output lists. Name substrings are also accepted for convenience.

### C++ CLI, VST2, and CLAP build

Initialize the dependency submodules once (CLAP headers under `extern/clap`, plus Catch2 for tests):

```bash
git submodule update --init --recursive
```

On Windows, run the 32-bit commands from an **MSYS2 MinGW 32-bit** shell and the 64-bit commands from a **MinGW 64-bit** shell. The explicit `i686-w64-mingw32-*` / `x86_64-w64-mingw32-g++` compiler names also work with another MinGW-w64 distribution.

```bash
# 32-bit Windows: direct-linked CLI + VST2 DLL + CLAP plugin; also builds the
# 32-bit worker used by Python and the 64-bit CLI. Add
# -DECWSYNTH_BUILD_WORKER=OFF when only the direct 32-bit native build is needed.
cmake -S . -B build-win32 -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=i686-w64-mingw32-g++ \
  -DCMAKE_ASM_COMPILER=i686-w64-mingw32-gcc
cmake --build build-win32 -j4

# 64-bit Windows: CLI/VST2/CLAP. The CLI needs the separately built
# 32-bit worker executable at run time only for mapped VxD/WDM selections.
cmake -S . -B build-win64 -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++
cmake --build build-win64 -j4

# Linux (native x86_64 shown; add -m32 compiler/linker flags for i386).
# The x86_64 CLI runs the compiled CTAUD9X engine in-process; mapped
# VxD/WDM driver selections run the 32-bit worker under Wine.
cmake -S . -B build-linux -DCMAKE_BUILD_TYPE=Release
cmake --build build-linux -j4

# Linux/x86_64 without the worker: compile the CTAUD9X reconstruction directly.
# This removes the Wine/worker requirement for decompiled native playback, but
# mapped original CTAUD9X.VXD/CTAUD2K.SYS driver configurations are unavailable.
cmake -S . -B build-linux-direct \
  -DCMAKE_BUILD_TYPE=Release -DECWSYNTH_BUILD_WORKER=OFF
cmake --build build-linux-direct -j4
```

`ECWSYNTH_BUILD_WORKER=OFF` omits the worker target on 32-bit Windows and selects the direct compiled CTAUD9X backend for x86_64 CLI/plugin builds. The worker lands at `native/bin/ecwsynth-worker.exe` when enabled; build it separately for the Python CLI or mapped VxD/WDM support without building every root target:

```bash
# MSYS2 MinGW 32-bit shell, or another i686 Windows cross environment
cmake -S native -B build-worker -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build-worker -j4

# Debian/Ubuntu native Linux cross-compilation of the same 32-bit Windows worker
cmake -S native -B build-worker \
  -DCMAKE_SYSTEM_NAME=Windows \
  -DCMAKE_CXX_COMPILER=i686-w64-mingw32-g++ \
  -DCMAKE_ASM_COMPILER=i686-w64-mingw32-gcc \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build-worker -j4
```

The resulting executable runs directly on Windows x86 and under Wine on 64-bit Linux. On Debian/Ubuntu, the cross-toolchain is usually `g++-mingw-w64-i686`.

## C++ CLI, VST2, and CLAP usage

Build steps are in **Quick start** above.

C++ CLI examples:

```bash
# Offline test note to WAV (32-bit direct or worker-backed depending on build)
./build-win32/bin/ecwsynth.exe --driver wdm --wav out.wav --test-note --seconds 1.0 --no-audio

# Standard MIDI File offline render
./build-win32/bin/ecwsynth.exe --wav song.wav --midi-file song.mid --no-audio

# Live MIDI/audio (--midi/--audio indices or substrings from --list-devices)
./build-win32/bin/ecwsynth.exe --list-devices
./build-win32/bin/ecwsynth.exe --run --midi "loopMIDI Port" --reverb 2 --chorus 1

# For VST2 or CLAP, you'll need to load it with your DAW (eg: SAVIHost, REAPER etc.) so seek their documentation on how to load those.
# Note that you'll need to place the config.ini and driver folder with your .ECW wavesets together with the plugin so that it can see them.  Any issues loading, raise an issue!
```

The default `config.ini` in the repository root ships with these values and basic defaults:

```ini
# Default ECWSynth configuration.
# CLI options override these values; ECWSYNTH_CONFIG can point at another file.
# Relative paths resolve from this file's directory.

# Driver and bank
# driver=decompiled is the compiled CTAUD9X engine; set driver=vxd with an
# explicit vxd= path to activate the mapped native CTAUD9X.VXD loader.
driver=decompiled
engine=auto
# vxd=driver/CTAUD9X.VXD
# wdm=driver/CTAUD2K.SYS
ecw=driver/DEFAULT.ECW

# CLI defaults
midi_backend=auto
midi=0
audio=0
prebuffer_ms=30

# Software effects (also used as VST2 initial/default values)
reverb=1
chorus=1
spatial=0

# VST2 output gain percentage (0..100)
gain=100
```

## Common commands

Activate the Python venv first (see Quick start), or prefix commands with `uv run`.

```powershell
# Explicit MIDI input and audio output (indices from --list-devices)
python synth_cli.py --midi 0 --audio 0

# Select a MIDI backend explicitly
python synth_cli.py --run --midi-backend auto

# Play a scheduled test note (no MIDI input required)
python synth_cli.py --test-note --seconds 2 --note 60 --velocity 100 --hold 0.8

# Play a test note and record it (also plays to speakers if available)
python synth_cli.py --wav test_note.wav --test-note --seconds 2 --note 60

# Run live MIDI, play to speakers if available, and record to a WAV until Ctrl+C
python synth_cli.py --wav midi_capture.wav --run

# Run live MIDI and record to a WAV without opening an audio output device
python synth_cli.py --wav midi_capture.wav --run --no-audio

# Render a Standard MIDI File offline to a WAV
python synth_cli.py --wav song.wav --midi-file song.mid

# Render with software reverb/chorus
python synth_cli.py --wav song.wav --midi-file song.mid --reverb 3 --chorus 2

# Transmit a GM reset SysEx at startup
python synth_cli.py --run --sysex "F0 7E 7F 09 01 F7"

# Force an output sample rate (the CLI resamples from 22,050 Hz)
python synth_cli.py --test-note --seconds 1.2 --samplerate 48000

# Point at different driver/bank files
python synth_cli.py --vxd "D:\path\CTAUD9X.VXD" --ecw "D:\path\DEFAULT.ECW"

# Use the WDM driver engine instead of the VxD
python synth_cli.py --driver wdm --wav wdm_out.wav --test-note --seconds 1.2 --no-audio

# Run the WDM engine natively and render without Unicorn
python synth_cli.py --driver wdm --engine native --wav wdm_native.wav --test-note --seconds 1.2 --no-audio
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
| `--prebuffer-ms MS` | Desired audio queue latency / startup prefill (0–2000 ms; default `30`). The Python CLI maps this to the PortAudio/sounddevice stream latency; the C++ ALSA backend sizes its device buffer and start threshold from it, so steady-state latency tracks this value. The C++ CLI prints the negotiated buffer/period/start threshold in its `Audio output:` startup line. |
| `--driver decompiled\|vxd\|wdm` | Synth engine: `decompiled` (default; compiled CTAUD9X reconstruction through the native worker; no driver image required), `vxd` (CTAUD9X.VXD; explicit `--vxd PATH` with the native worker selects the mapped original VxD loader, otherwise the compiled reconstruction), or `wdm` (`CTAUD2K.SYS`). With `--engine unicorn`, `vxd` boots the original `CTAUD9X.VXD`; `decompiled` rejects Unicorn. |
| `--engine auto\|unicorn\|native` | Execution backend: `auto` (default) uses `native/bin/ecwsynth-worker.exe` when available and otherwise Unicorn; `unicorn` forces emulation; `native` requires the native worker. For `--driver decompiled`, `auto` requires the native worker and never falls back to Unicorn. |
| `--vxd PATH` | Path to `CTAUD9X.VXD`. With `--driver vxd` and the native worker it activates the mapped native VxD loader; Unicorn uses it for emulation (defaulting to `driver\CTAUD9X.VXD` when omitted). Ignored (no-op) by `--driver decompiled` and WDM. |
| `--wdm PATH` | Path to `CTAUD2K.SYS` for `--driver wdm`. Defaults to `driver\CTAUD2K.SYS` beside this script. Ignored (no-op) by `--driver decompiled` and `--driver vxd`. |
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
| `--reverb 0-3` | Software reverb level: `0` off, `1..3` increasing wet level (default `1`). |
| `--chorus 0-3` | Software chorus level: `0` off, `1` low, `2` full, `3` same as `1` (default `1`). |
| `--spatial 0-3` | Stereo/spatializer mode: `0` off, `1`/`2` modes, `3` bypass (default `0`). |

Linux notes:

- Offline rendering (`--wav`, `--test-note`, and `--midi-file`) works without a sound card: the Python CLI uses Python/Unicorn/numpy or the native worker; the C++ CLI uses the compiled engine on 32-bit/ARM/macOS builds or the native worker under Wine on 64-bit x86 Linux.
- On 64-bit x86 Linux, the 32-bit worker requires Wine (`wine` or `wine64`) and a worker binary built for 32-bit Windows. The Python CLI can use Unicorn instead (`--engine unicorn`, or `auto` fallback); the 64-bit x86 Linux C++ CLI uses the worker and has no Unicorn fallback, so it fails if Wine or the worker is unavailable. 32-bit Linux, ARM Linux, and macOS builds use the compiled CTAUD9X engine directly and need neither Wine nor the worker. To cross-compile the worker with the MinGW-w64 i686 cross-toolchain (e.g. `g++-mingw-w64-i686` on Debian/Ubuntu), configure `native/` with `-DCMAKE_SYSTEM_NAME=Windows -DCMAKE_CXX_COMPILER=i686-w64-mingw32-g++ -DCMAKE_ASM_COMPILER=i686-w64-mingw32-gcc`.
- Verified in Debian 13 WSL with Wine 10 and a WSL-cross-compiled worker: VxD/WDM native output, dry/single effects, and the 8 MB ECW bank are byte-identical to the Windows native worker and Unicorn path (combined effects intentionally follow the compiled issue #3 fix).
- Python CLI live MIDI uses RtMidi with ALSA by default; a JACK build can also be used when the installed `python-rtmidi` package exposes it, with backend probing choosing an API with available ports. The C++ CLI uses the ALSA sequencer directly.
- If ALSA reports `open /dev/snd/seq failed`, the system has no ALSA sequencer endpoint. Enable/load ALSA sequencing, use JACK/virtual MIDI, or test with `--test-note`/`--midi-file` first.
- Python CLI: if `sounddevice` reports `PortAudio library not found`, install PortAudio (`libportaudio2` on Debian/Ubuntu).
- Python CLI: `python-rtmidi` has prebuilt wheels for Python 3.10–3.12; on newer Python versions (including 3.13/3.14) it is built from source. If that build fails, `--list-devices` shows the import error. Install `libasound2-dev` (and optionally `libjack-jackd2-dev`) plus a C++ toolchain on Linux, or use a Python version with a wheel.
- On Windows, the same `python-rtmidi` diagnostic appears if there is no wheel for your Python version and no C++ build tools are installed.

Known limitations:

- **Live MIDI:** the Python CLI requires `python-rtmidi` and a working native MIDI endpoint (WinMM, CoreMIDI, or ALSA/JACK). The C++ CLI uses native platform MIDI APIs directly (WinMM on Windows, CoreMIDI on macOS, ALSA sequencer on Linux) and does not need `python-rtmidi`.
- **SysEx:** neither driver synth engine has a general SysEx dispatcher; their MIDI handlers only accept short channel messages. All host front-ends and plugins translate GM System On/Off reset SysEx into driver short messages; other SysEx is reported as unhandled rather than rendered.
- **WAV captures:** always native 22,050 Hz stereo, even when live audio playback uses linear resampling for a different device rate.
- **Driver compatibility:** hardcoded `CTAUD9X.VXD` reconstruction and `CTAUD2K.SYS` addresses/objects; not a generic VxD/WDM loader, and other driver variants are not supported. ARM builds always use the compiled CTAUD9X reconstruction and reject WDM/mapped driver requests because the original driver code is x86-only.
- **Effect combinations:** the original VxD/WDM post-effects dispatcher has a stack-argument clobbering bug in its chorus and reverb routines. The decompiled VxD engine (`--driver decompiled`, or `--driver vxd` without an explicit path) fixes this and applies all enabled effects; mapped original drivers and Unicorn still reproduce the original chorus > reverb > spatializer priority behavior. See [issue #3](https://github.com/djtuBIG-MaliceX/ECWSynth_PoC/issues/3).
- **Sample-rate conversion:** if the audio device rejects 22,050 Hz, output is linearly resampled rather than using a higher-quality resampler.
- **Banks:** the selected driver loads whatever ECW bank path is configured (default `driver/DEFAULT.ECW`); alternate banks work through `--ecw` (or C++ CLI/VST2/CLAP `config.ini`), but MIDI bank-selection semantics are not exposed. ARM and macOS compiled-native builds always use the compiled VxD engine; WDM and mapped driver files are x86-only.
- **WDM internals:** the WDM path uses function addresses specific to the bundled `CTAUD2K.SYS`; a different WDM build requires re-mapping those landmarks.
- **Native runtime:** the native x86 core and worker are built as 32-bit Windows code and run natively only on Windows x86 (or Wine on x86 Linux). 32-bit Windows CLI/VST2/CLAP link the driver core directly; 64-bit x86 VST2/CLAP compile the decompiled VxD directly and use the worker only for explicitly mapped VxD/WDM configs; 64-bit x86 Windows/Linux CLI use the 32-bit worker process. 32-bit Linux, ARM Windows/Linux, and macOS builds use the compiled CTAUD9X engine directly. Original Creative driver images can only be executed on x86; ARM builds always use the compiled engine and reject WDM/mapped VxD requests. The Python CLI uses the worker for x86 workers or Unicorn for reference/fallback.
- **VST2:** built for x86 32/64-bit and ARM64 Windows, with no editor UI; the host must be a synth host (`isSynth`, 16 MIDI input channels, 2 float outputs). VST2 is not built for Linux/macOS.
- **CLAP:** built for Windows (x86/x64/ARM64), Linux (x86/x64/ARM64/ARMHF), and macOS, with no editor UI. On x86_64 Windows/Linux default playback uses the compiled VxD directly and the worker only for mapped driver configs; ARM/macOS builds are compiled-only. The CLAP plugin accepts note/MIDI events and GM-reset SysEx, exposes four parameters, and uses the same 28-byte state format as VST2.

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
- [SYXG100-Hybrid](https://github.com/OnjLouis/syxg100-hybrid), particularly for inspiration around the VXD shims to interface with audio/MIDI and the native preferred-address/relocatable 32-bit worker/loader architecture.


<details>
<summary>slop soup</summary>

The host runs the synth through one of three engines: a compile-time C++ reconstruction of the Win9x VxD (`native/src/vxd_compiled.cpp`, from an IDA/REA decompilation; the default `--driver decompiled` path, no driver image loaded), the original drivers executed natively in a 32-bit Windows process via the native shim core (`--driver wdm` maps `CTAUD2K.SYS`; `--driver vxd --vxd PATH` with the worker opts into the original `CTAUD9X.VXD`), or Unicorn emulation of the original drivers for reference and parity checks. The compiled VxD path includes its own ECW loader ported from the driver; mapped driver paths use the driver's ECW parser at runtime. MIDI input comes from a live MIDI port (Python: `python-rtmidi` on WinMM/CoreMIDI/ALSA/JACK; C++: platform MIDI APIs) or a Standard MIDI File. The rendered 22,050 Hz stereo 16-bit PCM is sent to an audio output device and/or captured to a WAV file.

The C++ CLI accepts the same main options as the Python CLI (`--driver`, `--vxd`, `--wdm`, `--ecw`, `--wav`, `--midi-file`, `--tail`, `--test-note`, `--note`, `--velocity`, `--hold`, `--seconds`, `--reverb`, `--chorus`, `--spatial`, `--samplerate`, `--prebuffer-ms`, `--no-audio`, `--midi-backend`, `--midi`, `--audio`, `--sysex`, `--run`, `--list-devices`). `--driver decompiled|vxd|wdm` defaults to `decompiled`; `decompiled` uses the compiled VxD engine, `vxd` uses the compiled VxD engine unless an explicit `--vxd PATH` (or config `driver=vxd` plus `vxd=PATH`) activates the mapped native VxD loader, and `wdm` maps `CTAUD2K.SYS`. `--engine auto|native|unicorn` is accepted for CLI/config parity; all C++ builds run the native engine (`unicorn` is a no-op). On Windows, real-time waveOut playback prebuffers `--prebuffer-ms` milliseconds (default 100) before unpausing and queues up to 32 x 4096-frame buffers to absorb scheduler jitter.

The C++ CLI and both plugin formats resolve `driver/` assets (and `config.ini`) relative to the executable/plugin file or bundle directory and its ancestors first, then the current working directory as a fallback; the Python CLI uses its built-in defaults and command-line options. `config.ini` supplies defaults for the C++ CLI/VST2/CLAP; CLI options override it (plugin environment variables `ECWSYNTH_*` override it). Supported keys: `driver=decompiled|vxd|wdm` (default `decompiled`), `engine=auto|native|unicorn` (`unicorn` is a no-op for all C++ builds; only the Python CLI uses Unicorn), `vxd=`, `wdm=`, `ecw=`, `midi_backend=` (accepted for CLI parity; C++ live MIDI uses platform-native APIs), `midi=`, `audio=`, `samplerate=`, `prebuffer_ms=`, `reverb=0..3`, `chorus=0..3`, `spatial=0..3`, and for the plugins `gain=0..100` (percent). Setting `driver=vxd` together with an explicit `vxd=` path (or `ECWSYNTH_DRIVER=vxd` plus `ECWSYNTH_VXD`) activates the mapped native CTAUD9X.VXD loader; omitting the path keeps the compiled VxD reconstruction. Relative paths in `config.ini` resolve from the config file's directory. `ECWSYNTH_CONFIG` can point at an explicit config file.

Built-in effect defaults are `reverb=1`, `chorus=1`, and `spatial=0` in the Python CLI and in C++/VST2/CLAP when no `config.ini` is found.

## How it works

Both `CTAUD9X.VXD` and `CTAUD2K.SYS` contain the ECW bank loader and software synthesizer. The default native `decompiled` path runs a compile-time C++ reconstruction of the VxD synth (`native/src/vxd_compiled.cpp`), including its ECW loader, MIDI/channel/voice state, sample renderer, and effects DSP. The mapped native VxD path (explicit `--driver vxd --vxd PATH`/config), the `wdm` native path, and Python Unicorn mode boot the original driver, create its synth object through minimal OS/COM/file shims, let the driver load the ECW bank, forward MIDI, and render 22,050 Hz stereo 16-bit blocks to audio or WAV. The host translates GM-reset SysEx into driver short messages (the synth engines have no general SysEx dispatcher), passes RPN 0/0 through, and controls post-effects through the renderer flags exposed as `--reverb`/`--chorus`/`--spatial`.

The Python CLI uses Unicorn or the 32-bit C++ worker; the 32-bit Windows C++ CLI/VST2/CLAP targets link the native core directly (compiled VxD by default, with mapped native VxD/WDM available in-process), compiled-native targets (32-bit Linux, ARM Windows/Linux, macOS, and the 64-bit x86 VST2/CLAP default) compile the CTAUD9X reconstruction directly, and 64-bit x86 Windows/Linux CLI plus explicitly mapped 64-bit x86 VST2/CLAP VxD/WDM configurations use the 32-bit worker process. The compiled VxD engine keeps per-instance state in its own C++ arena and is byte-identical to the Unicorn VxD path across banks, MIDI messages, dry output, and single-effect output; combined effects are intentionally fixed in the decompiled engine (issue #3) while the original mapped drivers keep the original priority bug. The WDM path maps and relocates `CTAUD2K.SYS` per instance with a lazily committed 64 MiB arena and serializes driver execution with a process-wide mutex.

## Files

| File | Purpose |
|---|---|
| `synth_cli.py` | Command-line interface, realtime audio, WAV capture/toggle, MIDI-file offline rendering, device/backend selection, resampling. |
| `config.ini` | Default C++ CLI/VST2/CLAP config (repository root): engine/bank paths and effect defaults (`reverb=1`, `chorus=1`). The Python CLI does not read it; it uses built-in `reverb=1`/`chorus=1` defaults and command-line options. |
| `synth_engine.py` | Unicorn boot sequences, VxD/COS and WDM service stubs, `CreativeSynth`/`CreativeWdmSynth` lifecycle, MIDI send and render API. |
| `midiio.py` | Portable live-MIDI input through `python-rtmidi` (WinMM/CoreMIDI/ALSA/JACK). |
| `le_image.py` | Linear Executable (LE) image loader with relocations/fixups. |
| `pe_image.py` | Minimal 32-bit PE image/import loader used for `CTAUD2K.SYS`. |
| `native_engine.py` | Python client/worker launcher for the native C++ engine (`NativeCreativeSynth`, `NativeCreativeWdmSynth`). |
| `native/CMakeLists.txt` | Build definition for the 32-bit native worker (MinGW-w64 i686). |
| `native/src/ecw_synth.h` | Reusable C++ synth core API used by the worker, 32-bit Windows C++ CLI, and 32-bit Windows VST2/CLAP plugins; 64-bit x86 VST2/CLAP and compiled-native targets use `CompiledVxdSynth` directly (plus the worker for mapped drivers on 64-bit x86). |
| `native/src/synth_core.cpp` | Native WDM boot/mapping and runtime shims, plus dispatch to the compiled VxD engine. |
| `native/src/vxd_compiled.cpp` | Compile-time CTAUD9X.VXD reconstruction: ECW loader, state/channel/voice logic, MIDI dispatch, sample mixing, and effects. |
| `native/src/vxd_compiled.h` | `CompiledVxdSynth` API (MIDI, render, effects flags) with no driver-image dependency. |
| `native/src/vxd_tables.h` | Extracted VxD lookup tables used by the compiled engine. |
| `native/src/image_loader.cpp` | LE and PE image loaders, relocations/fixups, and import parsing. |
| `native/src/worker_main.cpp` | Stdio request/response worker entry point. |
| `native/src/x86_helpers.S` | i386 relocatable-import stubs and VxD int20 dispatch helpers. |
| `CMakeLists.txt` | Root C++ build: `ecwsynth` CLI, Windows x86 32/64-bit and ARM64 `ECWSynth.dll` VST2, multiplatform `ECWSynth.clap` CLAP plugin, the 32-bit worker target on 32-bit Windows builds, and compiled-native CLI/plugin paths for ARM, macOS, and 32-bit non-Windows builds. |
| `.github/workflows/nightly.yml` | GitHub Actions nightly build and `Nightly` latest-release publisher for Windows x86/x64/ARM64, Linux x86/x64/ARM64/ARMHF, and macOS CLI, VST2, and CLAP binaries. |
| `cpp/src/` | C++ CLI host, backend (direct/worker), option parser, WAV writer, SMF parser, audio/MIDI backends. |
| `cpp/vst2/` | Minimal independent VST 2.4 ABI header and 32/64-bit Windows VST2 plugin wrapper. |
| `cpp/clap/` | Cross-platform CLAP plugin wrapper (`plugin.cpp`), Linux export version script (`linux-clap.version`), and macOS bundle `Info.plist.in`; exposes params/state/audio-ports/note-ports/tail and supports all CI platforms. |
| `extern/clap` | CLAP 1.2.11 headers git submodule used by the CLAP plugin target. |
| `driver/CTAUD9X.VXD` | Creative AudioPCI VxD used by Unicorn emulation/reference and the explicitly selected mapped native VxD loader (not loaded by the default compiled VxD engine). |
| `driver/CTAUD2K.SYS` | Creative WDM driver used with `--driver wdm` / `driver=wdm` (or Unicorn WDM parity). |
| `driver/DEFAULT.ECW` | Default ECW sound bank loaded by the driver. |
| `tests/DOSTEST.ECW` | Small ECW test bank used by the Catch2 tests; not included in nightly release archives. |
| `tests/synth_tests.cpp` | Catch2 MIDI note playback and deterministic equality tests. |
| `extern/Catch2` | Catch2 v3 git submodule used by the C++ test target (`ECWSYNTH_BUILD_TESTS=ON`). |
| `pyproject.toml` | Project metadata and Python dependencies for uv/pip environments. |
| `uv.lock` | Locked dependency versions generated by uv. |
| `AGENTS.md` | Internal architecture and reverse-engineering notes for agents working on this code. |

### VST2 DLL (`ECWSynth.dll`)

- Windows VST 2.4 instrument (`VSTPluginMain` export, no editor UI), built for x86 32-bit/64-bit and ARM64 hosts.
- 32-bit `ECWSynth.dll` uses the compiled CTAUD9X VxD synth natively in-process by default; setting `driver=vxd` with an explicit `vxd=`/`ECWSYNTH_VXD` path activates the mapped original VxD loader, and `driver=wdm` maps `CTAUD2K.SYS`; no worker or Unicorn dependency in the 32-bit DLL.
- 64-bit x86 `ECWSynth.dll` compiles the decompiled CTAUD9X VxD reconstruction directly in-process by default; it uses the 32-bit `ecwsynth-worker.exe` only when `config.ini`/`ECWSYNTH_DRIVER` selects `driver=wdm` or `driver=vxd` with an explicit `vxd=`/`ECWSYNTH_VXD` path. Locate the worker under `native/bin/` or `driver/` relative to the DLL or its ancestors, beside the DLL, or via `ECWSYNTH_NATIVE_WORKER`. ARM64 `ECWSynth.dll` always uses the compiled VxD engine directly.
- Default bank/driver lookup searches `driver/` relative to `ECWSynth.dll` and its ancestors first, then the current directory as a fallback (shared resolver with the C++ CLI). Override with `config.ini` next to the DLL or:
  - `ECWSYNTH_DRIVER=decompiled|vxd|wdm` (default `decompiled`)
  - `ECWSYNTH_VXD`, `ECWSYNTH_WDM`, `ECWSYNTH_ECW`
  - `ECWSYNTH_CONFIG` (explicit config.ini path)
- Parameters: `Reverb` (0..3), `Chorus` (0..3), `Spatial` (0..3), `Gain` (0..1 linear). Chunk save/restore stores these parameters. `config.ini` initializes these parameters (and `samplerate` as the initial host-rate fallback) for hosts without a UI; `engine=unicorn` is a no-op for C++ builds. MIDI input is accepted via `processEvents` (short channel messages and GM reset SysEx); the host must be a synth host (`isSynth`, 16 MIDI input channels, 2 float outputs).
- The synthetic sample rate is resampled from 22,050 Hz to the host rate set via `effSetSampleRate`.
- Defaults when not overridden by `config.ini` or a saved chunk: Reverb=1, Chorus=1, Spatial=0, Gain=100%.
- VST2 supports multiple simultaneous synth instances (used by VST MIDI Driver and foo_midi, which create 2-3 copies of the same plugin) with no artificial instance cap. Compiled VxD instances are fully independent C++ state machines with no process-wide driver image or mutable globals; the WDM path maps and relocates its driver image per instance with a lazily committed 64 MiB arena (canonical `0x30000000` image / `0x40000000` arena preferred for the first instance), serialized by a process-wide mutex. The 32-bit DLL is limited by its 32-bit address space; the 64-bit DLL compiles the decompiled VxD directly and uses worker processes only for explicitly mapped VxD/WDM configurations. The compiled VxD path matches the Unicorn reference for dry/single-effect output; combined effects follow the compiled issue #3 fix (mapped drivers retain the original priority behavior).

### CLAP plugin (`ECWSynth.clap`)

- Multiplatform CLAP instrument built for Windows (x86/x64/ARM64), Linux (x86/x64/ARM64/ARMHF), and macOS (`.clap` bundle), with no editor UI.
- Plugin identifier `com.ecwsynth.ecwsynth`; one stereo audio output port, one note input port supporting both CLAP note events and MIDI events, and the same four settings as VST2:
  - `Reverb` (0..3 stepped)
  - `Chorus` (0..3 stepped)
  - `Spatial` (0..3 stepped)
  - `Gain` (0..1 linear; displayed as percent)
- The `clap.state` extension saves and restores the same 28-byte parameter state format used by the VST2 chunk (magic `ECWVST2`, version 1), and `clap.params` provides parameter info, value/text conversion, and flush handling.
- MIDI input accepts CLAP note events, CLAP MIDI events, and GM-reset SysEx; the output is linearly resampled from 22,050 Hz to the host sample rate set during `activate`.
- Default playback compiles the decompiled CTAUD9X reconstruction directly on all platforms. On x86_64 Windows/Linux, explicitly selecting `driver=wdm` or `driver=vxd` with `vxd=`/`ECWSYNTH_VXD` uses the 32-bit worker in a subprocess (and Wine on Linux); ARM/macOS builds are compiled-only and reject mapped driver configurations.
- Place `ECWSynth.clap` (or the macOS `ECWSynth.clap` bundle) where your CLAP host scans plugins, and keep `driver/` and optional `config.ini` adjacent to it or in an ancestor directory, or use the `ECWSYNTH_*` environment variables.

## WAV logging during real-time runs

Press `W` in the terminal while a real-time run is active to toggle WAV logging:

- Starting logging creates `ecwsynth_output_YYYYMMDD_N.wav` in the current working directory. `N` starts at `1` and increases past the highest matching date/index file already present.
- Pressing `W` again stops and finalizes the file. Pressing `W` a third time starts a new auto-numbered file.
- If `--wav PATH` was supplied, that file starts recording immediately; pressing `W` stops it, and pressing `W` again starts an auto-numbered file.
- `Ctrl+C` stops the run and finalizes any active WAV file.

Recorded WAVs are always the synth's native stereo 16-bit 22,050 Hz output, even if speakers are playing a resampled rate.

## Software post-effects

The driver's software synth has real post-processing DSP after the voice mix: chorus, reverb, and two stereo/spatializer modes. These are not loaded from the ECW bank and the driver does not respond to MIDI CC91/CC93 directly, so the CLI exposes the driver's renderer flags:

Default effect values are `--reverb 1 --chorus 1` with spatializer off; pass `--reverb 0 --chorus 0` to disable them for dry output.

| Option | Values | Effect |
|---|---|---|
| `--reverb 0-3` | `0` off; `1` low, `2` medium, `3` high | Multi-tap comb/allpass reverb with feedback |
| `--chorus 0-3` | `0` off; `1` low gain, `2` full gain, `3` same as `1` | LFO-modulated delayed stereo chorus |
| `--spatial 0-3` | `0` off; `1`/`2` stereo modes; `3` bypass | Stereo/spatializer modes |

**Summary:** reverb adds depth and a decaying tail, chorus adds modulated stereo thickness, and spatializer widens/positions the stereo image. The compiled/decompiled VxD engine applies all enabled effects in chorus → reverb → spatializer order, fixing [issue #3](https://github.com/djtuBIG-MaliceX/ECWSynth_PoC/issues/3). The original mapped VxD/WDM drivers and Unicorn path retain the original driver's chorus > reverb > spatializer priority bug.

Examples:

```powershell
# Reverb and chorus while running live
python synth_cli.py --run --reverb 2 --chorus 1

# Offline MIDI-file render with effects
python synth_cli.py --wav song.wav --midi-file song.mid --reverb 3 --chorus 2
```

With effects off (`--reverb 0 --chorus 0`), the driver output is dry and left/right are identical. By default `reverb=1` and `chorus=1` are enabled; reverb adds a decaying tail after note-off and chorus/spatializer make left and right differ.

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

### C++ CLI, VST2 DLL, and CLAP plugin

The root `CMakeLists.txt` builds the C++ CLI, Windows VST2 DLL, and multiplatform CLAP plugin. On Windows these commands use the **MSYS2 MinGW-w64** toolchains: run the 32-bit build from the **MSYS2 MinGW 32-bit** shell (`mingw32\bin` on `PATH`) and the 64-bit build from the **MSYS2 MinGW 64-bit** shell (`mingw64\bin` on `PATH`). The explicit `i686-w64-mingw32-*` / `x86_64-w64-mingw32-*` compiler names also work with another MinGW-w64 distribution or cross-toolchain. `MinGW Makefiles` selects `mingw32-make`; no MSYS runtime is linked into the output.

Release builds (`-DCMAKE_BUILD_TYPE=Release`) use `-O3`, LTO when the toolchain supports it, function/data section garbage collection, and stripped outputs to balance playback speed with smaller binaries. x86 CI/release builds are pinned to the oldest ISA supported by the target (`-march=x86-64` for 64-bit x86 and `-march=i686 -mtune=generic` for 32-bit x86) so a new runner distribution cannot make the binaries require newer CPU instructions. Disable LTO with `-DECWSYNTH_ENABLE_LTO=OFF` for toolchains that cannot link LTO objects. Pass `-DECWSYNTH_BUILD_WORKER=OFF` to omit the 32-bit Windows worker target and use the direct compiled CTAUD9X backend on x86_64 when mapped original-driver support is not needed.

Initialize the dependency submodules first (CLAP headers under `extern/clap`, plus Catch2 for tests):

```bash
git submodule update --init --recursive
```

Recommended 32-bit Windows build (also builds the native worker for Python; pass `-DECWSYNTH_BUILD_WORKER=OFF` to omit it):

```bash
# 32-bit Windows: direct-linked CLI + 32-bit VST2 DLL + CLAP plugin + native worker
cmake -S . -B build-win32 -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=i686-w64-mingw32-g++ \
  -DCMAKE_ASM_COMPILER=i686-w64-mingw32-gcc
cmake --build build-win32 -j4

# Direct-linked 32-bit targets only; no native/bin/ecwsynth-worker.exe
cmake -S . -B build-win32 -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release \
  -DECWSYNTH_BUILD_WORKER=OFF \
  -DCMAKE_CXX_COMPILER=i686-w64-mingw32-g++ \
  -DCMAKE_ASM_COMPILER=i686-w64-mingw32-gcc
cmake --build build-win32 -j4
```

Outputs (32-bit Windows build):

- `build-win32/bin/ecwsynth.exe` — 32-bit C++ CLI linked directly against the compiled VxD and native WDM core.
- `build-win32/bin/ECWSynth.dll` — 32-bit Windows VST2 instrument (VST 2.4 ABI), direct-linked to the native core.
- `build-win32/bin/ECWSynth.clap` — 32-bit Windows CLAP plugin, direct-linked to the native core.
- `native/bin/ecwsynth-worker.exe` — 32-bit worker used by the Python CLI and 64-bit x86 C++ CLI, and by the 64-bit x86 VST2/CLAP plugins only for explicitly mapped VxD/WDM drivers. Release archives put it under `driver/`.

A 64-bit x86 Windows build compiles the CLI, 64-bit VST2 DLL, and 64-bit CLAP plugin without linking the 32-bit driver core. The 64-bit CLI uses the 32-bit worker (`ecwsynth-worker.exe`) for synthesis and has **no Unicorn fallback**. The 64-bit `ECWSynth.dll` and `ECWSynth.clap` compile `native/src/vxd_compiled.cpp` directly, so the default `driver=decompiled` engine needs no worker process; they use `ecwsynth-worker.exe` only when `config.ini`/`ECWSYNTH_DRIVER` explicitly selects `driver=wdm` or `driver=vxd` with an explicit VxD path (`vxd=`/`ECWSYNTH_VXD`). When needed, the plugins/CLI find the worker under `native/bin/` or `driver/` relative to the executable/plugin or its ancestors, beside the plugin, or via `ECWSYNTH_NATIVE_WORKER`. Windows ARM64 builds compile the decompiled CTAUD9X engine directly for CLI, VST2, and CLAP and do not use the worker or original driver files.

```bash
# 64-bit Windows worker-mode CLI + 64-bit VST2 DLL + 64-bit CLAP plugin
cmake -S . -B build-win64 -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++
cmake --build build-win64 -j4
```

Outputs (64-bit Windows build):

- `build-win64/bin/ecwsynth.exe` — 64-bit C++ CLI; runs the 32-bit worker process for synthesis.
- `build-win64/bin/ECWSynth.dll` — 64-bit Windows VST2 instrument (VST 2.4 ABI); compiles the decompiled VxD directly into the DLL and uses the worker only for explicitly mapped VxD/WDM configs.
- `build-win64/bin/ECWSynth.clap` — 64-bit Windows CLAP plugin; compiles the decompiled VxD directly and uses the worker only for explicitly mapped VxD/WDM configs.

Linux/macOS builds produce the CLI and CLAP plugin; VST2 is Windows-only. The Linux/CLAP build output is `build-linux/bin/ECWSynth.clap` (a shared object); macOS produces an `ECWSynth.clap` bundle. 32-bit Linux, ARM Linux, and macOS link the compiled CTAUD9X engine directly; the 64-bit x86 Linux CLI uses the 32-bit worker under Wine (`wine`/`wine64`), while the 64-bit x86 Linux CLAP plugin compiles the decompiled VxD directly and uses the worker only for explicitly mapped VxD/WDM configs. On macOS/ARM platforms the CLAP plugin is compiled-only and rejects mapped driver configurations:

```bash
# Debian/Ubuntu may need libasound2-dev for live ALSA audio/MIDI
cmake -S . -B build-linux -DCMAKE_BUILD_TYPE=Release
cmake --build build-linux -j4
```

ARM Windows (`aarch64-w64-mingw32`, e.g. llvm-mingw) and Linux (`aarch64-linux-gnu-g++`, `arm-linux-gnueabihf-g++`) cross-builds compile the CTAUD9X reconstruction directly; they do not use the x86 driver worker and do not support the original `CTAUD9X.VXD`/`CTAUD2K.SYS` images. A Windows ARM64 build can be configured with `-DCMAKE_SYSTEM_NAME=Windows -DCMAKE_SYSTEM_PROCESSOR=arm64 -DCMAKE_CXX_COMPILER=aarch64-w64-mingw32-g++`; see `.github/workflows/nightly.yml` for the exact ARM Linux/Windows recipes.

Catch2 tests use the `extern/Catch2` submodule and the `tests/DOSTEST.ECW` fixture (the fixture is not included in release archives):

```bash
git submodule update --init --recursive
cmake -S . -B build-tests -G Ninja -DCMAKE_BUILD_TYPE=Release -DECWSYNTH_BUILD_TESTS=ON
cmake --build build-tests --parallel
ctest --test-dir build-tests --output-on-failure
```

CI runs the Catch2 suite on Windows x86/x64, Linux x86/x64, Linux ARM64/ARMHF via QEMU, and macOS. The Windows ARM64 build cross-compiles the test executable as well; ARM/Windows cross targets are built on x64 runners.

See the **C++ CLI, VST2, and CLAP usage** section for examples, options, config, and plugin details.

## Verification / troubleshooting

If no sound is produced:

1. Run `--list-devices` and confirm the 0-based MIDI input index matches the RtMidi device list. If python-rtmidi failed to import, the listing prints the import error; on Linux, install a C++ toolchain and ALSA/JACK development headers if your Python version has no prebuilt wheel.
2. Test the synth and audio output without MIDI:
   ```powershell
   python synth_cli.py --test-note --seconds 1.2 --note 60
   ```
3. Test offline rendering:
   ```powershell
   python synth_cli.py --wav out.wav --test-note --seconds 1.2 --note 60 --no-audio
   ```
   A working C4 test note produces stereo 22,050 Hz audio with a fundamental near 260–262 Hz and audible release after the note-off.
4. Test offline MIDI-file rendering:
   ```powershell
   python synth_cli.py --wav out.wav --midi-file song.mid --no-audio
   ```
5. Check bank paths with `--ecw` and, for WDM/Unicorn, `--vxd`/`--wdm`. The WDM internal addresses are specific to `CTAUD2K.SYS`; the compiled VxD engine is specific to the bundled `CTAUD9X.VXD` revision. Try `--driver wdm` to compare against the VxD engine.

C++ CLI/VST smoke checks:

```powershell
# 32-bit direct CLI should produce byte-identical WAV to Python native engine
.\build-win32\bin\ecwsynth.exe --driver wdm --wav cpp.wav --test-note --seconds 0.4 --reverb 2 --chorus 1 --spatial 1 --no-audio
python synth_cli.py --driver wdm --engine native --wav py.wav --test-note --seconds 0.4 --reverb 2 --chorus 1 --spatial 1 --no-audio
fc /b cpp.wav py.wav

# Compiled VxD path needs no CTAUD9X.VXD and matches Unicorn VxD for a single effect
.\build-win32\bin\ecwsynth.exe --driver decompiled --wav vxd_cpp.wav --test-note --seconds 0.4 --reverb 2 --chorus 0 --spatial 0 --no-audio
python synth_cli.py --driver vxd --engine unicorn --wav vxd_emu.wav --test-note --seconds 0.4 --reverb 2 --chorus 0 --spatial 0 --no-audio
fc /b vxd_cpp.wav vxd_emu.wav

# 64-bit CLI must use the worker and fail cleanly when it is unavailable
.\build-win64\bin\ecwsynth.exe --driver wdm --wav cpp64.wav --test-note --seconds 0.4 --no-audio
$env:ECWSYNTH_NATIVE_WORKER = "C:\does\not\exist\ecwsynth-worker.exe"
.\build-win64\bin\ecwsynth.exe --test-note --seconds 0.1 --wav x.wav --no-audio
```

</details>
