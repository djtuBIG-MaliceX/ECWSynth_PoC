"""Portable MIDI input backends for the ECW softsynth CLI.

Backends:
- ``winmm``  Windows MIDI (also works under Wine when winmm is available).
- ``rtmidi`` RtMidi/ALSA or JACK input on native Linux.

The public API mirrors the old WinMM-only wrapper: ``list_midi_inputs``,
``select_midi_input``, and an input object with ``open/start/stop/drain``.
``drain()`` returns short messages as int MIM_DATA dwords and SysEx messages
as raw ``bytes`` objects.
"""

from __future__ import annotations

import collections
import contextlib
import ctypes
import os
from ctypes import wintypes


try:  # optional on Windows/macOS; installed via pyproject marker on Linux
    import rtmidi as _rtmidi
except Exception:  # pragma: no cover - depends on environment
    _rtmidi = None


if os.name == "nt":
    winmm = ctypes.WinDLL("winmm")

    CALLBACK_FUNCTION = 0x00030000
    MIM_DATA = 0x3C3
    MIM_LONGDATA = 0x3C4
    MIM_LONGERROR = 0x3C6
    MHDR_DONE = 0x1

    class MIDIINCAPSW(ctypes.Structure):
        _fields_ = [
            ("wMid", wintypes.WORD),
            ("wPid", wintypes.WORD),
            ("vDriverVersion", wintypes.UINT),
            ("szPname", wintypes.WCHAR * 32),
            ("dwSupport", wintypes.DWORD),
        ]

    class MIDIHDR(ctypes.Structure):
        _fields_ = [
            ("lpData", ctypes.c_void_p),
            ("dwBufferLength", wintypes.DWORD),
            ("dwBytesRecorded", wintypes.DWORD),
            ("dwUser", ctypes.c_size_t),
            ("dwFlags", wintypes.DWORD),
            ("lpNext", ctypes.c_void_p),
            ("reserved", ctypes.c_size_t),
            ("dwOffset", wintypes.DWORD),
            ("dwReserved", ctypes.c_size_t * 8),
        ]

    MIDIINPROC = ctypes.WINFUNCTYPE(
        None,
        wintypes.HANDLE,
        wintypes.UINT,
        ctypes.c_size_t,
        ctypes.c_size_t,
        ctypes.c_size_t,
    )

    winmm.midiInGetNumDevs.restype = wintypes.UINT
    winmm.midiInGetNumDevs.argtypes = []
    winmm.midiInGetDevCapsW.restype = wintypes.UINT
    winmm.midiInGetDevCapsW.argtypes = [wintypes.UINT, ctypes.POINTER(MIDIINCAPSW), wintypes.UINT]
    winmm.midiInOpen.restype = wintypes.UINT
    winmm.midiInOpen.argtypes = [
        ctypes.POINTER(wintypes.HANDLE),
        wintypes.UINT,
        ctypes.c_void_p,
        ctypes.c_size_t,
        wintypes.UINT,
    ]
    winmm.midiInStart.restype = wintypes.UINT
    winmm.midiInStart.argtypes = [wintypes.HANDLE]
    winmm.midiInStop.restype = wintypes.UINT
    winmm.midiInStop.argtypes = [wintypes.HANDLE]
    winmm.midiInReset.restype = wintypes.UINT
    winmm.midiInReset.argtypes = [wintypes.HANDLE]
    winmm.midiInClose.restype = wintypes.UINT
    winmm.midiInClose.argtypes = [wintypes.HANDLE]
    winmm.midiInPrepareHeader.restype = wintypes.UINT
    winmm.midiInPrepareHeader.argtypes = [
        wintypes.HANDLE,
        ctypes.POINTER(MIDIHDR),
        wintypes.UINT,
    ]
    winmm.midiInUnprepareHeader.restype = wintypes.UINT
    winmm.midiInUnprepareHeader.argtypes = [
        wintypes.HANDLE,
        ctypes.POINTER(MIDIHDR),
        wintypes.UINT,
    ]
    winmm.midiInAddBuffer.restype = wintypes.UINT
    winmm.midiInAddBuffer.argtypes = [
        wintypes.HANDLE,
        ctypes.POINTER(MIDIHDR),
        wintypes.UINT,
    ]
else:
    winmm = None


MIDI_BACKENDS = ("winmm", "rtmidi")


