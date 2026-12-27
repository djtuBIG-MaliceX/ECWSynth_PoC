# AGENTS.md — Creative S/W Synth POC internals

Purpose: run the real Creative AudioPCI software synthesizer from either the Win9x VxD (`CTAUD9X.VXD`) or the WDM driver (`CTAUD2K.SYS`) in Unicorn or natively in the C++ 32-bit worker, and expose it as a MIDI-input/MIDI-file/WAV-or-realtime-output CLI. The default VxD path (`--driver decompiled`) uses `native/src/vxd_compiled.cpp`, a compile-time C++ reconstruction of the VxD synth and its ECW loader derived from the IDA/REA decompilation; it does not load `CTAUD9X.VXD`. The WDM native path and Unicorn paths still boot the original driver images and use the driver's own ECW parser. Do not add a second ECW parser outside the compiled VxD reconstruction unless explicitly replacing the driver path.

## Mental model

Two layers:

1. **`synth_engine.py` — emulator + driver bridge; `native_engine.py` + `native/` — native bridge**
   - `Emu` loads `CTAUD9X.VXD` as a 32-bit LE image at `BASE=0x10000` or `CTAUD2K.SYS` as a 32-bit PE image via `pe_image.py` at the same base.
   - The native engine (`native/src/synth_core.cpp`) implements the same boot/shims in C++ inside `native/bin/ecwsynth-worker.exe`; `native_engine.py` launches it and exposes matching `NativeCreativeSynth` / `NativeCreativeWdmSynth` classes. `--engine auto` prefers the native worker when present, else Unicorn for `vxd`/`wdm`. `EngineMode::automatic`/`decompiled` uses `CompiledVxdSynth` (`native/src/vxd_compiled.cpp`) for `DriverKind::vxd`; `EngineMode::native` maps/executes the original `CTAUD9X.VXD` through `bootVxd()` or `CTAUD2K.SYS` through the native PE shim path.
   - Provides minimal VxD interrupt, COS, memory, file, and stream shims for Unicorn VxD, and PE IAT/import stubs (kernel pool `ExAllocatePoolWithTag`/`ExFreePool`, interlocked helpers) for the WDM driver. Unicorn VxD and native WDM get the same fake IFA/IFB/IFC/ENG/STR service objects and file shims; native compiled VxD needs no service objects and reads only the ECW bank.
   - `CreativeSynth` boots `CTAUD9X.VXD` in Unicorn; `NativeCreativeSynth` runs the compiled VxD port by default (`engine_mode="decompiled"`) and maps the original VxD when `engine_mode="native"` is explicitly selected; `CreativeWdmSynth` (Unicorn) and `NativeCreativeWdmSynth` (mapped WDM) boot `CTAUD2K.SYS`. The Python CLI defaults to `--driver decompiled`, selecting the compiled CTAUD9X worker path (no driver image required); `--driver vxd --vxd PATH` activates the mapped native VxD loader. They load `DEFAULT.ECW` through the driver (or compiled loader) and expose:
     - `send_midi(mim_data_dword)`
     - `send_sysex(bytes) -> bool` (GM System On/Off translated; other SysEx returns False)
     - `send_midi_event(int|bytes)` (dispatches short dword vs SysEx bytes)
     - `render_block() -> 1024 bytes` (256 stereo int16 frames at 22050 Hz)
     - `set_effects(reverb=0..3, chorus=0..3, spatial=0..3)` / `get_effects()`
     - `set_renderer_flags(raw)` (raw renderer post-effect word)
2. **`synth_cli.py` — host application**
   - Live MIDI input through `midiio.py` using `python-rtmidi` on all platforms (WinMM on Windows, CoreMIDI on macOS, ALSA/JACK on Linux). Offline Standard MIDI File input uses `mido`.
   - `--driver decompiled|vxd|wdm` selects the synth engine and defaults to `decompiled`; `--engine auto|unicorn|native` selects the execution backend; `--vxd`/`--wdm`/`--ecw` override the driver/bank paths. Supplying `--vxd PATH` with `--driver vxd` and the native worker explicitly activates the mapped original VxD loader; omitting the path uses the compiled reconstruction for native VxD. Unicorn `vxd` uses the path or defaults to `driver/CTAUD9X.VXD`.
   - `--reverb`, `--chorus`, `--spatial` map to the driver renderer post-effect fields.
   - Realtime sounddevice output, optional simultaneous WAV recording, and keyboard `W` toggle for auto-numbered WAV logging.
   - Offline MIDI-file-to-WAV rendering.
   - Linear resampling fallback when output device rejects 22050 Hz.
3. **`cpp/` + root `CMakeLists.txt` — C++ CLI, Windows VST2 (x86 32/64-bit and ARM64), and multiplatform CLAP**
   - `ecwsynth` CLI: 32-bit Windows builds link `ecw_synth_core` directly (`ECW_DIRECT_NATIVE`); 64-bit x86 Windows/Linux builds link `ecw_compiled_core` and run the compiled CTAUD9X reconstruction in-process for the default `--driver decompiled` engine, using the binary worker protocol via `WorkerSynth` only for explicitly mapped VxD/WDM selections (Windows: `ecwsynth-worker.exe`; Linux: Wine + `winepath`/`Z:` conversion). ARM Windows/Linux, macOS, and 32-bit non-Windows builds compile `native/src/vxd_compiled.cpp` directly (`ECW_COMPILED_DIRECT`); these targets have no Unicorn fallback and cannot load the original x86 driver images (WDM/mapped VxD requests are rejected). The C++ CLI has no Unicorn fallback; mapped-driver requests fail to start if the worker (or Wine) is unavailable. `--driver decompiled` is the default; `--driver vxd` uses the compiled VxD engine unless an explicit `--vxd PATH` (CLI) or `vxd=` with `driver=vxd` (config.ini) activates the mapped native VxD loader; `--driver decompiled` treats `--vxd` and `--wdm` as no-ops; `--driver wdm` uses the runtime-mapped WDM path on x86 targets.
   - C++ CLI implements equivalent options, offline MIDI-file/test-note WAV rendering (matching Python WAV bytes), and platform live MIDI/audio: Windows WinMM MIDI + waveOut; Linux ALSA sequencer + ALSA PCM (optional at compile time); macOS CoreMIDI + AudioQueue.
   - `ECWSynth.dll` VST2 (`cpp/vst2/plugin.cpp`, `cpp/vst2/vst2_abi.h`): Windows MODULE for x86 32/64-bit and ARM64 hosts, independent VST 2.4 ABI header (no Steinberg SDK), synth with 4 parameters (reverb/chorus/spatial/gain), chunk save/restore, MIDI/GM-reset SysEx, linear resampling from 22050 Hz to host rate. The 32-bit DLL links `ecw_synth_core` directly. The 64-bit x86 DLL compiles `native/src/vxd_compiled.cpp` directly for the default decompiled engine and includes `ecwcli::SynthBackend`/`ecwsynth-worker.exe` (with executable/DLL-relative lookup including `native/bin/` and `driver/`) only for config-driven mapped VxD or WDM selection. ARM64 DLLs always compile the CTAUD9X reconstruction directly (`ECW_COMPILED_DIRECT`) with no worker or original driver files. VST2 is built for Windows only (not Linux/macOS); supports simultaneous synth instances with no fixed cap (VST MIDI Driver creates 2, foo_midi creates 3; 64-bit x86 mapped-driver configurations use worker processes). Compiled VxD instances are independent C++ state machines; WDM instances use per-instance relocated image/arena mappings and a global driver-execution mutex.

The synth's native format is **stereo 16-bit little-endian, 22,050 Hz**, with a driver audio block of **256 frames = 1024 bytes**. With effect flags at 0 the dry output is mono content duplicated to both channels (`L == R`); enabling chorus/spatializer/reverb makes channels differ.

`CTAUDFX.DLL` was investigated and is the Creative SB FX Plug-in (DirectX/DMO effects), not the WDM synth. The WDM synth code is in `CTAUD2K.SYS` (PE32, image base `0x10000`, relocated by the native loader).

