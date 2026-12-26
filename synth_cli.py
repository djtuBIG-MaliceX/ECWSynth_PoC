#!/usr/bin/env python3
"""Command-line Creative S/W Synth host.

Runs the compiled CTAUD9X decomposition (--driver decompiled or native VxD),
the original Creative AudioPCI software synthesizer ECW engine in Unicorn
(CTAUD9X.VXD or the WDM CTAUD2K.SYS equivalent), or the native WDM worker,
accepts MIDI through python-rtmidi (WinMM, CoreMIDI, ALSA/JACK), and plays the
rendered 22.05 kHz stereo output through sounddevice/PortAudio.
"""

from __future__ import annotations

import argparse
import os
import sys
import time
import wave
from datetime import datetime
from pathlib import Path


def _ensure_local_venv():
    """Re-exec with the bundled venv if the current interpreter lacks deps."""
    import importlib.util

    required = ["numpy", "sounddevice", "unicorn", "capstone", "mido", "rtmidi"]
    missing = False
    for name in required:
        try:
            if importlib.util.find_spec(name) is None:
                missing = True
                break
        except Exception:
            missing = True
            break
    if not missing:
        return
    here = os.path.dirname(os.path.abspath(__file__))
    candidates = []
    if os.name == "nt":
        candidates.append(os.path.join(here, ".venv", "Scripts", "python.exe"))
    else:
        candidates.extend(
            [
                os.path.join(here, ".venv", "bin", "python"),
                os.path.join(here, ".venv", "bin", "python3"),
            ]
        )
    venv_py = next((p for p in candidates if os.path.exists(p)), None)
    if venv_py is None:
        return
    if os.path.normcase(os.path.abspath(sys.executable)) == os.path.normcase(os.path.abspath(venv_py)):
        return
    cmd = [venv_py, os.path.abspath(__file__), *sys.argv[1:]]
    if os.name == "nt":
        # Windows os.execv launches the child asynchronously and exits the
        # parent. Wait for the child instead so console output/exit codes and
        # Ctrl+C behavior match the direct venv invocation.
        import subprocess

        try:
            raise SystemExit(subprocess.call(cmd))
        except KeyboardInterrupt:
            raise SystemExit(0)
    os.execv(venv_py, cmd)


_ensure_local_venv()

import mido
import numpy as np

from synth_engine import (
    CreativeSynth,
    CreativeWdmSynth,
    SAMPLE_RATE,
    CHANNELS,
    DEFAULT_VXD,
    DEFAULT_WDM,
    DEFAULT_ECW,
)
from midiio import (
    available_midi_backends,
    list_midi_inputs,
    midi_backend_display,
    open_midi_input,
    resolve_midi_backend,
    rtmidi_import_error,
    select_midi_input,
)
from native_engine import (
    NativeCreativeSynth,
    NativeCreativeWdmSynth,
    native_worker_available,
)


def list_audio_outputs():
    import sounddevice as sd
    devices = sd.query_devices()
    default_out = None
    try:
        d = sd.default.device
        if isinstance(d, (tuple, list)) and len(d) > 1 and d[1] is not None and d[1] >= 0:
            default_out = int(d[1])
    except Exception:
        pass
    out = []
    for dev_id, dev in enumerate(devices):
        if dev.get("max_output_channels", 0) >= 2:
            # (list index shown to the user, sounddevice device id, name, rate, is system default)
            out.append((len(out), dev_id, dev["name"], dev.get("default_samplerate", 0), dev_id == default_out))
    return out


def select_audio_output(spec=0):
    outputs = list_audio_outputs()
    if not outputs:
        raise ValueError("No 2-channel audio output devices found")
    if spec is None:
        spec = 0
    s = str(spec).strip()
    if s.isdigit():
        idx = int(s)
        for logical, dev_id, name, _rate, _isdef in outputs:
            if logical == idx:
                return dev_id, name
        raise ValueError(
            f"Audio output index {idx} out of range (0..{len(outputs)-1}); use --list-devices"
        )
    for _logical, dev_id, name, _rate, _isdef in outputs:
        if s.lower() in name.lower():
            return dev_id, name
    raise ValueError(
        f"No 2-channel audio output matches {spec!r}; use --list-devices to see available outputs"
    )


def pacing_clock() -> float:
    """Clock used for audio pacing; CLOCK_BOOTTIME includes system suspend."""
    bootTime = getattr(time, "CLOCK_BOOTTIME", None)
    if bootTime is not None:
        try:
            return time.clock_gettime(bootTime)
        except (AttributeError, OSError):
            pass
    return time.monotonic()