def backend_available(backend: str) -> bool:
    if backend == "winmm":
        return winmm is not None
    if backend == "rtmidi":
        return _rtmidi is not None
    raise ValueError(f"Unknown MIDI backend {backend!r}")


def available_midi_backends() -> tuple[str, ...]:
    return tuple(b for b in MIDI_BACKENDS if backend_available(b))


def _winmm_list_names() -> list[str]:
    names = []
    for i in range(winmm.midiInGetNumDevs()):
        caps = MIDIINCAPSW()
        if winmm.midiInGetDevCapsW(i, ctypes.byref(caps), ctypes.sizeof(caps)) == 0:
            names.append(caps.szPname)
        else:
            names.append(f"<unknown MIDI input {i}>")
    return names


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


def _rtmidi_new_instance(api):
    # RtMidi/ALSA writes its own C-level warnings to stderr while probing.
    # Silence them at fd 2 so a working JACK/ALSA fallback does not spam the console.
    with _quiet_native_stderr():
        if api is None or api == _rtmidi.API_UNSPECIFIED:
            return _rtmidi.MidiIn(name="ECW S/W Synth")
        return _rtmidi.MidiIn(rtapi=api, name="ECW S/W Synth")


def _rtmidi_inputs() -> tuple[object, int, list[str]]:
    """Open an RtMidi client on the first compiled API that exposes input ports."""
    errors: list[str] = []
    candidates: list[object | None] = []
    try:
        candidates.extend(_rtmidi.get_compiled_api())
    except Exception as exc:
        errors.append(f"get_compiled_api failed: {exc}")
    if not candidates:
        candidates.append(None)

    for api in candidates:
        try:
            midi = _rtmidi_new_instance(api)
        except Exception as exc:
            errors.append(f"{_api_label(api)}: {exc}")
            continue
        try:
            current = int(midi.get_current_api())
            names = [midi.get_port_name(i) for i in range(midi.get_port_count())]
        except Exception as exc:
            errors.append(f"{_api_label(api)}: {exc}")
            continue
        if names:
            return midi, current, names

    raise RuntimeError(
        "No RtMidi MIDI input ports found" + (": " + "; ".join(errors) if errors else "")
    )


def _api_label(api) -> str:
    try:
        return str(_rtmidi.get_api_name(api))
    except Exception:
        return "RtMidi"


def _rtmidi_probe() -> tuple[list[str], int]:
    midi, api, names = _rtmidi_inputs()
    try:
        midi.delete()
    except Exception:
        pass
    return names, api


def list_midi_inputs(backend: str = "auto") -> list[str]:
    """List names for a backend. ``auto`` uses the default backend."""
    if backend == "auto":
        backend = default_midi_backend(raise_if_none=True)
    if backend == "winmm":
        return _winmm_list_names()
    names, _api = _rtmidi_probe()
    return names


def default_midi_backend(raise_if_none: bool = False) -> str | None:
    """Prefer WinMM on Windows/Wine and RtMidi/ALSA elsewhere."""
    prefs = ("winmm", "rtmidi") if os.name == "nt" else ("rtmidi", "winmm")
    first_available = None
    for backend in prefs:
        if not backend_available(backend):
            continue
        try:
            names = _winmm_list_names() if backend == "winmm" else _rtmidi_probe()[0]
        except Exception:
            names = []
        if first_available is None:
            first_available = backend
        if names:
            return backend
    if raise_if_none and first_available is None:
        import sys

        platform = "Windows" if os.name == "nt" else sys.platform
        raise RuntimeError(f"No MIDI input backend available on {platform}")
    return first_available


def resolve_midi_backend(spec: str | None = "auto") -> str:
    """Resolve user CLI selection to a concrete available backend."""
    if spec is None or str(spec).strip().lower() in ("", "auto"):
        backend = default_midi_backend(raise_if_none=True)
        if backend is None:
            raise RuntimeError("No MIDI input backend available")
        return backend

    s = str(spec).strip().lower()
    if s not in MIDI_BACKENDS:
        raise ValueError(f"Unknown MIDI backend {spec!r}; use one of {', '.join(MIDI_BACKENDS)}")
    if not backend_available(s):
        detail = "Windows/Wine only" if s == "winmm" else "python-rtmidi is not installed"
        raise ValueError(f"MIDI backend {s!r} unavailable: {detail}")
    return s


def midi_backend_display(backend: str) -> str:
    if backend == "winmm":
        return "WinMM"
    try:
        _names, api = _rtmidi_probe()
        return str(_rtmidi.get_api_name(api))
    except Exception:
        return "RtMidi"


