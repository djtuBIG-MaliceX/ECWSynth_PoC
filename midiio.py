"""Portable RtMidi input backend for the ECW softsynth CLI.

RtMidi provides live MIDI input through the platform's native stack:
WinMM on Windows, CoreMIDI on macOS, and ALSA/JACK on Linux. ``drain()``
returns short messages as int MIM_DATA dwords and SysEx messages as raw
``bytes`` objects.
"""

from __future__ import annotations

import collections
import contextlib
import os


try:
    import rtmidi as _rtmidi

    _rtmidi_import_error = None
except Exception as exc:  # pragma: no cover - depends on environment
    _rtmidi = None
    _rtmidi_import_error = f"{type(exc).__name__}: {exc}"


MIDI_BACKENDS = ("rtmidi",)


def rtmidi_import_error() -> str | None:
    """Return why python-rtmidi failed to import, if it did."""
    return _rtmidi_import_error


def backend_available(backend: str) -> bool:
    if backend == "rtmidi":
        return _rtmidi is not None
    if backend == "winmm":
        return False
    raise ValueError(f"Unknown MIDI backend {backend!r}")


def available_midi_backends() -> tuple[str, ...]:
    return tuple(b for b in MIDI_BACKENDS if backend_available(b))


@contextlib.contextmanager
def _quiet_native_stderr():
    """Temporarily silence C-level stderr warnings from backend probes."""
    try:
        saved = os.dup(2)
        null = os.open(os.devnull, os.O_WRONLY)
    except OSError:
        yield
        return

    os.dup2(null, 2)
    error = None
    traceback = None
    try:
        yield
    except BaseException as exc:  # keep original backend error across fd restore
        error = exc
        traceback = exc.__traceback__
    finally:
        os.dup2(saved, 2)
        os.close(null)
        os.close(saved)

    if error is not None:
        raise error.with_traceback(traceback)


def _require_rtmidi():
    if _rtmidi is None:
        detail = (
            f" ({_rtmidi_import_error})" if _rtmidi_import_error else ""
        )
        raise RuntimeError(
            "python-rtmidi is not installed or failed to import"
            f"{detail}; install it with 'uv sync' or 'pip install python-rtmidi'"
        )
    return _rtmidi


def _api_label(api) -> str:
    try:
        return str(_rtmidi.get_api_name(api))
    except Exception:
        return "RtMidi"


def _rtmidi_new_instance(api):
    # RtMidi/ALSA writes its own C-level warnings to stderr while probing.
    # Silence them at fd 2 so a working JACK/ALSA fallback does not spam the console.
    with _quiet_native_stderr():
        if api is None or api == _rtmidi.API_UNSPECIFIED:
            return _rtmidi.MidiIn(name="ECW S/W Synth")
        return _rtmidi.MidiIn(rtapi=api, name="ECW S/W Synth")


def _rtmidi_inputs() -> tuple[object, int, list[str]]:
    """Open an RtMidi client on the first compiled API that exposes input ports."""
    rtmidi = _require_rtmidi()
    errors: list[str] = []
    candidates: list[object | None] = []
    try:
        candidates.extend(rtmidi.get_compiled_api())
    except Exception as exc:
        errors.append(f"get_compiled_api failed: {exc}")
    if not candidates:
        candidates.append(None)

    for api in candidates:
        midi = None
        try:
            midi = _rtmidi_new_instance(api)
            current = int(midi.get_current_api())
            names = [midi.get_port_name(i) for i in range(midi.get_port_count())]
        except Exception as exc:
            errors.append(f"{_api_label(api)}: {exc}")
            if midi is not None:
                try:
                    midi.delete()
                except Exception:
                    pass
            continue
        if names:
            return midi, current, names
        errors.append(f"{_api_label(api)}: no input ports")
        try:
            midi.delete()
        except Exception:
            pass

    raise RuntimeError(
        "No RtMidi MIDI input ports found"
        + (": " + "; ".join(errors) if errors else "")
    )


def _rtmidi_probe() -> tuple[list[str], int]:
    midi, api, names = _rtmidi_inputs()
    try:
        midi.delete()
    except Exception:
        pass
    return names, api


def list_midi_inputs(backend: str = "auto") -> list[str]:
    """List RtMidi input port names."""
    if backend not in ("auto", "rtmidi"):
        raise ValueError(f"Unknown MIDI backend {backend!r}; only 'rtmidi' is supported")
    names, _api = _rtmidi_probe()
    return names