def choose_output_rate(sd, device, requested: int | None) -> int:
    def works(rate):
        try:
            sd.check_output_settings(device=device, samplerate=rate, channels=2, dtype="int16")
            return True
        except Exception:
            return False

    if requested:
        if not works(requested):
            raise RuntimeError(f"Audio output does not accept {requested} Hz stereo int16")
        return requested
    if works(SAMPLE_RATE):
        return SAMPLE_RATE
    for rate in (48000, 44100, 96000):
        if works(rate):
            return rate
    try:
        dev = sd.query_devices(device, "output") if device is not None else sd.query_devices(kind="output")
        rate = int(round(float(dev.get("default_samplerate", 48000))))
        if works(rate):
            return rate
    except Exception:
        pass
    raise RuntimeError("No usable stereo output sample rate found")


class LinearResampler:
    """Linear inter-polator for the fallback path where the device rejects 22050 Hz."""

    def __init__(self, src_rate: int, dst_rate: int):
        self.ratio = src_rate / float(dst_rate)
        self.t = 0.0

    def process(self, frames: np.ndarray) -> np.ndarray:
        n = len(frames)
        out = []
        t = self.t
        while t < n:
            i = int(t)
            frac = t - i
            a = frames[i]
            b = frames[i + 1] if i + 1 < n else frames[i]
            out.append(a * (1.0 - frac) + b * frac)
            t += self.ratio
        self.t = t - n
        if not out:
            return np.zeros((0, 2), dtype=np.int16)
        return np.clip(np.asarray(out, dtype=np.float32), -32768, 32767).astype(np.int16)


def next_output_wav_path(directory=None, now=None):
    base = Path(directory) if directory is not None else Path.cwd()
    day = (now or datetime.now()).strftime("%Y%m%d")
    prefix = f"ecwsynth_output_{day}_"
    max_index = 0
    for entry in base.glob(prefix + "*.wav"):
        if not entry.is_file():
            continue
        suffix = entry.stem[len(prefix):]
        if suffix.isdigit():
            max_index = max(max_index, int(suffix))
    return base / f"{prefix}{max_index + 1}.wav"


class WavRecorder:
    def __init__(self, path, samplerate=SAMPLE_RATE, channels=CHANNELS):
        self.path = Path(path)
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self._wave = wave.open(str(self.path), "wb")
        self._wave.setnchannels(channels)
        self._wave.setsampwidth(2)
        self._wave.setframerate(samplerate)
        self.frames = 0
        self.peak = 0

    def write(self, block: np.ndarray):
        if self._wave is None:
            return
        arr = np.asarray(block, dtype=np.int16)
        if arr.size == 0:
            return
        self._wave.writeframes(arr.astype("<i2", copy=False).tobytes())
        self.frames += int(arr.shape[0])
        peak = int(np.max(np.abs(arr.astype(np.int32))))
        if peak > self.peak:
            self.peak = peak

    def close(self):
        if self._wave is not None:
            try:
                self._wave.close()
            finally:
                self._wave = None
        return self.frames, self.peak


class WavLogController:
    def __init__(self):
        self.recorder = None

    @property
    def active(self):
        return self.recorder is not None

    def start(self, path):
        if self.recorder is not None:
            self.stop()
        self.recorder = WavRecorder(path)
        print(f"WAV logging started: {self.recorder.path}", file=sys.stderr)
        return self.recorder

    def stop(self):
        if self.recorder is None:
            return None
        recorder = self.recorder
        self.recorder = None
        frames, peak = recorder.close()
        print(
            f"WAV logging stopped: {recorder.path} "
            f"({frames} frames, {frames / SAMPLE_RATE:.2f}s, peak={peak})",
            file=sys.stderr,
        )
        return recorder

    def toggle(self, auto_path_factory=next_output_wav_path):
        if self.recorder is not None:
            self.stop()
            return False
        path = auto_path_factory() if auto_path_factory else next_output_wav_path()
        self.start(path)
        return True

    def write(self, block: np.ndarray):
        if self.recorder is not None:
            self.recorder.write(block)

    def close(self):
        if self.recorder is not None:
            self.stop()


_console_cbreak_state = None


def _enable_posix_cbreak():
    """Put a POSIX terminal into noncanonical mode so bare W toggles logging."""
    global _console_cbreak_state
    if os.name == "nt" or _console_cbreak_state is not None:
        return
    try:
        if not sys.stdin.isatty():
            return
        import atexit
        import termios

        fd = sys.stdin.fileno()
        old = termios.tcgetattr(fd)
        new = termios.tcgetattr(fd)
        # cbreak/no-echo, preserving output post-processing.
        new[3] &= ~(termios.ICANON | termios.ECHO)
        termios.tcsetattr(fd, termios.TCSANOW, new)

        def restore():
            try:
                termios.tcsetattr(fd, termios.TCSANOW, old)
            except Exception:
                pass

        atexit.register(restore)
        _console_cbreak_state = old
    except Exception:
        pass


