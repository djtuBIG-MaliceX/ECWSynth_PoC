#!/usr/bin/env python3
"""Command-line Creative S/W Synth host.

Runs the original Creative AudioPCI VxD software synthesizer (ECW engine) in
Unicorn, accepts MIDI from a Windows MIDI input port, and plays the rendered
22.05 kHz stereo output through the default Windows audio device.
"""

from __future__ import annotations

import argparse
import sys
import time
import wave
from pathlib import Path


def _ensure_local_venv():
    """Re-exec with the bundled venv if the current interpreter lacks deps."""
    import importlib.util
    import os

    required = ("numpy", "sounddevice", "unicorn", "capstone")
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
    venv_py = os.path.join(here, ".venv", "Scripts", "python.exe")
    if not os.path.exists(venv_py):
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

import numpy as np

from synth_engine import (
    CreativeSynth,
    SAMPLE_RATE,
    CHANNELS,
    DEFAULT_VXD,
    DEFAULT_ECW,
)
from winmidi import WinMidiInput, list_midi_inputs, select_midi_input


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


def print_devices():
    print("MIDI inputs (WinMM, 0-based index):")
    midis = list_midi_inputs()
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
      Run with automatic MIDI input selection (prefers loopMIDI) and
      the system default audio output.

  synth_cli.py --list-devices
      Show MIDI input and audio output device numbers/names.

  synth_cli.py --midi 0 --audio 0
      Use explicit numeric MIDI and audio device indices (from --list-devices).

  synth_cli.py --test-note --seconds 2 --note 60 --velocity 100 --hold 0.8
      Play a scheduled test note without MIDI input.

  synth_cli.py --wav test_note.wav --test-note --seconds 2 --note 60
      Render a test note to a 22,050 Hz stereo WAV file offline.

  synth_cli.py --wav midi_capture.wav --seconds 10 --midi "loopMIDI Port"
      Capture live MIDI input to a WAV in real time.

  synth_cli.py --test-note --seconds 1.2 --samplerate 48000
      Play a test note with output resampled to 48,000 Hz.