def default_midi_backend(raise_if_none: bool = False) -> str | None:
    """Return the RtMidi backend when python-rtmidi is importable."""
    if _rtmidi is not None:
        return "rtmidi"
    if raise_if_none:
        _require_rtmidi()
    return None


def resolve_midi_backend(spec: str | None = "auto") -> str:
    """Resolve user CLI selection to the available RtMidi backend."""
    if spec is None or str(spec).strip().lower() in ("", "auto"):
        backend = default_midi_backend(raise_if_none=True)
        if backend is None:
            raise RuntimeError("No MIDI input backend available")
        return backend

    s = str(spec).strip().lower()
    if s == "winmm":
        raise ValueError(
            "MIDI backend 'winmm' was removed; live MIDI now uses python-rtmidi "
            "on all platforms (use --midi-backend rtmidi or auto)"
        )
    if s not in MIDI_BACKENDS:
        raise ValueError(
            f"Unknown MIDI backend {spec!r}; use one of {', '.join(MIDI_BACKENDS)}"
        )
    if not backend_available(s):
        detail = (
            f" ({_rtmidi_import_error})" if _rtmidi_import_error else ""
        )
        raise ValueError(
            "MIDI backend 'rtmidi' unavailable: python-rtmidi is not installed "
            f"or failed to import{detail}"
        )
    return s


def midi_backend_display(backend: str) -> str:
    if backend != "rtmidi":
        return backend.upper()
    try:
        _names, api = _rtmidi_probe()
        return str(_rtmidi.get_api_name(api))
    except Exception:
        return "RtMidi"


class RtMidiInput:
    """Poll-based RtMidi input. Avoids callbacks so drain order stays deterministic."""

    def __init__(self, device_index: int):
        self.device_index = device_index
        self.messages: collections.deque[int] = collections.deque()
        self._midi = None
        self._api: int | None = None

    @property
    def backend_name(self) -> str:
        return _api_label(self._api) if self._api is not None else "RtMidi"

    def open(self):
        self._midi, self._api, _names = _rtmidi_inputs()
        try:
            with _quiet_native_stderr():
                self._midi.open_port(self.device_index)
        except Exception as exc:
            try:
                self._midi.delete()
            except Exception:
                pass
            self._midi = None
            raise OSError(
                f"rtmidi open_port failed for device {self.device_index} "
                f"({self.backend_name}): {exc}"
            ) from exc
        self._midi.ignore_types(sysex=False, timing=True, active_sense=True)

    def start(self):
        if self._midi is None:
            raise RuntimeError("RtMidi input is not open")

    def stop(self):
        if self._midi is None:
            return
        try:
            self._midi.close_port()
        finally:
            self._midi.delete()
            self._midi = None

    def drain(self):
        out = []
        if self._midi is None:
            return out
        while True:
            result = self._midi.get_message()
            if result is None:
                break
            event, _delta = result
            data = [int(b) & 0xFF for b in event]
            if not data:
                continue
            if data[0] == 0xF0 or len(data) > 3:
                out.append(bytes(data))
                continue
            if len(data) < 2:
                continue
            d1 = data[1] & 0x7F
            d2 = data[2] & 0x7F if len(data) > 2 else 0
            out.append((data[0] & 0xFF) | (d1 << 8) | (d2 << 16))
        return out

    def __enter__(self):
        self.open()
        self.start()
        return self

    def __exit__(self, exc_type, exc, tb):
        self.stop()
        return False


def open_midi_input(backend: str, device_index: int):
    backend = resolve_midi_backend(backend)
    if backend == "rtmidi":
        return RtMidiInput(device_index)
    raise ValueError(f"Unknown MIDI backend {backend!r}")


def select_midi_input(spec: str | int | None = 0, backend: str | None = "auto") -> tuple[int, str]:
    """Select a device by 0-based index or case-insensitive name substring."""
    backend = resolve_midi_backend(backend)
    names = list_midi_inputs(backend)
    label = midi_backend_display(backend)
    if not names:
        raise RuntimeError(f"No MIDI input devices found via {label}")
    if spec is None:
        spec = 0
    s = str(spec).strip()
    if s.isdigit():
        idx = int(s)
        if 0 <= idx < len(names):
            return idx, names[idx]
        raise ValueError(
            f"MIDI input index {idx} out of range for {label} (0..{len(names)-1}); "
            "use --list-devices"
        )
    for i, name in enumerate(names):
        if s.lower() in name.lower():
            return i, name
    raise ValueError(
        f"No {label} MIDI input matches {spec!r}; use --list-devices to see available inputs: {names}"
    )