def poll_console_keys():
    """Return any pending console keys without blocking."""
    if os.name == "nt":
        try:
            import msvcrt

            keys = []
            while msvcrt.kbhit():
                keys.append(msvcrt.getwch())
            return keys
        except Exception:
            return []
    _enable_posix_cbreak()
    keys = []
    try:
        if not sys.stdin.isatty():
            return keys
        import select

        while True:
            ready, _, _ = select.select([sys.stdin], [], [], 0)
            if not ready:
                break
            ch = sys.stdin.read(1)
            if not ch:
                break
            keys.append(ch)
    except Exception:
        pass
    return keys


def parse_hex_bytes(text):
    """Parse compact or space-separated hex bytes, e.g. 'F07E7F0901F7'."""
    if not isinstance(text, str) or not text.strip():
        raise ValueError("empty hex byte string")
    parts = text.replace(",", " ").replace(":", " ").replace("-", " ").split()
    if len(parts) == 1 and len(parts[0]) > 2:
        token = parts[0][2:] if parts[0].lower().startswith("0x") else parts[0]
        if len(token) % 2:
            raise ValueError(f"odd-length hex string: {parts[0]!r}")
        try:
            return bytes.fromhex(token)
        except ValueError as exc:
            raise ValueError(f"invalid hex bytes: {parts[0]!r}") from exc
    out = bytearray()
    for part in parts:
        token = part[2:] if part.lower().startswith("0x") else part
        if len(token) != 2:
            raise ValueError(f"each hex byte must have two digits: {part!r}")
        try:
            out.append(int(token, 16))
        except ValueError as exc:
            raise ValueError(f"invalid hex byte: {part!r}") from exc
    return bytes(out)


def midi_message_to_dword(msg):
    if msg.is_meta:
        return None
    try:
        data = msg.bytes()
    except Exception:
        return None
    if not data or data[0] >= 0xF0 or len(data) > 3:
        return None
    d1 = data[1] if len(data) > 1 else 0
    d2 = data[2] if len(data) > 2 else 0
    return data[0] | (d1 << 8) | (d2 << 16)


def load_midi_events(path):
    """Read a Standard MIDI File into (frame, int|bytes) events at 22,050 Hz.

    Short channel messages are stored as int MIM_DATA dwords; SysEx messages
    are stored as complete F0..F7 bytes objects.
    """
    mid = mido.MidiFile(str(path))
    tpb = max(1, int(mid.ticks_per_beat or 480))
    tempo = 500000
    elapsed = 0.0
    events = []
    skipped = 0
    tracks = mid.tracks[0] if len(mid.tracks) == 1 else mido.merge_tracks(mid.tracks)
    for msg in tracks:
        if msg.time:
            elapsed += mido.tick2second(msg.time, tpb, tempo)
        if msg.type == "set_tempo":
            tempo = msg.tempo
            continue
        if msg.is_meta:
            continue
        if msg.type == "sysex":
            try:
                raw = bytes(msg.bytes())
            except Exception:
                skipped += 1
                continue
            events.append((int(round(elapsed * SAMPLE_RATE)), raw))
            continue
        dword = midi_message_to_dword(msg)
        if dword is None:
            skipped += 1
            continue
        events.append((int(round(elapsed * SAMPLE_RATE)), dword))
    events.sort(key=lambda item: item[0])
    return events, skipped, elapsed


def print_devices():
    backends = available_midi_backends()
    if not backends:
        print("MIDI inputs: no RtMidi backend available")
        err = rtmidi_import_error()
        if err:
            print(f"  python-rtmidi import failed: {err}")
        print("  Install with 'uv sync' or 'pip install python-rtmidi'")
    for backend in backends:
        label = midi_backend_display(backend)
        print(f"MIDI inputs ({label}, 0-based index):")
        try:
            midis = list_midi_inputs(backend)
        except Exception as exc:
            print(f"  unavailable: {exc}")
            print()
            continue
        if not midis:
            print("  (none)")
        for i, name in enumerate(midis):
            print(f"  {i}: {name}")
        print()
    print("Audio outputs (sounddevice stereo outputs, 0-based index):")
    try:
        outs = list_audio_outputs()
    except Exception as exc:
        print(f"  audio enumeration failed: {exc}")
        return
    if not outs:
        print("  (none)")
    for logical, _dev_id, name, rate, isdef in outs:
        marker = " *system default*" if isdef else ""
        print(f"  {logical}: {name}  ({rate:.0f} Hz){marker}")