## Files and line landmarks

| File | Key landmarks |
|---|---|
| `synth_engine.py` | Constants at top; `Emu` (`call`, `detect_call_arg_bytes`, `install_import_stubs`, `on_import`, `on_stub`, `on_intr`, `create_service_interfaces`); `CreativeSynth` (VxD boot in `__init__`, `_port_send`, `send_midi`, `render_block`, shared `set_effects`/`reset_gm`/`send_sysex`/`send_midi_event`); `CreativeWdmSynth` (WDM boot in `__init__`, `send_midi`, `render_block`) |
| `native_engine.py` | `native_worker_command` (native/bin worker, `ECWSYNTH_NATIVE_WORKER`, Wine on POSIX); `_worker_path`; `NativeSynth` stdio client; `NativeCreativeSynth` / `NativeCreativeWdmSynth` |
| `native/CMakeLists.txt` | MinGW-w64 i686 CMake build for `ecwsynth-worker.exe` (`-mstackrealign`, static C++ runtime, freestanding x86 helpers) |
| `native/src/ecw_synth.h` | Reusable `Synth::Impl` API (`create`, `start`, `sendMidi`, `setEffects`, `render`, `rendererFlags`) for worker/VST reuse |
| `native/src/synth_core.cpp` | Native WDM arena/image mapped per instance via `VirtualAlloc` (preferred `0x40000000`/`0x30000000` for the first instance), dynamic import stubs, COM/COS/import/shim MIDI/render paths; `DriverKind::vxd` dispatches to `CompiledVxdSynth` |
| `native/src/vxd_compiled.cpp` | Compile-time CTAUD9X.VXD reconstruction (`Engine`): ECW loader (`loadEcw`), state/channel/voice setup, ported `fn_xxxxxx` MIDI/channel/voice/envelope/render/effects functions, sample mixers, `CompiledVxdSynth` API |
| `native/src/vxd_compiled.h` | `CompiledVxdSynth` public API used by `SynthImpl`; no driver-image dependency |
| `native/src/vxd_tables.h` | Extracted VxD lookup tables (RPN/pitch/fraction/sine/modulation) used by the compiled engine |
| `native/src/image_loader.cpp` | LE loader with base relocations/fixups and PE loader with base relocations, import parsing, `PeImage` |
| `native/src/worker_main.cpp` | Stdio protocol (`BOOT`, `MIDI`, `SYSEX`, `EFFECTS`, `GET_FLAGS`, `RENDER`, `CLOSE`) for the Python client |
| `native/src/x86_helpers.S` | i386 import stubs, 16-bit thunk/int20 dispatch helpers (`-mstackrealign` ABI) |
| `synth_cli.py` | `_ensure_local_venv`; `list_audio_outputs`; `select_audio_output`; `next_output_wav_path`; `WavRecorder`; `WavLogController`; `_enable_posix_cbreak`/`poll_console_keys`; `parse_hex_bytes`; `load_midi_events`; `build_parser`; `main`; `run_midi_file`; `run_realtime`; `LinearResampler` |
| `CMakeLists.txt` | Root C++ build: `ecwsynth` CLI, Windows x86 32/64-bit / ARM64 `ECWSynth.dll` VST2, and multiplatform `ECWSynth.clap` CLAP; 32-bit Windows direct `ecw_synth_core`, compiled-native targets (`ECW_COMPILED_DIRECT`) for ARM/macOS/32-bit non-Windows, and x86_64 worker builds; optional `ecwsynth-worker` target |
| `cpp/src/cli_main.cpp` | C++ CLI main, offline MIDI-file/test-note rendering, realtime loop, console W toggle |
|`cpp/src/synth_backend.cpp`|`DirectSynth` (32-bit Windows `ecw::Synth`), `CompiledDirectSynth` (`CompiledVxdSynth`; `ECW_COMPILED_DIRECT` on ARM/macOS/32-bit non-Windows and the in-process default of x86_64 worker builds), and `WorkerSynth` (x86_64 Windows/Linux mapped-driver worker process)|
| `cpp/src/synth_host.cpp` | GM reset/SysEx translation, effects helpers, shared by CLI |
| `cpp/src/cli_options.cpp` | C++ CLI options/help/hex parser |
| `cpp/src/smf.cpp` | Standard MIDI File parser matching Python event/frame timing |
| `cpp/src/wav.cpp` | WAV writer/auto-numbered logger |
| `cpp/src/audio_win.cpp` / `audio_alsa.cpp` / `audio_macos.cpp` | Platform live audio output + linear resampler |
| `cpp/src/midi_win.cpp` / `midi_alsa.cpp` / `midi_macos.cpp` | Platform live MIDI input (short + SysEx) |
| `cpp/vst2/vst2_abi.h` / `plugin.cpp` | Independent VST 2.4 ABI header and Windows 32/64-bit VST2 synth wrapper (64-bit compiles decompiled VxD directly; worker backend only for mapped VxD/WDM configs) |
| `cpp/clap/plugin.cpp` / `Info.plist.in` | Multiplatform CLAP 1.2.11 plugin wrapper using `extern/clap`; compiled VxD default on all targets, worker backend for mapped configs on x86_64 Windows/Linux, macOS `.clap` bundle plist |
| `midiio.py` | `rtmidi_import_error`; `available_midi_backends`; `resolve_midi_backend`; polling `RtMidiInput` (short + SysEx); `open_midi_input`; `list_midi_inputs`/`select_midi_input` |
| `le_image.py` | LE/MZ loader + relocation/fixup application (`load_le(vxd_path, BASE)`) |
| `pe_image.py` | 32-bit PE image loader + import table parser (`load_pe(path, BASE)`) |
| `driver/CTAUD9X.VXD` | Source driver VxD image; used by Unicorn VxD and the explicitly selected mapped native VxD loader (`--driver vxd --vxd PATH` or config `driver=vxd` + `vxd=`); default `--driver decompiled` does not need it. |
| `driver/CTAUD2K.SYS` | Source driver WDM image (`--driver wdm`). |
| `driver/DEFAULT.ECW` | Source driver default 2 MB ECW bank loaded by the driver. |
| `driver/Eapci4m.ecw` | Source driver 4 MB ECW bank; selected with `--ecw`. |
| `driver/eapci8m.ecw` | Source driver 8 MB ECW bank; selected with `--ecw`. Requires the enlarged emulated heap. |
| `pyproject.toml` | Project metadata/dependencies (`capstone`, `mido`, `numpy`, `python-rtmidi`, `sounddevice`, `unicorn`); `[tool.uv] package = false` so uv treats it as a virtual project. |
| `extern/clap` | CLAP 1.2.11 header submodule used by the CLAP plugin target (`git submodule update --init --recursive`). |
| `uv.lock` | uv lockfile for the dependency graph. |

`synth_engine.py` defines the default asset paths relative to the script:
`DEFAULT_DRIVER_DIR = Path(__file__).resolve().parent / "driver"`,
`DEFAULT_VXD = .../CTAUD9X.VXD`, `DEFAULT_WDM = .../CTAUD2K.SYS`, `DEFAULT_ECW = .../DEFAULT.ECW`. `synth_cli.py` imports those defaults, so the POC works from any current working directory as long as the `driver/` subdirectory is present. `--vxd`/`--wdm`/`--ecw` override them independently; when omitted, they default to the files in that script-relative `driver/` directory.

## Native worker layout (`native/src/synth_core.cpp`)

For `DriverKind::vxd`, `SynthImpl` constructs `CompiledVxdSynth` (a per-instance C++ `Engine` with a growable memory arena; no driver image, VirtualAlloc address layout, or global driver mutex is used). For `DriverKind::wdm` (and Unicorn VxD), the native worker is a 32-bit Windows process with per-instance `VirtualAlloc` mappings (the first instance prefers the historical canonical layout for byte-identical parity):