"""
    parser = argparse.ArgumentParser(
        prog="synth_cli.py",
        usage="python synth_cli.py [options]",
        description=(
            "Creative S/W Synth CLI host. Runs CTAUD9X.VXD in Unicorn, loads "
            "DEFAULT.ECW through the driver's own loader, accepts MIDI input, "
            "and plays 22,050 Hz stereo output or writes a WAV file."
        ),
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=epilog,
    )
    driver = parser.add_argument_group("Driver / bank options")
    driver.add_argument(
        "--vxd",
        default=DEFAULT_VXD,
        metavar="PATH",
        help=f"Path to CTAUD9X.VXD (default: {DEFAULT_VXD})",
    )
    driver.add_argument(
        "--ecw",
        default=DEFAULT_ECW,
        metavar="PATH",
        help=f"Path to ECW bank (default: {DEFAULT_ECW})",
    )

    audio = parser.add_argument_group("MIDI / audio options")
    audio.add_argument(
        "--midi",
        default=0,
        metavar="INDEX|NAME",
        help="MIDI input device index (0-based) or name substring (default: 0; use --list-devices)",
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
        "--wav",
        default=None,
        metavar="PATH",
        help="Render to a WAV file instead of playing through an audio output device",
    )

    render = parser.add_argument_group("Render / test options")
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
        help="Run duration in seconds (0 = run forever in realtime mode; WAV/test-note mode defaults to 2 seconds)",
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

    ecw = args.ecw

    seconds = args.seconds
    if seconds <= 0 and (args.wav or args.test_note):
        seconds = 2.0

    midi_input = None
    midi_name = None
    try:
        if not args.test_note:
            try:
                midi_idx, midi_name = select_midi_input(args.midi)
                midi_input = WinMidiInput(midi_idx)
            except Exception as exc:
                print(f"MIDI input error: {exc}", file=sys.stderr)
                print("Run with --help for all supported arguments.", file=sys.stderr)
                return 2
        print(f"Loading CTAUD9X.VXD and ECW bank...", file=sys.stderr)
        t0 = time.monotonic()
        synth = CreativeSynth(args.vxd, ecw)
        print(f"Synth ready in {time.monotonic() - t0:.2f}s (22,050 Hz stereo int16)", file=sys.stderr)

        if args.wav:
            if midi_input:
                midi_input.open(); midi_input.start()
            return run_wav(args, synth, midi_input, seconds)
        else:
            import sounddevice as sd
            try:
                dev, dev_name = select_audio_output(args.audio)
                out_rate = choose_output_rate(sd, dev, args.samplerate)
            except Exception as exc:
                print(f"Audio output error: {exc}", file=sys.stderr)
                print("Run with --help for all supported arguments.", file=sys.stderr)
                return 2
            resampler = LinearResampler(SAMPLE_RATE, out_rate) if out_rate != SAMPLE_RATE else None
            if midi_input:
                midi_input.open(); midi_input.start()
                print(f"MIDI input: {midi_name}", file=sys.stderr)
            print(f"Audio output: {dev_name} @ {out_rate} Hz", file=sys.stderr)
            if args.test_note:
                print(f"Playing test note {args.note} for {seconds:.2f}s...", file=sys.stderr)
            else:
                print("Ready. Playing MIDI input; press Ctrl+C to stop.", file=sys.stderr)
            return run_realtime(args, synth, midi_input, dev, out_rate, resampler, seconds)
    finally:
        if midi_input:
            midi_input.stop()


def send_test_note_on(synth, args):
    msg = 0x90 | ((args.note & 0x7F) << 8) | ((args.velocity & 0x7F) << 16)
    synth.send_midi(msg)


def send_test_note_off(synth, args):
    msg = 0x80 | ((args.note & 0x7F) << 8) | 0
    synth.send_midi(msg)


def run_wav(args, synth, midi_input, seconds: float):
    frames_target = int(round(seconds * SAMPLE_RATE))
    path = Path(args.wav)
    if path.parent and not path.parent.exists():
        path.parent.mkdir(parents=True, exist_ok=True)
    blocks = (frames_target + 255) // 256
    frames = []
    note_off_sent = False
    hold_blocks = int(round(args.hold * SAMPLE_RATE / 256))
    live_midi = midi_input is not None and not args.test_note
    start = time.monotonic()
    for i in range(blocks):
        if args.test_note:
            if i == 0:
                send_test_note_on(synth, args)
            if not note_off_sent and i >= hold_blocks:
                send_test_note_off(synth, args)
                note_off_sent = True
        elif midi_input:
            for msg in midi_input.drain():
                synth.send_midi(msg)
        raw = synth.render_block()
        frames.append(np.frombuffer(raw, dtype="<i2").reshape(-1, 2))
        if live_midi:
            # Live MIDI capture must run in real time so incoming notes land
            # in the recording window.
            target = start + (i + 1) * 256 / SAMPLE_RATE
            delay = target - time.monotonic()
            if delay > 0:
                time.sleep(delay)
    data = np.concatenate(frames, axis=0)[:frames_target]
    with wave.open(str(path), "wb") as w:
        w.setnchannels(CHANNELS)
        w.setsampwidth(2)
        w.setframerate(SAMPLE_RATE)
        w.writeframes(data.astype("<i2").tobytes())
    peak = int(np.max(np.abs(data))) if len(data) else 0
    print(f"Wrote {path} ({len(data)} frames, {seconds:.2f}s, peak={peak})", file=sys.stderr)
    return 0


def run_realtime(args, synth, midi_input, device, out_rate, resampler, seconds: float):
    import sounddevice as sd

    blocks = (int(round(seconds * SAMPLE_RATE)) + 255) // 256 if seconds and seconds > 0 else None
    hold_blocks = int(round(args.hold * SAMPLE_RATE / 256))
    note_off_sent = False
    t_start = time.monotonic()
    try:
        with sd.OutputStream(
            device=device,
            samplerate=out_rate,
            channels=2,
            dtype="int16",
            blocksize=0,
            latency="low",
        ) as stream:
            i = 0
            while True:
                if blocks is not None and i >= blocks:
                    break
                if args.test_note:
                    if i == 0:
                        send_test_note_on(synth, args)
                    if not note_off_sent and i >= hold_blocks:
                        send_test_note_off(synth, args)
                        note_off_sent = True
                elif midi_input:
                    for msg in midi_input.drain():
                        synth.send_midi(msg)
                raw = synth.render_block()
                block = np.frombuffer(raw, dtype="<i2").reshape(-1, 2)
                if resampler is not None:
                    block = resampler.process(block.astype(np.float32))
                stream.write(block)
                i += 1
    except KeyboardInterrupt:
        print("\nStopped.", file=sys.stderr)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