def build_parser():
    epilog = """\
Examples:
  synth_cli.py
      Print this usage/help prompt (same as --help / --usage).

  synth_cli.py --run
      Run live MIDI with default devices. Press W to toggle WAV logging
      (auto-named ecwsynth_output_YYYYMMDD_N.wav in the current directory);
      press Ctrl+C to stop.

  synth_cli.py --list-devices
      Show MIDI input and stereo audio output device indices/names.

  synth_cli.py --midi 0 --audio 0
      Use explicit numeric MIDI and audio device indices (from --list-devices).

  synth_cli.py --midi-backend rtmidi --midi "loopMIDI Port"
      Select the RtMidi backend explicitly (all platforms use python-rtmidi).

  synth_cli.py --driver wdm --test-note --seconds 1.2 --no-audio --wav wdm.wav
      Use the WDM driver engine (CTAUD2K.SYS) instead of CTAUD9X.VXD.

  synth_cli.py --engine native --driver wdm --wav wdm.wav --test-note --no-audio
      Run the driver code natively in ecwsynth-worker.exe instead of Unicorn.

  synth_cli.py --driver decompiled --wav decompiled.wav --test-note --no-audio
      Use the explicit compiled CTAUD9X decompilation through the native worker.

  synth_cli.py --test-note --seconds 2 --note 60 --velocity 100 --hold 0.8
      Play a scheduled test note without MIDI input.

  synth_cli.py --wav session.wav --run
      Run live MIDI, play through speakers when available, and record
      continuously to session.wav until Ctrl+C.

  synth_cli.py --wav song.wav --midi-file song.mid
      Render a Standard MIDI File offline to a 22,050 Hz stereo WAV.

  synth_cli.py --wav capture.wav --no-audio --run
      Record live MIDI to a WAV without opening an audio output device.

  synth_cli.py --test-note --seconds 1.2 --samplerate 48000
      Play a test note with output resampled to 48,000 Hz.

  synth_cli.py --run --reverb 2 --chorus 1
      Enable the driver software reverb and chorus post-effects.

  synth_cli.py --run --sysex "F0 7E 7F 09 01 F7"
      Transmit a GM System On/reset SysEx at startup (translated to driver messages).
"""
    parser = argparse.ArgumentParser(
        prog="synth_cli.py",
        usage="python synth_cli.py [options]",
        description=(
            "Creative S/W Synth CLI host. Runs CTAUD9X.VXD or CTAUD2K.SYS in "
            "Unicorn, or the compiled CTAUD9X reconstruction and WDM driver "
            "natively via ecwsynth-worker.exe, loads DEFAULT.ECW through the "
            "driver's own loader, accepts MIDI input, and plays 22,050 Hz "
            "stereo output or writes a WAV file."
        ),
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=epilog,
    )
    driver = parser.add_argument_group("Driver / bank options")
    driver.add_argument(
        "--driver",
        default="decompiled",
        choices=("decompiled", "vxd", "wdm"),
        help=(
            "Synth driver/engine: decompiled (compiled CTAUD9X reconstruction, default; "
            "native worker only), vxd (CTAUD9X.VXD; explicit --vxd selects the mapped "
            "native loader), or wdm (CTAUD2K.SYS)"
        ),
    )
    driver.add_argument(
        "--engine",
        default="auto",
        choices=("auto", "unicorn", "native"),
        help=(
            "Execution backend: auto prefers native ecwsynth-worker.exe when built, "
            "otherwise falls back to Unicorn; unicorn forces emulation; native requires "
            "native/bin/ecwsynth-worker.exe (default: auto)"
        ),
    )
    driver.add_argument(
        "--vxd",
        default=None,
        metavar="PATH",
        help=(
            "Path to CTAUD9X.VXD. Supplying it with --driver vxd activates the "
            "mapped native VxD loader; Unicorn uses it for emulation. Ignored by "
            f"--driver decompiled and WDM (default for Unicorn: {DEFAULT_VXD})"
        ),
    )
    driver.add_argument(
        "--wdm",
        default=DEFAULT_WDM,
        metavar="PATH",
        help=f"Path to CTAUD2K.SYS when --driver wdm (default: {DEFAULT_WDM})",
    )
    driver.add_argument(
        "--ecw",
        default=DEFAULT_ECW,
        metavar="PATH",
        help=f"Path to ECW bank (default: {DEFAULT_ECW})",
    )

    audio = parser.add_argument_group("MIDI / audio options")
    audio.add_argument(
        "--midi-backend",
        default="auto",
        choices=("auto", "rtmidi"),
        metavar="BACKEND",
        help=(
            "MIDI input backend: python-rtmidi is the only backend (WinMM, CoreMIDI, "
            "ALSA/JACK); auto and rtmidi are equivalent (default: auto)"
        ),
    )
    audio.add_argument(
        "--midi",
        default=0,
        metavar="INDEX|NAME",
        help=(
            "MIDI input device index (0-based) or name substring within the selected backend "
            "(default: 0; use --list-devices)"
        ),
    )
    audio.add_argument(
        "--sysex",
        action="append",
        default=[],
        metavar="HEX",
        help=(
            "Transmit a SysEx message at startup (hex bytes including F0..F7; repeatable). "
            "GM System On/Off (F0 7E 7F 09 01 F7) is translated to driver messages."
        ),
    )
    audio.add_argument(
        "--audio",
        default=0,
        metavar="INDEX|NAME",
        help="Audio output device index (0-based) or name substring (default: 0; use --list-devices)",
    )
    audio.add_argument(
        "--samplerate",
        type=int,
        default=None,
        metavar="HZ",
        help="Output sample rate; 22,050 is native, other rates use linear resampling (default: 22050 if supported, else fallback)",
    )
    audio.add_argument(
        "--prebuffer-ms",
        type=int,
        default=100,
        metavar="MS",
        help=(
            "Desired output queue latency in milliseconds; a larger buffer absorbs "
            "startup/scheduler hiccups before playback begins (default: 100)"
        ),
    )
    audio.add_argument(
        "--wav",
        default=None,
        metavar="PATH",
        help="Record to WAV while running (also plays audio if available; live run continues until Ctrl+C unless --seconds). With --midi-file, renders offline.",
    )
    audio.add_argument(
        "--no-audio",
        action="store_true",
        help="Do not open an audio output device (useful with --wav for live capture/offline work)",
    )

    render = parser.add_argument_group("Render / test options")
    render.add_argument(
        "--midi-file",
        default=None,
        metavar="PATH",
        help="Render a Standard MIDI File offline (requires --wav; live --midi input is not used)",
    )
    render.add_argument(
        "--tail",
        type=float,
        default=1.5,
        metavar="SECONDS",
        help="Seconds to render after the last MIDI-file event in offline mode (default: 1.5)",
    )
    render.add_argument(
        "--run",
        action="store_true",
        help="Run using automatic/default MIDI and audio selection (no-argument invocation prints usage instead)",
    )
    render.add_argument(
        "--seconds",
        type=float,
        default=0.0,
        metavar="SECONDS",
        help="Run duration in seconds (0 = run until Ctrl+C; --test-note defaults to 2 seconds; MIDI-file mode defaults to file length + --tail)",
    )
    render.add_argument(
        "--test-note",
        action="store_true",
        help="Play a scheduled test note instead of requiring MIDI input",
    )
    render.add_argument(
        "--note",
        type=int,
        default=60,
        metavar="N",
        help="Test note number, 0-127 (default: 60)",
    )
    render.add_argument(
        "--velocity",
        type=int,
        default=100,
        metavar="V",
        help="Test note velocity, 0-127 (default: 100)",
    )
    render.add_argument(
        "--hold",
        type=float,
        default=0.8,
        metavar="SECONDS",
        help="Test note hold time before note-off in seconds (default: 0.8)",
    )

    effects = parser.add_argument_group("Software synth effects options")
    effects.add_argument(
        "--reverb",
        type=int,
        default=1,
        choices=(0, 1, 2, 3),
        metavar="0-3",
        help="Driver software reverb level: 0=off, 1..3 increasing wet level (default: 1)",
    )
    effects.add_argument(
        "--chorus",
        type=int,
        default=1,
        choices=(0, 1, 2, 3),
        metavar="0-3",
        help="Driver software chorus level: 0=off, 1=low, 2=full, 3=low (same as 1) (default: 1)",
    )
    effects.add_argument(
        "--spatial",
        type=int,
        default=0,
        choices=(0, 1, 2, 3),
        metavar="0-3",
        help="Driver stereo/spatializer mode: 0=off, 1/2=mode, 3=bypass (default: 0)",
    )

    info = parser.add_argument_group("Information options")
    info.add_argument(
        "--list-devices",
        action="store_true",
        help="List currently available MIDI inputs and stereo audio outputs with 0-based indices, then exit",
    )
    info.add_argument(
        "--usage",
        action="help",
        help="Print this usage/help message listing all supported arguments and exit",
    )
    return parser


