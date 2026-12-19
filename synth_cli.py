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

import numpy as np

from synth_engine import CreativeSynth, SAMPLE_RATE, CHANNELS
from winmidi import WinMidiInput, list_midi_inputs, select_midi_input

DEFAULT_VXD = r"D:\Downloads\ensoniq audiopci\DRIVERS\VXD\98SE_ME\CTAUD9X.VXD"
DEFAULT_ECW = r"D:\Downloads\ensoniq audiopci\DRIVERS\VXD\98SE_ME\DEFAULT.ECW"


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
    for i, dev in enumerate(devices):
        if dev.get("max_output_channels", 0) >= 2:
            out.append((i, dev["name"], dev.get("default_samplerate", 0), i == default_out))
    return out


def select_audio_output(spec: str | None):
    import sounddevice as sd
    outputs = list_audio_outputs()
    if spec is None:
        try:
            d = sd.default.device
            if isinstance(d, (tuple, list)) and len(d) > 1 and d[1] is not None and d[1] >= 0:
                idx = int(d[1])
                for i, name, _rate, _isdef in outputs:
                    if i == idx:
                        return i, name
        except Exception:
            pass
        return None, "system default output"
    s = spec.strip()
    if s.isdigit():
        idx = int(s)
        for i, name, _rate, _isdef in outputs:
            if i == idx:
                return i, name
        raise ValueError(f"Audio output index {idx} not found or has <2 output channels")
    for i, name, _rate, _isdef in outputs:
        if s.lower() in name.lower():
            return i, name
    raise ValueError(f"No 2-channel audio output matches {spec!r}")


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
    print("MIDI inputs (WinMM):")
    midis = list_midi_inputs()
    if not midis:
        print("  (none)")
    for i, name in enumerate(midis):
        print(f"  {i}: {name}")
    print()
    print("Audio outputs (sounddevice):")
    try:
        outs = list_audio_outputs()
    except Exception as exc:
        print(f"  audio enumeration failed: {exc}")
        return
    for i, name, rate, isdef in outs:
        marker = " *default*" if isdef else ""
        print(f"  {i}: {name}  ({rate:.0f} Hz){marker}")


def main(argv=None):
    ap = argparse.ArgumentParser(description="Creative S/W Synth CLI (runs CTAUD9X.VXD in Unicorn)")
    ap.add_argument("--vxd", default=DEFAULT_VXD, help="Path to CTAUD9X.VXD")
    ap.add_argument("--ecw", default=None, help="Path to ECW bank (default: DEFAULT.ECW beside the VxD)")
    ap.add_argument("--midi", default=None, help="MIDI input device index or name substring (default: loopMIDI, else first)")
    ap.add_argument("--audio", default=None, help="Audio output device index or name substring (default: system default)")
    ap.add_argument("--samplerate", type=int, default=None, help="Output sample rate (default: 22050 if supported, else resampled fallback)")
    ap.add_argument("--wav", default=None, metavar="PATH", help="Render to a WAV file instead of playing through an audio device")
    ap.add_argument("--seconds", type=float, default=0.0, help="Run duration in seconds (0 = forever in realtime mode; default 2 for --wav/--test-note)")
    ap.add_argument("--test-note", action="store_true", help="Play a scheduled test note instead of requiring MIDI input")
    ap.add_argument("--note", type=int, default=60, help="Test note number (default 60)")
    ap.add_argument("--velocity", type=int, default=100, help="Test note velocity (default 100)")
    ap.add_argument("--hold", type=float, default=0.8, help="Test note hold time in seconds (default 0.8)")
    ap.add_argument("--list-devices", action="store_true", help="List MIDI inputs and audio outputs")
    args = ap.parse_args(argv)

    if args.list_devices:
        print_devices()
        return 0

    ecw = args.ecw or DEFAULT_ECW
    if not Path(ecw).exists():
        alt = Path(args.vxd).with_name("DEFAULT.ECW")
        if alt.exists():
            ecw = str(alt)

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
                return 2
        else:
            if args.wav:
                pass
            else:
                pass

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
            dev, dev_name = select_audio_output(args.audio)
            out_rate = choose_output_rate(sd, dev, args.samplerate)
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