class WinMidiInput:
    SYSEX_BUFFER_SIZE = 65536

    def __init__(self, device_index: int):
        self.device_index = device_index
        self.messages: collections.deque[object] = collections.deque()
        self._handle = wintypes.HANDLE()
        self._open = False
        self._stopping = False
        self._hdr = None
        self._buffer = None
        self._callback = MIDIINPROC(self._midi_in_proc)

    def _requeue_long_buffer(self, hmi):
        if not self._open or self._stopping or self._hdr is None:
            return
        try:
            self._hdr.dwBytesRecorded = 0
            self._hdr.dwFlags &= ~MHDR_DONE
            winmm.midiInAddBuffer(hmi, ctypes.byref(self._hdr), ctypes.sizeof(self._hdr))
        except Exception:
            pass

    def _midi_in_proc(self, hmi, msg, instance, param1, param2):
        if msg == MIM_DATA:
            self.messages.append(int(param1) & 0xFFFFFFFF)
            return
        if msg in (MIM_LONGDATA, MIM_LONGERROR):
            try:
                hdr = MIDIHDR.from_address(int(param1))
                length = int(hdr.dwBytesRecorded)
                if length > int(hdr.dwBufferLength):
                    length = int(hdr.dwBufferLength)
                if not self._stopping and msg == MIM_LONGDATA and length > 0 and hdr.lpData:
                    data = ctypes.string_at(int(hdr.lpData), length)
                    if data:
                        self.messages.append(bytes(data))
            except Exception:
                pass
            self._requeue_long_buffer(hmi)

    def open(self):
        cb_ptr = ctypes.cast(self._callback, ctypes.c_void_p)
        rc = winmm.midiInOpen(
            ctypes.byref(self._handle),
            self.device_index,
            cb_ptr,
            0,
            CALLBACK_FUNCTION,
        )
        if rc != 0:
            raise OSError(f"midiInOpen failed for device {self.device_index}: MMSYSERR={rc}")
        try:
            self._buffer = ctypes.create_string_buffer(self.SYSEX_BUFFER_SIZE)
            self._hdr = MIDIHDR()
            self._hdr.lpData = ctypes.cast(self._buffer, ctypes.c_void_p)
            self._hdr.dwBufferLength = self.SYSEX_BUFFER_SIZE
            self._hdr.dwBytesRecorded = 0
            self._hdr.dwFlags = 0
            rc = winmm.midiInPrepareHeader(
                self._handle, ctypes.byref(self._hdr), ctypes.sizeof(self._hdr)
            )
            if rc != 0:
                raise OSError(f"midiInPrepareHeader failed: MMSYSERR={rc}")
            rc = winmm.midiInAddBuffer(
                self._handle, ctypes.byref(self._hdr), ctypes.sizeof(self._hdr)
            )
            if rc != 0:
                winmm.midiInUnprepareHeader(
                    self._handle, ctypes.byref(self._hdr), ctypes.sizeof(self._hdr)
                )
                raise OSError(f"midiInAddBuffer failed: MMSYSERR={rc}")
        except Exception:
            self._hdr = None
            self._buffer = None
            winmm.midiInClose(self._handle)
            raise
        self._open = True
        self._stopping = False

    def start(self):
        if not self._open:
            raise RuntimeError("MIDI input is not open")
        rc = winmm.midiInStart(self._handle)
        if rc != 0:
            raise OSError(f"midiInStart failed: MMSYSERR={rc}")

    def stop(self):
        if not self._open:
            return
        self._stopping = True
        try:
            winmm.midiInStop(self._handle)
            winmm.midiInReset(self._handle)
        finally:
            self._open = False
            if self._hdr is not None:
                try:
                    winmm.midiInUnprepareHeader(
                        self._handle, ctypes.byref(self._hdr), ctypes.sizeof(self._hdr)
                    )
                except Exception:
                    pass
                self._hdr = None
                self._buffer = None
            winmm.midiInClose(self._handle)

    def drain(self):
        out = []
        while self.messages:
            out.append(self.messages.popleft())
        return out

    def __enter__(self):
        self.open()
        self.start()
        return self

    def __exit__(self, exc_type, exc, tb):
        self.stop()
        return False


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
            raise OSError(
                f"rtmidi open_port failed for device {self.device_index} ({self.backend_name}): {exc}"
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
    if backend == "winmm":
        return WinMidiInput(device_index)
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