def main(argv=None):
    ap = build_parser()
    raw_argv = list(sys.argv[1:] if argv is None else argv)
    if not raw_argv:
        ap.print_help()
        return 0
    if any(a in ("-?", "/?") for a in raw_argv):
        raw_argv = ["--help"]
    args = ap.parse_args(raw_argv)

    if args.list_devices:
        print_devices()
        return 0

    if args.midi_file:
        if not args.wav:
            ap.error("--midi-file requires --wav PATH")
        if args.test_note:
            ap.error("--midi-file cannot be combined with --test-note")
    if args.no_audio and not args.wav and not args.midi_file:
        ap.error("--no-audio requires --wav or --midi-file")
    if not 0 <= args.prebuffer_ms <= 2000:
        ap.error("--prebuffer-ms must be 0..2000")

    ecw = args.ecw

    seconds = args.seconds
    if seconds <= 0 and args.test_note:
        seconds = 2.0

    midi_input = None
    midi_name = None
    midi_backend = None
    synth = None
    try:
        if not args.test_note and not args.midi_file:
            try:
                midi_backend = resolve_midi_backend(args.midi_backend)
                midi_idx, midi_name = select_midi_input(args.midi, backend=midi_backend)
                midi_input = open_midi_input(midi_backend, midi_idx)
            except Exception as exc:
                print(f"MIDI input error: {exc}", file=sys.stderr)
                print("Run with --help for all supported arguments.", file=sys.stderr)
                return 2
        native_available = native_worker_available()
        engine = args.engine
        worker_mode = None
        explicit_vxd = args.vxd is not None
        if args.driver == "decompiled":
            if engine == "unicorn":
                print(
                    "The decompiled driver is the compiled native reconstruction; "
                    "use --engine auto or --engine native.",
                    file=sys.stderr,
                )
                return 2
            if not native_available:
                print(
                    "Decompiled driver requested but ecwsynth-worker.exe was not found. "
                    "Build native/ (see README) or set ECWSYNTH_NATIVE_WORKER.",
                    file=sys.stderr,
                )
                return 2
            engine = "native"
            worker_mode = "decompiled"
        elif args.driver == "wdm":
            if engine == "auto":
                engine = "native" if native_available else "unicorn"
            elif engine == "native" and not native_available:
                print(
                    "Native engine requested but ecwsynth-worker.exe was not found. "
                    "Build native/ (see README) or set ECWSYNTH_NATIVE_WORKER.",
                    file=sys.stderr,
                )
                return 2
            if engine == "native":
                worker_mode = "native"
        else:
            if engine == "auto":
                engine = "native" if native_available else "unicorn"
            elif engine == "native" and not native_available:
                print(
                    "Native engine requested but ecwsynth-worker.exe was not found. "
                    "Build native/ (see README) or set ECWSYNTH_NATIVE_WORKER.",
                    file=sys.stderr,
                )
                return 2
            if engine == "native":
                worker_mode = "native" if explicit_vxd else "decompiled"

        if args.driver == "wdm":
            driver_label = os.path.basename(args.wdm) or "CTAUD2K.SYS"
            synth_cls = NativeCreativeWdmSynth if engine == "native" else CreativeWdmSynth
            driver_path = args.wdm
        elif args.driver == "decompiled":
            driver_label = "compiled CTAUD9X synth (decompiled)"
            synth_cls = NativeCreativeSynth
            # --vxd and --wdm are deliberately ignored for the decompiled engine.
            driver_path = None
        else:
            if engine == "native" and explicit_vxd:
                driver_label = os.path.basename(args.vxd) or "CTAUD9X.VXD"
            elif engine == "native":
                driver_label = "compiled CTAUD9X synth"
            else:
                driver_label = os.path.basename(args.vxd) if args.vxd else "CTAUD9X.VXD"
            synth_cls = NativeCreativeSynth if engine == "native" else CreativeSynth
            driver_path = args.vxd
        print(f"Loading {driver_label} ({engine}) and ECW bank...", file=sys.stderr)
        t0 = time.monotonic()
        try:
            if engine == "native":
                synth = synth_cls(driver_path, ecw, engine_mode=worker_mode)
            else:
                synth = synth_cls(driver_path, ecw)
        except Exception as exc:
            print(f"Synth load error: {exc}", file=sys.stderr)
            print("Run with --help for all supported arguments.", file=sys.stderr)
            return 2
        print(f"Synth ready in {time.monotonic() - t0:.2f}s (22,050 Hz stereo int16)", file=sys.stderr)
        synth.set_effects(
            reverb=args.reverb,
            chorus=args.chorus,
            spatial=args.spatial,
        )
        if args.reverb or args.chorus or args.spatial:
            fx = synth.get_effects()
            print(
                f"Software effects: reverb={fx['reverb']} chorus={fx['chorus']} spatial={fx['spatial']}",
                file=sys.stderr,
            )

        for sysex_hex in args.sysex:
            try:
                sysex = parse_hex_bytes(sysex_hex)
                handled = synth.send_sysex(sysex)
            except Exception as exc:
                print(f"SysEx error: {exc}", file=sys.stderr)
                return 2
            if not handled:
                print(
                    f"Note: SysEx {sysex.hex(' ')} not supported by the driver synth; "
                    "GM System On/Off reset is translated.",
                    file=sys.stderr,
                )

        if args.midi_file:
            return run_midi_file(args, synth, seconds)

        dev = None
        out_rate = None
        dev_name = None
        resampler = None
        if not args.no_audio:
            import sounddevice as sd
            try:
                dev, dev_name = select_audio_output(args.audio)
                out_rate = choose_output_rate(sd, dev, args.samplerate)
                resampler = LinearResampler(SAMPLE_RATE, out_rate) if out_rate != SAMPLE_RATE else None
            except Exception as exc:
                if args.wav:
                    print(
                        f"Audio output unavailable ({exc}); continuing with WAV only.",
                        file=sys.stderr,
                    )
                    dev = None
                    out_rate = None
                    resampler = None
                else:
                    print(f"Audio output error: {exc}", file=sys.stderr)
                    print("Run with --help for all supported arguments.", file=sys.stderr)
                    return 2
        if midi_input:
            midi_input.open()
            midi_input.start()
            backend_label = (
                getattr(midi_input, "backend_name", None)
                or midi_backend_display(midi_backend)
            )
            print(f"MIDI input ({backend_label}): {midi_name}", file=sys.stderr)
        if dev is not None:
            print(f"Audio output: {dev_name} @ {out_rate} Hz", file=sys.stderr)
        elif args.wav:
            print("Audio output: disabled/unavailable (WAV only)", file=sys.stderr)
        if args.test_note:
            print(f"Playing test note {args.note} for {seconds:.2f}s...", file=sys.stderr)
        else:
            print(
                "Ready. Playing MIDI input; press W to toggle WAV logging, Ctrl+C to stop.",
                file=sys.stderr,
            )
        return run_realtime(
            args,
            synth,
            midi_input,
            dev,
            out_rate,
            resampler,
            seconds,
            initial_wav_path=args.wav,
        )
    finally:
        if midi_input:
            midi_input.stop()
        if synth is not None:
            close = getattr(synth, "close", None)
            if close is not None:
                close()