| Region | Constant / slot | Value |
|---|---|---|
| Driver image (relocated PE for WDM; Unicorn VxD uses Python mappings) | preferred first instance | `0x30000000` (linked base delta `0x2FFF0000` from `0x10000`); arbitrary `VirtualAlloc` otherwise/on collision |
| Synth/object arena (WDM runtime) | preferred first instance | `0x40000000`–`0x44000000` (64 MiB reserved, lazily committed); arbitrary `VirtualAlloc` otherwise/on collision |
| Compiled VxD state arena | compiled VxD path only | logical offsets inside `CompiledVxdSynth::Impl`'s `std::vector<uint8_t>`; no address-space mapping |
| Import stub page | shared/deduplicated | arbitrary `VirtualAlloc` 64 KiB page |
| Instance cap | none | bounded only by 32-bit VA allocation success (64 MiB arena reservation per instance) |

Both LE and PE loaders relocate to the instance's actual image base; interface IDs and immediates that were relocated by the driver must be accepted in both linked (`0x12B38`, `0x11F98`, `0x12B48`) and mapped (`instance->mapped(...)`) forms in native shims. Each `SynthImpl` stores its own `imageBase` / `mappedDelta` / arena / fake COM objects; global COM/import handlers dispatch through the active instance (`gActive`), and driver execution (`constructor/boot/sendMidi/renderBlock`) is serialized by `gEngineMutex`. Mapping addresses do not need to be hardcoded: relocating the image at the allocated base and using per-instance mapped deltas produces byte-identical audio across arbitrary image/arena addresses (verified with effects and with the canonical ranges pre-occupied). The first instance still prefers `0x30000000`/`0x40000000` for historical parity and determinism; `0x10000000` is avoided because Windows MIDI enumeration can load `vstmididrv.dll` there. `VirtualAlloc` mappings are owned by `std::unique_ptr` with a `VirtualFree` deleter (`VirtualMapping`). `native/bin/ecwsynth-worker.exe` is built by CMake and found by `native_engine.py`; on Linux/macOS it is invoked under `wine`/`wine64` and paths are converted with `winepath -w` or a `Z:` fallback.

## Emulator memory layout

| Region | Constant | Value |
|---|---|---|
| Driver image (VxD or PE) | `BASE` | `0x00010000` |
| Stack | `STACK` / `STACK_SIZE` | `0x00200000`, `0x20000` |
| Return sentinel | `SENTINEL` | `0x00300000` (filled with `int3`; code hook stops on execution) |
| Heap | `HEAP_BASE`–`HEAP_LIMIT` | `0x00400000`–`0x04400000` (64 MiB, 16-byte aligned bump allocator) |
| Stub arena | `STUB_BASE`/`STUB_SIZE` | `0x04400000`, `0x100000` |
| Fake misc | `FAKE_MISC` | `0x04500000`, `0x100000` |

Hooks are installed only on the sentinel and the fake stub arena (`Emu.__init__`). Do **not** add a full-range Python code hook; Unicorn performance would collapse. Real driver code runs natively under Unicorn.

For PE drivers (`CTAUD2K.SYS`), `install_import_stubs` resolves every imported function to a `ret` stub in `STUB_BASE`, records `(dll, name)` in `import_stubs`, and patches the IAT entry at `BASE + iat_rva`. `on_stub` dispatches import stubs to `on_import`, which currently implements `ExAllocatePoolWithTag`, `ExFreePool`, and the interlocked helpers; unknown imports raise with the DLL/function name.

`Emu.make_object(typ, n_methods=0x200)` allocates a fake COM object: object memory plus a vtable whose entries point at tiny `ret` stubs in `STUB_BASE`. Each stub's address is registered in `stub_map[addr] = (obj, index, typ)`. `on_stub` handles all fake interface methods. Keep stub handler stack cleanup exact (see Traps below).

`Emu.alloc` is a simple bump allocator. Heap allocations are intentionally never freed; the POC is single-session.

## VxD boot sequence (`CreativeSynth.__init__`)

1. `load_le(vxd_path, BASE)` maps and relocates `CTAUD9X.VXD`.
2. `e.call(BASE + 0x534EF, eax=0x1B)` invokes the VxD control dispatch entry with the dynamic-init request.
3. Read `main = e.r32(BASE + 0x2F88C)` (global main object pointer created by init).
4. `e.call(0x5D530, ecx=main)` initializes the main driver object and its COS/registry-ish glue.
5. Create fake service objects:
   - `IFA` — `IID 0x12A08`
   - `IFB` — `IID 0x12988` (OS/file/memory service)
   - `IFC` — `IID 0x12B38` (stream/buffer service)
   - `ENG` — `IID 0x14898` (engine/stream factory interface)
   - `STR` — emulator-only stream object returned by `ENG+0x18`
6. Create synth:
   - `out = alloc(4)`
   - `e.call(0x30560, stack_args=(ifaceA, ifaceB, 0, out))`
   - object pointer is written to `out`.
7. Initialize secondary state:
   - `e.call(0x309F0, stack_args=(synth + 4, 1))`
   - must create non-null `[synth+0x30]` (engine/voice state). Driver fails/returns error if missing.
8. Open/start ECW synth:
   - `port_out = alloc(4)`
   - `e.call(0x30B90, stack_args=(synth, 0, port_out))`
   - driver queries `DEFAULT.ECW` path, opens/reads it through `IFB`, constructs the port object, and starts output.
   - `port = [port_out]`; `state = [synth+0x30]`; `buf = [synth+0x48]`; `half_bytes = [synth+0x4c]` (observed `0x400`).
9. On success, `CreativeSynth` holds:
   - `self.synth` — synth object base
   - `self.port` — port object returned by `0x30B90`
   - `self.state` — `[synth+0x30]`
   - `self.buf` — double-buffer pointer at `[synth+0x48]`
   - `self.half_bytes` — `[synth+0x4c]`, should be `BLOCK_BYTES == 1024`
   - `self.renderer` — `[state+0x0C]` renderer state
   - `self.renderer_flags_ptr` — `[renderer+0x14]`, self-pointer to `renderer+8`
   - `self.renderer_flags` — initial raw effect flags (observed `0`)

## WDM boot sequence (`CreativeWdmSynth.__init__`)

`CTAUD2K.SYS` has no named exports and is normally loaded by the WDM/portcls stack. The emulator skips `DriverEntry`/portcls and drives the synth class directly, reusing the same fake service objects as the VxD:

1. `Emu(wdm_path, ecw_path, driver_format="pe")` maps `CTAUD2K.SYS` at the preferred image base `0x10000` and patches its IAT imports.
2. Create fake `IFA`, `IFB`, `IFC`, `ENG`, `STR` objects via `e.create_service_interfaces()`.
3. Call the primary synth factory `FUN_00037093(IFA, IFB, 0, out)` (`ret 0x10`). The constructor installs three vtables at `synth+0/+4/+8`: primary `0x14984`, secondary `0x14960`, tertiary `0x14950`. Factory then calls primary vtable `+0x18` (`FUN_0003722d`), which QIs `IFB` for `iid=0x11F98`, stores the returned `IFC` at `synth+0x14`, and calls `IFC+0x80(IFC, synth+0xb0)` (sets the `0x2000` stack-probe size later used by render).
4. Call secondary interface method `FUN_00037421(synth+4, 1)` (vtable `0x14960+0x1C`): creates the 0x98-byte global file-service context `DAT_00047740` (holding the IFB pointer and ECW-loaded flag), creates the voice engine state at `synth+0x30` with 64 voices/16 channels, allocates the `0x800`-byte output buffer through `IFB+0x24` and zeroes it, and sets `synth+0x54 = 1`.
5. Call primary vtable `+0x10` `FUN_00037565(synth, 0, port_out)`: checks `synth+0x54`, loads `DEFAULT.ECW` through the global context using `IFB+0x108/0xDC/0xEC/0xE4/0xE0` (the driver's own ECW parser in `FUN_00038f6b`), creates the `0x14`-byte port object at `synth+0x3C` (`FUN_00037951`), and runs its `+0x40` method (`FUN_000379ca`), which calls primary vtable `+0x1C` (`FUN_00037796`) to configure state from the ECW header, create the engine stream via `ENG+0x18`, set `synth+0x38` (stream), `synth+0x48` (buffer linear address from `IFB+0x38`), `synth+0x4C = 0x400`, and start the stream. It then QIs the port for `iid=0x11CF8` and returns it in `port_out`.
6. `self.state = [synth+0x30]`; `self.buf = [synth+0x48]`; `self.half_bytes = [synth+0x4C] == BLOCK_BYTES`. The renderer core is `[state+0x0C]`; `core+0x14` is a self-pointer to the flags word at `core+8`, so `renderer_flags_ptr = [renderer+0x14]` matches the VxD layout.

## COM/service interface contracts implemented in `on_stub`

Calling convention is cdecl-style stack args; fake methods receive `this` at `[esp+4]` and user args after that. `ret_with(..., ab=N)` advances `esp` by `4 + N` (return address + N bytes of args).

### `IFB` — IID `0x12988`, OS/file/memory service

Observed/implemented methods (`off = method_index * 4`, relative to object vtable):

| Offset | Behavior |
|---|---|
| `0x00` | `QueryInterface(iid, out)`: returns `IFC` for `0x12B38` (VxD) or `0x11F98` (WDM), else `IFB`; writes pointer to `out`. |
| `0x04`/`0x08` | `AddRef`/`Release`: return 1 / 0. |
| `0x0C` | `get_config(out)`: first call stores `config_out`; fills `out = 0`, `out+4 = 64` (voice count used as `[synth+0x2c]`). Subsequent calls with same out receive no overwrites because the driver reuses the block. |
| `0x14` | Writes 0 to `out` (`args[1]`). |
| `0x1C`/`0x20` | Lock/unlock-style calls: no-op, **8-byte arg cleanup**. |
| `0x24` | Alloc(size): returns bump-allocated buffer, records in `alloc_map`. |
| `0x2C`/`0x30`/`0x34` | Free/lock/unlock-style calls: no-op, HRESULT 0. |
| `0x38` | Get linear address(handle): returns handle if in `alloc_map`, else 0. |
| `0x108` | `get_path(buf, name, size_ptr)`: for `default.ecw` returns configured `ecw_path` as ANSI bytes; writes byte count to `size_ptr`. |
| `0xDC` | `open(path, ..., out_handle)`: reads the host file into `self.files[fh] = [data, pos]`, writes handle to `args[3]`. Returns HRESULT; failure writes 0 handle and returns `0x80004005`. |
| `0xE0` | `close(handle)`: removes from `self.files`. |
| `0xEC` | `seek(handle, offset)`: sets file position. |
| `0xE4` | `read(handle, buf, flag, count)`: copies bytes from file position, returns bytes read. Args cleanup 20. |

### `IFC` — IID `0x12B38`, stream/buffer service

- `0x00` QueryInterface/self, `0x04`/`0x08` refcounts.
- `0x80`: writes `0x2000` to `args[1]` (buffer size expectation).
- `0x84`/`0x88`: no-op HRESULT (8-byte cleanup).

### `IFA` — IID `0x12A08`

- `0x00` QI/self, `0x04`/`0x08` refcounts.
- `0x24` alloc(size) → bump heap buffer. The driver loads an entire ECW bank into a single allocation (for example `0x7dc42e` bytes for `eapci8m.ecw`), so the heap is 64 MiB to accommodate the 8 MB bank plus runtime allocations.
- `0x38` get linear address(handle) → handle (8-byte cleanup).
- `0x68` create engine: writes `self.engine` to `args[4]`, returns HRESULT 0 (20-byte cleanup).
- `0x2C`/`0x30`/`0x34` no-op HRESULTs.

### `ENG` — IID `0x14898`

- `0x00` QI/self, `0x04`/`0x08` refcounts.
- `0x18` create stream: writes `self.stream` to `args[5]`, returns HRESULT 0 (24-byte cleanup).

### `STR` — emulator-only output stream fake

The synth's start/render path calls this object through the engine/stream service:

- `0x00` QI returns `STR`; `0x04`/`0x08` refcounts.
- `0x34`/`0x68`/`0x8C` no-op HRESULT, 8-byte cleanup.
- `0x0C`/`0x14` no-op, 4-byte cleanup.
- `0x5C`: returns `self.e.str_pos`. This is the position used by the driver to pick the output half of the synth buffer.

### Fake `COS` / COS interfaces

- `COS` `QI` creates a new fake object `COS_IF_<iid>` lazily and writes it to the out pointer.
- COS method `0x54` allocates a bytes buffer via `Emu.alloc`; `0xBC` returns 0; `0x58` no-op.
- `COS_IF_*` methods handle a couple of init calls (`0x1C` writes `0x1111` to `args[3]`; `0x18`/`0x2C` no-op).
- These exist only to satisfy VxD boot init; if the boot path starts calling new COS methods, add handlers in `on_stub` and log args to derive semantics.

## VxD interrupt (INT 0x20) shims (`on_intr`)

Token at `EIP`:
- `vxd = (token >> 16) & 0xFFFF`
- `svc = token & 0xFFFF`
- if `svc & 0x8000`: high-bit service; `args[0]` is return address, remaining args are service arguments, and the handler pops the return address before continuing.
- otherwise: service is at current EIP+4, args at current ESP.

Implemented service groups:

| VxD | Services | Behavior |
|---|---|---|
| `1` (VMM-ish) | `0x00` → `0x040A`; `0x01/0x03` → 1 and EBX=1; `0x04` → 1; `0x1C` service lookup (EAX low word `0x141C` → `input_buf`, `0x1810` → `output_buf`, else `-1`); `0x1D/0x26/0x27/0x28/0x3F/0x53` → 0; `0x25` → incrementing handle; `0x4F`/`0x50`/`0xA7` → bump alloc; `0x51` → 1; `0x52` → 0; `0x6F` fills 0x40-byte struct with heap-ish fields (`0x40000`, `0x20000`, `0x10000`, `0x10000`). |
| `0x27` | `1` → fake DDB in EAX and fake device info in EDX; `2` → 0. |
| `0x3FF8` | `1` → `self.cos_obj`; `2` → 1. |
| `0x33` | returns `0x13`. |

Only these shims are present. If a new code path hits unimplemented service, add logging (VxD, svc, args, EAX/EDX/EBX) and implement narrowly.

## Driver reverse-engineering landmarks

Addresses are **linked driver virtual addresses** (Ghidra base 0x10000, matching `BASE`).

### WDM (`CTAUD2K.SYS`)

`CTAUD2K.SYS` (PE32, image base `0x10000`) contains the same ECW synth/effects engine as `CTAUD9X.VXD` behind a WDM/COM-style object. Verified equal PCM output for the same bank/MIDI/effects. Named landmarks (all `FUN_000xxxxx` in Ghidra 12.2):

| Address | Role |
|---|---|
| `0x37093` | Primary synth factory `(IFA, IFB, reserved, out)`, `ret 0x10`; allocates 0xb4-byte object. |
| `0x370ee` | Synth constructor: vtables `0x14984` (primary), `0x14960` (secondary at `+4`), `0x14950` (tertiary at `+8`); stores IFA at `+0xC`, IFB at `+0x10`; default voice count `0x2C`, flag `+0xAC=1`. |
| `0x3722d` | Primary `+0x18`: QI IFB for `iid 0x11F98` -> `synth+0x14`, call `IFC+0x80(synth+0xB0)`. |
| `0x37421` | Secondary `+0x1C`: init state/buffer/global file context; call with `(synth+4, 1)`. |
| `0x37565` | Primary `+0x10`: ECW load + port creation/start; call with `(synth, 0, port_out)`. |
| `0x37796` | Primary `+0x1C`: configure state from ECW header, create/start stream, allocate `0x800` buffer, set `buf`/`half_bytes`. |
| `0x37922` | Primary `+0x24`: short MIDI dword dispatcher; call with `(synth, dword)`. Locks via IFB/IFC then calls `FUN_00037e72(state, dword)`. |
| `0x376fa` | Primary `+0x28`: render one block; reads stream position via `STR+0x5C`, chooses `buf`/`buf+0x400`, calls `FUN_000388d4(state, dest)`. |
| `0x37e72` | MIDI status dispatcher (notes, CC, program, aftertouch, pitch bend); channel array at `state+0x44`, channel fields `+0x2B8` program, `+0x2BA` bend range, `+0x2CC` pressure, `+0x2CE` bend offset. |
| `0x388d4` | Render engine: voice loop + destination pointer into `core+0xC`, calls effects dispatcher `FUN_0003acb0(core+0x10)`. |
| `0x3acb0` | Effects dispatcher; flags word at `[core+0x14]` = `core+8`. Chorus `flags & 0x300`, reverb `flags & 0x30000`, spatial `flags & 3`; same bit layout as VxD. |
| `0x37951` / `0x379da` | Port object constructor / QueryInterface (accepts IIDs `0x118B8`, `0x11CF8`). |
| `0x38f6b` / `0x395c0` | WDM ECW parser / file read helper using the shared IFB `0xEC` seek and `0xE4` read method offsets. |
| `0x14950` / `0x14960` / `0x14984` | Synth vtables in `.text` read-only data; port vtable at `0x149BC`. |

WDM synth object fields: `+0x0C` IFA, `+0x10` IFB, `+0x14` IFC from IFB QI, `+0x2C` voice count (64 after init), `+0x30` engine/voice state, `+0x34` engine/stream factory (`IFA+0x68` + QI `0x11CC8`), `+0x38` stream object, `+0x3C` port object, `+0x40` buffer object, `+0x44` buffer allocation handle, `+0x48` buffer linear address, `+0x4C` half bytes (`0x400`), `+0x54` initialized flag. State fields: `+0x0C` renderer core, `+0x44` 16 channel pointers, `+0x10` voice array, `+0x8` voice count. Renderer core fields: `+8` effects flags, `+0xC` destination pointer, `+0x14` pointer to `+8`, `+0x18`/`+0x1C`/`+0x20`/`+0x24`/`+0x28` internal DSP work buffers.

Kernel imports used on the synth path: `ntoskrnl.exe!ExAllocatePoolWithTag` (called from `FUN_00015ae0`) and `ExFreePool` (from `FUN_00015b3a`); other imports are not reached in the direct-synth boot path.

### VxD (`CTAUD9X.VXD`)

| Address | Role |
|---|---|
| `0x14668` | Synth class/factory GUID in data (`{12130C82-53E9-11D3-AD63-00AA004B8021}` observed at provider factory). |
| `0x2E2E0` / vtable `0x12154` | Provider class; factory method around `0x2E360` creates synth through `FUN_00030560`. |
| `0x30560` | Synth object factory; returns primary object with secondary interface at `+4`. |
| `0x309F0` | Secondary interface init (`this=synth+4`, arg=1); creates engine/voice state at `[synth+0x30]`. |
| `0x30B90` | Primary method `+0x10`; open/start, ECW loading and port creation; writes port pointer to out arg. |
| `0x30D90` | Primary render entry (`this=synth`); writes one 1024-byte stereo block to synth output buffer. |
| `0x51800` | Render wrapper into state `[+0xC]` stream/path; calls `0x4CAA0`. |
| `0x4CAA0` | Voice oscillator/sample mix loop. |
| `0x4FD40` | Output/stream buffer commit path called from render. |
| `0x311B0` | Port interface `+0x10`; accepts one WinMM `MIM_DATA`-style dword. |
| `0x311D0` | Port interface `+0x14`; long-message entry (not used by POC). |
| `0x31030` | Calls `0x4EF40` for short MIDI dispatch. |
| `0x4EF40` | MIDI status dispatch (note on/off, CC, program, pitch bend, etc.). |
| `0x4F4F0` | CC handler; CC6 writes one byte through `[channel+0x2c5]`; CC98-101 call `0x408E0`; CC121/123 reset channel. |
| `0x408E0` | RPN/NRPN target selection; RPN 0/0 selects `channel+0x2BA`, 0/1 `+0x2BB`, 0/2 `+0x2BC`. |
| `0x4F690` | Pitch bend handler; scales 14-bit bend by range byte at `channel+0x2BA`. |
| `0x407B0` / `0x40840` | Channel reset/default init; default pitch-bend range `+0x2BA` is `2`. |
| `0x4F0F0` | Helper used by `0x4EF40` for channel/voice default handling. |
| `0x3C390` | Renderer post-effects dispatcher; checks flags bits. |
| `0x40AD0` | Software chorus DSP (`flags & 0x300`). |
| `0x4E040` | Software reverb DSP (`flags & 0x30000`); wet shift depends on `(flags >> 16) & 3`. |
| `0x40CD0` / `0x61220` | Stereo/spatializer modes (`flags & 3 == 1` / `== 2`; `3` bypass). |

Synth object field offsets observed:

- `[synth+0x28]`: config block copy
- `[synth+0x2C]`: voice count (set from `IFB+0x0C` config `+4` = 64)
- `[synth+0x30]`: engine/voice state
- `[synth+0x3C]`: port object
- `[synth+0x48]`: output buffer pointer
- `[synth+0x4C]`: half-buffer byte count (`0x400` = 1024)

### ECW loading path

The driver's `0x30B90` start path drives ECW loading. The emulator's `IFB+0x108` shim resolves `default.ecw` to the configured `ecw_path` (by default `driver/DEFAULT.ECW` next to the scripts). It:

1. Gets the ECW path through `IFB+0x108` (`default.ecw`).
2. Opens and seeks/reads the file through `IFB+0xDC/0xE4/0xEC`.
3. Chooses the bank/sample path and constructs its port/synth state.
4. Starts output by querying `IID 0x14898` and creating a stream (`ENG+0x18`), then setting up the double buffer (`buf` at `synth+0x48`).

`--ecw` only changes the file returned for `default.ecw`; no MIDI bank-select semantics are implemented in the CLI.

### MIDI short-message path

```
WinMM MIM_DATA param1 or RtMidi 3-byte message (status | data1<<8 | data2<<16)
  → CreativeSynth.send_midi(dword)
  → FUN_000311B0(port, dword)            [port interface +0x10]
  → FUN_00031030
  → FUN_0004EF40                         [status dispatch]
```

`WinMidiInput` callback pushes `int(param1) & 0xFFFFFFFF` into a deque. The Linux `RtMidiInput` keeps an RtMidi queue and polls nonblocking `get_message()` during the same phase, converting each 3-byte event to the identical dword. `run_realtime` drains either backend each audio block and calls `synth.send_midi(msg)`. For `--midi-file`, `load_midi_events()` uses `mido` to convert channel messages to the same dword form and schedules them by frame position during offline rendering.

Channel state is pointed to by `[state+0x44 + channel*4]`. Relevant channel fields:

- `+0x2B8` — current program
- `+0x2B9` — bank
- `+0x2BA` — pitch-bend range in semitones (default `2`, set via RPN 0/0 + CC6)
- `+0x2BB` / `+0x2BC` — RPN 0/1 / 0/2 target bytes
- `+0x2C5` — current data-entry target pointer (CC6 writes one byte through it)
- `+0x2CB` — computed pitch-bend offset added to voice pitch
- `+0x2CD` — raw 14-bit bend value

The driver's standard CC handler leaves CC91/CC93 stored but does not use them for effects; the renderer reads its own flag word instead. RPN 0/0 (`CC101=0`, `CC100=0`, then `CC6=N`) works natively in the driver; `CC38` (Data Entry LSB) is ignored and `CC6` is 7-bit, so `N` is `0..127` with no 24-semitone cap in the driver.

### SysEx and GM reset

`FUN_0004EF40` (synth dword dispatcher at `FUN_00031030`) handles only status high nibbles `0x80`, `0x90`, `0xB0`, `0xC0`, `0xD0`, `0xE0`; there is no SysEx status case. Port `+0x10` (`FUN_000311B0`) forwards one dword to it. Port `+0x14` (`FUN_000311D0`) dereferences one dword from its pointer and forwards that dword through the same path; it is not a byte-stream SysEx receiver. Therefore arbitrary SysEx cannot be rendered by this synth engine.

Host handling in `CreativeSynth`:

- `send_sysex(data)` validates `F0...F7`, recognizes Universal Non-Real-Time GM messages `F0 7E <dev> 09 01|02|03 F7`, and calls `reset_gm()`; other SysEx returns `False`.
- `reset_gm()` sends only driver-supported short messages per channel:
  - CC120 (all sound off), CC123 (all notes off), CC121 (reset all controllers)
  - sustain/sostenuto/soft/portamento off (CC64/66/67/65), modulation/breath off (CC1/2), portamento time (CC5), legato/hold2 off (CC68/69)
  - volume 100 (CC7), pan center 64 (CC10), expression 127 (CC11), bank MSB/LSB 0 (CC0/32)
  - pitch-bend center `E0 ch 00 40`
  - program 0 (`C0 ch`)
  - RPN 0/0 pitch-bend range 2 (`CC101/100/6/38`) then RPN null (`CC101=127`, `CC100=127`)
- `send_midi_event(event)` dispatches integer short messages to `send_midi()` and bytes/bytearray/memoryview to `send_sysex()`.

### Software post-effects flags

The renderer state is `[state+0x0C]`; its flags word is `[renderer+0x14]` (a self-pointer to `renderer+8`). `CreativeSynth` captures this pointer at boot as `renderer_flags_ptr`.

| Bits | Field | Values |
|---|---|---|
| `0x000003` | spatial | `0` off, `1` mode 1, `2` mode 2, `3` bypass |
| `0x000300` | chorus | `0` off, `1` low gain (`0x100`), `2` full gain (`0x200`), `3` low (`0x300` behaves as `0x100`) |
| `0x030000` | reverb | `0` off, `1..3` increasing wet level |

`CreativeSynth.set_effects(reverb, chorus, spatial)` builds `(reverb << 16) | (chorus << 8) | spatial` and writes it. The default word is `0` (dry, mono-duplicated output). CLI options `--reverb`, `--chorus`, `--spatial` call this after boot and before MIDI/render starts.

The original VxD dispatcher (`fn_3c390`) had a stack-clobber bug that made chorus suppress reverb/spatializer and reverb suppress spatializer. `native/src/vxd_compiled.cpp` intentionally fixes issue #3 by applying each enabled effect independently using the saved flags word. Original mapped VxD/WDM/Unicorn paths still reproduce the original priority behavior.

### Render path and buffer convention

`CreativeSynth.render_block()`:

```python
self.e.str_pos = 0
self.e.call(0x30D90, stack_args=(self.synth,))
return self.e.read(self.buf + self.half_bytes, self.half_bytes)
```

The driver render routine consults the stream/position path (`0x30D90` → `0x51800` → `0x4CAA0` and `0x4FD40`) and writes one 1024-byte block. With `str_pos = 0` the observed output lands at `buf + half_bytes` (`buf + 0x400`). That is why `render_block` reads from `buf + half_bytes`. If you change the fake stream position or driver state, re-check which half is written before trusting the output.

Observed after a MIDI note-on:

- Nonzero PCM immediately after the first render calls.
- C4 (note 60) produces a fundamental around 260–262 Hz plus a ~522 Hz harmonic.
- Stereo channels were identical with flags `0` (mono content duplicated by driver output path); effects make L/R differ.

## Call-site stack cleanup / call-argument detection

Stub methods are cdecl-style: the caller pushed arguments and expects the callee to return without popping them; the emulator stub must pop the arguments before returning to the caller (`ret_with` sets ESP += 4 + arg_bytes and EIP = return address).

Two mechanisms:

1. `Emu.call_argbytes` — explicit overrides for known call sites (lines 69–84). These are critical for boot and synth methods.
2. `detect_call_arg_bytes(retaddr)` — reverse-disassembles up to 72 bytes before a return address with Capstone, counts `push`/`pop`/`sub esp`/`add esp`, and caches the inferred argument byte count. Used for boot-path stubs when no explicit entry exists.

**Trap:** if a stub pops the wrong number of bytes, the stack systematically shifts and the driver returns into random object memory (e.g. `0x49783a`). When adding a stub or seeing unexplained jumps into data:

1. Check the actual caller's pushes at the return address in `ctaud_full_dis.txt` / Capstone.
2. Add an explicit `call_argbytes[retaddr] = bytes` override or pass exact `ab=` to `ret_with`.
3. Re-run the shortest boot/render test and check for the return sentinel.

Historical bug fixed this way: `IFB+0x1C` was auto-detected as 12 bytes of args, but the driver call site pushes only `this + handle` = 8 bytes. Explicit `ab=8` is now used in `on_stub` for `IFB+0x1C/0x20`.

## Performance

Observed on the development machine:

- Synth initialization (boot + ECW load + start): ~0.9 s (Unicorn); native worker ~0.07–0.15 s.
- Render: ~1.06 ms per 256-frame block in Unicorn; ~0.034 ms per block in the native worker (two orders of magnitude faster than real-time), same 1024-byte output.
- Realtime loop calls `stream.write(block)` with a small blocking buffer; no separate audio callback is used. If glitches appear, increase sounddevice device buffer or tune `latency`, not render speed first.

## Audio/MIDI host details

- `midiio.py` uses `python-rtmidi` as the only live-input backend on all platforms (WinMM on Windows, CoreMIDI on macOS, ALSA/JACK on Linux). There is no WinMM ctypes backend anymore.
  - Import failure is captured in `_rtmidi_import_error` and surfaced by `rtmidi_import_error()` / `--list-devices` instead of silently showing "no backend".
  - `_rtmidi_inputs()` probes every compiled RtMidi API, deletes clients for APIs with no ports, and returns the first API with input ports. `RtMidiInput` opens a named client, keeps SysEx enabled (`ignore_types(sysex=False, timing=True, active_sense=True)`), and drains queued events without callbacks so ordering stays deterministic with the render loop. `drain()` returns int short-message dwords and `bytes` for SysEx.
  - `default_midi_backend()` returns `rtmidi` when importable; CLI `--midi-backend auto|rtmidi` accepts only `auto`/`rtmidi` (`winmm` raises a removal hint).
  - `python-rtmidi` 1.5.8 has prebuilt wheels only for Python 3.10–3.12; on Python 3.13+ it builds from source and requires a C++ toolchain (plus ALSA/JACK headers on Linux). Missing build prerequisites were the likely cause of reported "no RtMIDI backend" on Linux; the new import diagnostic makes this explicit.
- `synth_cli.py`:
  - At import time, `_ensure_local_venv()` checks for `numpy`, `sounddevice`, `unicorn`, `capstone`, `mido`, and `rtmidi` on all platforms; if any are missing and the adjacent `.venv` has a matching platform interpreter (`.venv\Scripts\python.exe` on Windows, `.venv/bin/python*` elsewhere), it re-runs the script under that interpreter (on Windows via `subprocess.call` so stdout/exit codes/Ctrl+C are preserved; `os.execv` elsewhere). This prevents `ModuleNotFoundError` when run with system `python`, and also works with a `.venv` created by uv.
  - `build_parser()` defines the full `--help`/`--usage` prompt with grouped options and examples; `-?` and `/?` are normalized to `--help` in `main`. `--sysex HEX` is repeatable and sends startup SysEx via `parse_hex_bytes()`.
  - Invoking `synth_cli.py` with no arguments prints the help/usage prompt and exits 0. `--run` starts playback with automatic/default device selection (needed because no-arg invocation no longer starts the synth).
  - MIDI backend selection uses `resolve_midi_backend()` and `open_midi_input()`. `--midi-backend auto|rtmidi` defaults to `auto`; both select `rtmidi`.
  - `select_midi_input(spec=0, backend="auto")`: numeric 0-based index or case-insensitive substring within the RtMidi input list; default `0`. Out-of-range errors point to `--list-devices`.
  - Driver selection: `--driver decompiled|vxd|wdm` defaults to `decompiled`; `--vxd PATH` activates the mapped native VxD loader when `--driver vxd`; `--wdm PATH` overrides the WDM path; `--ecw PATH` overrides the bank. `main()` instantiates `NativeCreativeSynth` with `engine_mode="native"` only when the explicit VxD path is supplied (otherwise `"decompiled"`), `CreativeSynth` for Unicorn VxD, or `NativeCreativeWdmSynth`/`CreativeWdmSynth` for WDM.
  - `list_audio_outputs()`: filters sounddevice devices to stereo outputs (`max_output_channels >= 2`) and assigns a logical 0-based index to each; returns tuples `(logical_index, sounddevice_device_id, name, samplerate, is_system_default)`. `print_devices()` displays these 0-based indices.
  - `select_audio_output(spec=0)`: accepts the logical 0-based index from `list_audio_outputs()` (default `0`) or a name substring, and returns `(sounddevice_device_id, name)`. Do not confuse the displayed logical index with sounddevice's raw device id.
  - `choose_output_rate`: tries 22,050 Hz first, then 48k/44.1k/96k, then device default; if chosen rate != 22050, `LinearResampler` linearly interpolates stereo frames.
  - `next_output_wav_path(directory=None, now=None)`: finds existing `ecwsynth_output_YYYYMMDD_N.wav` files in cwd, takes the maximum numeric `N`, returns `N+1`. Date is local `datetime.now()` formatted `%Y%m%d`.
  - `WavRecorder`: streaming stereo int16/22,050 Hz WAV writer; `WavLogController` tracks the active recorder and `toggle()` stops or starts a new auto-numbered file. `run_realtime` writes the native (pre-resample) block to the active recorder and closes it in `finally`, including on `Ctrl+C`.
  - `poll_console_keys()`: non-blocking `msvcrt.kbhit/getwch` on Windows. On POSIX it first enables terminal cbreak/no-echo through `termios`, then uses nonblocking `select` + `read(1)`; restore is registered with `atexit`. This lets bare `W` toggle logging without Enter. `W`/`w` toggles WAV logging; `\x03` raises `KeyboardInterrupt`. Keep key polling non-blocking; do not use `input()`.
  - `run_realtime`: opens an `OutputStream` when audio is enabled, writes each block, and maintains real-time pacing using `time.monotonic` for stream/live-MIDI modes. Live WAV capture without audio (`--no-audio`) still paces via `live_midi`; do not remove this pacing or incoming MIDI lands in the wrong recording window. With `--wav`, audio setup failures warn and continue WAV-only.
  - `load_midi_events(path)`: uses `mido` to merge tracks, track tempo changes with `mido.tick2second`, convert short channel messages to the driver dword format, retain `msg.type == "sysex"` as raw `F0..F7` bytes, and schedule events at 22,050 Hz frame positions. Only unsupported non-SysEx messages are skipped/counted. `run_midi_file` renders offline in 256-frame blocks and calls `synth.send_midi_event(event)`; unhandled non-GM SysEx is reported. Duration is MIDI length + `--tail`, or exact `--seconds` if supplied. `--midi-file` requires `--wav` and cannot be combined with `--test-note`.
  - Test note schedule: note-on at block 0; note-off after `hold_blocks = round(hold * 22050 / 256)` blocks.

## Portability contract

| Environment | Live MIDI input | Audio output | Notes |
|---|---|---|---|
| Windows native or Wine Python | `python-rtmidi` (WinMM API) | sounddevice/PortAudio | Local `.venv` uses `.venv\Scripts\python.exe`. `python-rtmidi` 1.5.8 has wheels through Python 3.12; newer Python builds from source (MSVC). |
| macOS | `python-rtmidi` (CoreMIDI API) | sounddevice/PortAudio | `python-rtmidi` is an unconditional dependency; pip/uv install CoreMIDI wheels for Python 3.10–3.12 or build from source. |
| Native Linux | `python-rtmidi` (ALSA/JACK API) | sounddevice/PortAudio | Offline/test-note/WAV paths do not need a sound card. Debian may need `libportaudio2`, `libasound2-dev`, `libjack-jackd2-dev` when building from source; ALSA sequencer endpoints must expose MIDI ports. |
| Offline only (`--wav`, `--midi-file`, `--test-note --no-audio`) | none required unless live capture is requested | may be disabled with `--no-audio` | Portable Python/Unicorn/numpy path on all platforms; works for `--driver decompiled`, `--driver vxd`, and `--driver wdm`. |

Observed WSL Debian 13 caveats/evidence: `sounddevice` required system PortAudio (`libportaudio2`), and this environment exposed no `/dev/snd/seq`, so plain RtMidi enumeration failed. Offline rendering succeeded natively. After installing `jackd2`/JACK headers and rebuilding `python-rtmidi` so its compiled APIs were ALSA+JACK, a virtual JACK output feeding `--midi-backend rtmidi` produced a valid live capture (`RtMidiOut Client:ECW Feeder`, 2 s, nonzero PCM). On a standard Linux desktop use ALSA sequencer ports or JACK; WSL needs one of those endpoints.

## Verification checklist

Native worker build (MSYS2 MinGW32 shell on Windows):

```bash
cd native
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
```

Windows run from `swsynth_poc/` with `.venv\Scripts\python.exe`; Linux can use `uv run python synth_cli.py ...` or `.venv/bin/python`.

Native-vs-Unicorn parity check (byte-identical for dry/single effects and 8 MB bank; combined effects differ intentionally in the decompiled engine because of the issue #3 fix):

```powershell
.venv\Scripts\python.exe -c "import synth_engine as s, native_engine as n; ref=s.CreativeWdmSynth(); a=ref.render_block(); ref.close(); print(len(a))"
.venv\Scripts\python.exe synth_cli.py --driver wdm --engine native --wav native.wav --test-note --seconds 0.5 --reverb 2 --chorus 1 --spatial 1 --no-audio
.venv\Scripts\python.exe synth_cli.py --driver wdm --engine unicorn --wav unicorn.wav --test-note --seconds 0.5 --reverb 2 --chorus 1 --spatial 1 --no-audio
fc /b native.wav unicorn.wav
```

Native compiled VxD parity note: `CTAUD9X.VXD` is not required by `NativeCreativeSynth` or the C++/VST VxD path; the compiled engine reads only the ECW bank. Compare it against `CreativeSynth` (Unicorn) for the same bank/MIDI/effects, and test with a nonexistent `--vxd` path to confirm no driver-image dependency.

WDM parity check: for the same ECW bank, MIDI input, and effect flags, `CreativeWdmSynth` should produce byte-identical blocks to `CreativeSynth` (verified on the source driver `CTAUD2K.SYS` for 20 blocks of note C4 with reverb/chorus/spatial enabled).

```powershell
# 1. Quick offline render: must be 2ch/22050Hz, nonzero peak, note decays after hold
.venv\Scripts\python.exe synth_cli.py --wav out.wav --test-note --seconds 1.2 --note 60 --velocity 110 --no-audio

# 1b. Same using the WDM driver engine (must match VxD PCM)
.venv\Scripts\python.exe synth_cli.py --driver wdm --wav out_wdm.wav --test-note --seconds 1.2 --note 60 --velocity 110 --no-audio

# 2. Realtime audio default output: exit code 0
.venv\Scripts\python.exe synth_cli.py --test-note --seconds 0.8 --note 62

# 3. Forced resample path: exit code 0
.venv\Scripts\python.exe synth_cli.py --test-note --seconds 0.8 --note 62 --samplerate 48000

# 4. Device enumeration (python-rtmidi + audio outputs)
.venv\Scripts\python.exe synth_cli.py --list-devices

# 5. Offline MIDI-file render (requires a .mid file; duration = file length + tail)
.venv\Scripts\python.exe synth_cli.py --wav song.wav --midi-file song.mid --no-audio
```

Linux equivalent, for example:

```bash
uv run python synth_cli.py --wav out.wav --test-note --seconds 1.2 --note 60 --no-audio
uv run python synth_cli.py --list-devices
```

Live MIDI smoke test (loopMIDI on Windows):

```powershell
# Terminal 1: capture 3s of live MIDI to WAV (add --no-audio for capture-only)
.venv\Scripts\python.exe synth_cli.py --wav midi_live.wav --seconds 3 --midi 4 --no-audio

# Terminal 2: send a note through a MIDI output/loopback port after CLI is ready
# (Use any MIDI tool, e.g. mido's python-rtmidi output backend)
```

A successful live capture has nonzero PCM starting after the note-on and decaying after note-off (previously observed peak ~4236, nonzero region inside the 3 s file). For the keyboard toggle path, run `synth_cli.py --run` in a real console and press `W`; the auto file appears in the current working directory (`ecwsynth_output_YYYYMMDD_N.wav`) and is finalized when `W` is pressed again or Ctrl+C is sent. On POSIX terminals cbreak mode makes the bare `W` sufficient without Enter.

## Extension guidance

- **Arbitrary SysEx**: live SysEx capture (RtMidi SysEx events) and offline SysEx are implemented, but neither driver synth engine has a SysEx dispatcher (`CTAUD9X` `FUN_4EF40` and `CTAUD2K` `FUN_00037e72` only handle short channel messages). General SysEx cannot be rendered without a host-side semantic implementation like `reset_gm()`; do not claim SysEx bytes are passed intact to the driver. If adding another host-side SysEx interpreter, validate `F0..F7` and implement semantics with supported short messages.
- **Backend/device indexing**: `python-rtmidi` exposes one native API per platform (WinMM, CoreMIDI, ALSA/JACK), but port indices still depend on the OS MIDI stack. Use `--list-devices`; `--midi 0` means the first port in that list.
- **Bank selection**: currently `IFB+0x108` maps `default.ecw` to `--ecw` in both drivers. Other name mappings can be added there after tracing how the driver requests bank names.
- **New VxD/WDM versions**: hardcoded addresses and field offsets are specific to the source driver `CTAUD9X.VXD` and `CTAUD2K.SYS`. For other driver variants, re-run the Ghidra/Unicorn landmarks and update boot addresses; don't assume compatibility.
- **Reusable C++ core / VST2**: `native/src/ecw_synth.h` is the integration point for the 32-bit VST2 plugin and future formats; the 64-bit Windows VST2 DLL uses `ecw::CompiledVxdSynth` directly by default and `ecwcli::SynthBackend` over the 32-bit worker only for explicitly mapped VxD/WDM configurations. Keep `Synth::Impl` free of the stdio worker protocol. `native/src/synth_core.cpp` assumes a 32-bit Windows host and supports multiple simultaneous `Synth` objects per process (no fixed cap): compiled VxD instances keep independent state in `CompiledVxdSynth`, while mapped WDM instances use per-instance relocated image/arena mappings and a global execution mutex. Keep `gActive` set through `ActiveGuard` around every mapped driver entry that can call fake COM/VxD/import handlers; keep the first-instance canonical preferred bases (`0x30000000`/`0x40000000`) for single-instance WDM parity, with arbitrary `VirtualAlloc` fallback/other instances.
- **C++ CLI backend rules**: 32-bit Windows CLI/VST links `ecw_synth_core` directly (`ECW_DIRECT_NATIVE`); 64-bit x86 CLI links `ecw_compiled_core` and runs the compiled CTAUD9X engine in-process for `--driver decompiled`, using the 32-bit worker process only for explicitly mapped VxD/WDM and failing (not falling back to Unicorn) when the worker/Wine is unavailable for those. Keep C++ CLI WAV output byte-identical to Python native for test-note, MIDI-file, effects, and 8 MB bank cases.
- **Nightly x86-64 ISA gate**: `.github/workflows/nightly.yml` rejects the Linux x86-64
  artifacts when their `.note.gnu.property` marks any `x86-64-vN` level as needed.
  `-march=x86-64` alone is not enough on the Ubuntu 26.04 runner: its default
  `APT::Architecture-Variants "amd64v3"` installs the x86-64-v3 `libc6-dev`, whose
  `crt1.o`/`Scrt1.o`/`crti.o` mark `GNU_PROPERTY_X86_ISA_1_NEEDED = baseline, v2, v3`, and
  the linker merges that note into every binary; glibc's `dl_isa_level_check` then aborts on
  an older CPU with "CPU ISA level is lower than required" (verified locally: `ld -r` against
  the archive's `_amd64v3.deb` startup files yields the v2/v3 list, `_amd64.deb` stays
  baseline). The linux-x64 job clears the variant through `/etc/apt/apt.conf.d/zz-baseline-variants`,
  reinstalls baseline `libc6-dev` (same version, so a plain install keeps the variant files),
  and checks `gcc -print-file-name=Scrt1.o` before compiling. readelf prints the merged note as
  a comma-separated level list, so match tokens instead of comparing whole strings. PE/COFF has
  no ISA property note at all, so the windows-x64 job asserts `objdump -f` reports
  `pei-x86-64` rather than running readelf on `.exe`/`.dll`/`.clap`.
- **RtMidi import failures**: on Python versions without a `python-rtmidi` wheel, installation builds from source. A missing compiler/headers leaves `rtmidi` unimportable; `midiio.rtmidi_import_error()` and `--list-devices` report the actual error. Keep that diagnostic; don't hide import errors behind a generic "no backend" message.
- **Stub failures**: add temporary logging in `on_stub` for `(typ, off, args, retaddr)` and `on_intr` for `(vxd, svc, args)`; remove temporary logs before committing. Native equivalents: log in `dispatchStub`/`dispatchIntr` in `native/src/synth_core.cpp`; keep COM stack cleanup exact (`retWith(...)`). Check stack cleanup first when control-flow goes bad.
- **Do not change driver file contents or ECW bank data.** The POC reads the source driver `driver/` files read-only into emulated memory.
- **Native engine parity**: after changing `synth_engine.py` or `native/src/`, keep `NativeCreativeSynth`/`NativeCreativeWdmSynth` byte-identical to the Unicorn classes for both VxD/WDM dry and single-effect paths, and keep the C++ CLI/VST direct core byte-identical too. The decompiled VxD engine intentionally fixes issue #3 for combined effects, so combined-effect output diverges from the original mapped/Unicorn drivers in the fixed direction; single-effect and dry parity remain required. The VxD parity target is the compiled reconstruction in `native/src/vxd_compiled.cpp` (including all four banks and random MIDI/effects sequences), and it must not read `CTAUD9X.VXD`. Build `vxd_compiled.cpp` with `-msse2 -mfpmath=sse`: the original VxD renderer runs x87 in 24-bit single precision and SSE matches its per-operation rounding (CMake sets this per-source). For the WDM mapped path, the first instance prefers canonical bases (`0x30000000` image / `0x40000000` arena); additional instances and fallback use arbitrary `VirtualAlloc` bases with relocations applied at allocation time (verified byte-identical, including effects and pre-occupied canonical ranges). `0x10000000` is avoided because `vstmididrv.dll` can occupy it after MIDI enumeration. PE relocation delta and relocated IID checks (`mapped(...)`) must stay in sync when changing image bases.
- **WinMM ctypes removal**: live MIDI now goes only through `python-rtmidi` on all platforms; do not reintroduce a WinMM backend or platform-specific dependency marker.
