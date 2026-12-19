"""Minimal WinMM MIDI input wrapper using ctypes (no external MIDI backend)."""

from __future__ import annotations

import collections
import ctypes
from ctypes import wintypes

winmm = ctypes.WinDLL("winmm")

CALLBACK_FUNCTION = 0x00030000
MIM_OPEN = 0x3C1
MIM_CLOSE = 0x3C2
MIM_DATA = 0x3C3
MIM_LONGDATA = 0x3C4
MIM_ERROR = 0x3C5
MIM_LONGERROR = 0x3C6


class MIDIINCAPSW(ctypes.Structure):
    _fields_ = [
        ("wMid", wintypes.WORD),
        ("wPid", wintypes.WORD),
        ("vDriverVersion", wintypes.UINT),
        ("szPname", wintypes.WCHAR * 32),
        ("dwSupport", wintypes.DWORD),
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


def list_midi_inputs() -> list[str]:
    names = []
    for i in range(winmm.midiInGetNumDevs()):
        caps = MIDIINCAPSW()
        if winmm.midiInGetDevCapsW(i, ctypes.byref(caps), ctypes.sizeof(caps)) == 0:
            names.append(caps.szPname)
        else:
            names.append(f"<unknown MIDI input {i}>")
    return names


class WinMidiInput:
    def __init__(self, device_index: int):
        self.device_index = device_index
        self.messages: collections.deque[int] = collections.deque()
        self._handle = wintypes.HANDLE()
        self._open = False
        self._callback = MIDIINPROC(self._midi_in_proc)

    def _midi_in_proc(self, hmi, msg, instance, param1, param2):
        if msg == MIM_DATA:
            self.messages.append(int(param1) & 0xFFFFFFFF)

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
        self._open = True

    def start(self):
        if not self._open:
            raise RuntimeError("MIDI input is not open")
        rc = winmm.midiInStart(self._handle)
        if rc != 0:
            raise OSError(f"midiInStart failed: MMSYSERR={rc}")

    def stop(self):
        if not self._open:
            return
        try:
            winmm.midiInStop(self._handle)
            winmm.midiInReset(self._handle)
        finally:
            winmm.midiInClose(self._handle)
            self._open = False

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


def select_midi_input(spec: str | None = None) -> tuple[int, str]:
    names = list_midi_inputs()
    if not names:
        raise RuntimeError("No Windows MIDI input devices found")
    if spec is not None:
        s = spec.strip()
        if s.isdigit():
            idx = int(s)
            if 0 <= idx < len(names):
                return idx, names[idx]
            raise ValueError(f"MIDI input index {idx} out of range (0..{len(names)-1})")
        for i, name in enumerate(names):
            if s.lower() in name.lower():
                return i, name
        raise ValueError(f"No MIDI input matches {spec!r}. Available: {names}")
    # Prefer loopMIDI when present.
    for i, name in enumerate(names):
        if "loopmidi" in name.lower():
            return i, name
    return 0, names[0]