def send_test_note_on(synth, args):
    msg = 0x90 | ((args.note & 0x7F) << 8) | ((args.velocity & 0x7F) << 16)
    synth.send_midi(msg)


def send_test_note_off(synth, args):
    msg = 0x80 | ((args.note & 0x7F) << 8) | 0
    synth.send_midi(msg)


def run_midi_file(args, synth, seconds: float):
    try:
        events, skipped, timeline = load_midi_events(args.midi_file)
    except Exception as exc:
        print(f"MIDI file error: {exc}", file=sys.stderr)
        return 2

    if seconds and seconds > 0:
        total_frames = int(round(seconds * SAMPLE_RATE))
    else:
        tail_frames = max(0, int(round(max(0.0, args.tail) * SAMPLE_RATE)))
        last_event_frame = events[-1][0] if events else 0
        timeline_frames = int(round(timeline * SAMPLE_RATE))
        total_frames = max(last_event_frame, timeline_frames) + tail_frames
    if total_frames <= 0:
        total_frames = 1

    recorder = WavRecorder(args.wav)
    event_index = 0
    sent_events = 0
    unhandled_sysex = 0
    position = 0
    try:
        while position < total_frames:
            block_end = position + 256
            while event_index < len(events) and events[event_index][0] < block_end:
                if not synth.send_midi_event(events[event_index][1]):
                    unhandled_sysex += 1
                event_index += 1
                sent_events += 1
            raw = synth.render_block()
            block = np.frombuffer(raw, dtype="<i2").reshape(-1, 2)
            remaining = total_frames - position
            if remaining < 256:
                block = block[:remaining]
            recorder.write(block)
            position += 256
    finally:
        frames, peak = recorder.close()

    if skipped:
        print(
            f"Note: skipped {skipped} unsupported MIDI message(s).",
            file=sys.stderr,
        )
    if unhandled_sysex:
        print(
            f"Note: {unhandled_sysex} SysEx message(s) not supported by the driver synth; "
            "GM System On/Off reset is translated.",
            file=sys.stderr,
        )
    print(
        f"Wrote {recorder.path} ({frames} frames, {frames / SAMPLE_RATE:.2f}s, "
        f"peak={peak}, midi events={sent_events}/{len(events)})",
        file=sys.stderr,
    )
    return 0


def run_realtime(
    args,
    synth,
    midi_input,
    device,
    out_rate,
    resampler,
    seconds: float,
    initial_wav_path=None,
    key_source=None,
):
    frames_target = int(round(seconds * SAMPLE_RATE)) if seconds and seconds > 0 else None
    hold_blocks = int(round(args.hold * SAMPLE_RATE / 256))
    pacingTime = pacing_clock
    note_off_sent = False
    live_midi = midi_input is not None and not args.test_note
    key_source = key_source or poll_console_keys
    wav_logger = WavLogController()
    if initial_wav_path is not None:
        wav_logger.start(initial_wav_path)

    stream = None
    if device is not None:
        import sounddevice as sd

        try:
            prebufferSeconds = args.prebuffer_ms / 1000.0
            stream = sd.OutputStream(
                device=device,
                samplerate=out_rate,
                channels=2,
                dtype="int16",
                blocksize=0,
                latency=prebufferSeconds if prebufferSeconds > 0 else "low",
            )
            stream.start()
        except Exception as exc:
            if initial_wav_path is not None or args.wav:
                print(
                    f"Audio output unavailable ({exc}); continuing without audio output.",
                    file=sys.stderr,
                )
                stream = None
            else:
                print(f"Audio output error: {exc}", file=sys.stderr)
                wav_logger.close()
                return 2

    start = pacingTime()
    i = 0
    sysex_warned = False
    try:
        while True:
            if frames_target is not None and i * 256 >= frames_target:
                break
            try:
                keys = key_source() or ()
                for ch in keys:
                    if ch == "\x03":
                        raise KeyboardInterrupt
                    if ch in ("w", "W"):
                        wav_logger.toggle()
            except KeyboardInterrupt:
                raise
            except Exception:
                pass
            if args.test_note:
                if i == 0:
                    send_test_note_on(synth, args)
                if not note_off_sent and i >= hold_blocks:
                    send_test_note_off(synth, args)
                    note_off_sent = True
            elif midi_input:
                for msg in midi_input.drain():
                    if not synth.send_midi_event(msg) and not sysex_warned:
                        print(
                            "Note: SysEx message not supported by the driver synth; "
                            "GM System On/Off reset is translated.",
                            file=sys.stderr,
                        )
                        sysex_warned = True
            raw = synth.render_block()
            block = np.frombuffer(raw, dtype="<i2").reshape(-1, 2)
            if frames_target is not None:
                remaining = frames_target - i * 256
                if remaining <= 0:
                    break
                if remaining < 256:
                    block = block[:remaining]
            wav_logger.write(block)
            out_block = block
            if resampler is not None and stream is not None:
                out_block = resampler.process(block.astype(np.float32))
            if stream is not None:
                try:
                    stream.write(out_block)
                except Exception as exc:
                    # Output underflow/overflow or a transient device error:
                    # flush the stream and retry this block once.
                    print(
                        f"Audio output glitch ({exc}); restarting stream.",
                        file=sys.stderr,
                    )
                    try:
                        stream.abort()
                        stream.start()
                        stream.write(out_block)
                    except Exception as restart_exc:
                        print(
                            f"Audio output error: {restart_exc}",
                            file=sys.stderr,
                        )
                        return 2
            if stream is not None or live_midi:
                now = pacingTime()
                target = start + (i + 1) * 256 / SAMPLE_RATE
                if now - target > 2 * 256 / SAMPLE_RATE:
                    # Fell behind schedule (stall or device hiccup). Do not
                    # dump catch-up blocks into the output queue; that raises
                    # latency permanently. Flush and re-anchor pacing to now.
                    if stream is not None:
                        try:
                            stream.abort()
                            stream.start()
                        except Exception:
                            pass
                    start += now - target
                else:
                    delay = target - now
                    if delay > 0:
                        time.sleep(delay)
            i += 1
    except KeyboardInterrupt:
        print("\nStopped.", file=sys.stderr)
    finally:
        if stream is not None:
            try:
                stream.stop()
            except Exception:
                pass
            try:
                stream.close()
            except Exception:
                pass
        wav_logger.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
