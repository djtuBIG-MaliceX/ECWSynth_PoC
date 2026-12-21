"""Native (non-Unicorn) backend for the Creative ECW software synthesizer.

The 32-bit driver code runs in a small native Windows helper process
(``native/bin/ecwsynth-worker.exe``). The worker supports the compiled CTAUD9X
reconstruction (default for VxD), or an explicitly selected driver-image path
(``EngineMode::native``) for the mapped VxD/WDM shims. It speaks a tiny binary
protocol over stdin/stdout. On POSIX systems the worker can be launched through
Wine when available.
"""

from __future__ import annotations

import os
import shutil
import struct
import subprocess
from pathlib import Path

from synth_engine import CreativeSynth, DEFAULT_VXD, DEFAULT_WDM, DEFAULT_ECW


def find_native_worker() -> Path | None:
    override = os.environ.get("ECWSYNTH_NATIVE_WORKER")
    if override:
        path = Path(override).expanduser()
        return path if path.is_file() else None
    root = Path(__file__).resolve().parent
    candidates = (
        root / "native" / "bin" / "ecwsynth-worker.exe",
        root / "native" / "build" / "ecwsynth-worker.exe",
        root / "native" / "build" / "Release" / "ecwsynth-worker.exe",
        root / "driver" / "ecwsynth-worker.exe",
    )
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    return None


def native_worker_command() -> list[str] | None:
    worker = find_native_worker()
    if worker is None:
        return None
    if os.name == "nt":
        return [str(worker)]
    wine = shutil.which("wine") or shutil.which("wine64")
    if wine is None:
        return None
    return [wine, str(worker)]


def native_worker_available() -> bool:
    return native_worker_command() is not None


def _worker_path(path: str) -> str:
    if os.name == "nt":
        return os.fspath(path)
    winepath = shutil.which("winepath")
    if winepath is not None:
        try:
            converted = subprocess.check_output(
                [winepath, "-w", os.fspath(path)],
                text=True,
                stderr=subprocess.DEVNULL,
            ).strip()
            if converted:
                return converted
        except Exception:
            pass
    absolute = os.path.abspath(os.fspath(path)).replace("/", "\\")
    if not absolute.startswith("\\"):
        absolute = "\\" + absolute
    return "Z:" + absolute


class NativeSynth(CreativeSynth):
    driver_kind = "vxd"
    engine_mode = "decompiled"

    def __init__(
        self,
        driver_path: str | None = None,
        ecw_path: str | None = None,
        driver_kind: str | None = None,
        engine_mode: str | None = None,
    ):
        kind = driver_kind or self.driver_kind
        if kind not in ("vxd", "wdm"):
            raise ValueError(f"unknown native driver kind {kind!r}")
        mode = engine_mode or self.engine_mode
        if mode == "automatic":
            mode = "auto"
        if mode not in ("auto", "native", "decompiled"):
            raise ValueError(f"unknown native engine mode {mode!r}")
        if kind == "wdm" and mode == "decompiled":
            raise ValueError("decompiled engine is only available for the VxD driver")
        if driver_path is None:
            driver_path = DEFAULT_VXD if kind == "vxd" else DEFAULT_WDM
        if ecw_path is None:
            ecw_path = DEFAULT_ECW
        if (kind == "wdm" or mode == "native") and not os.path.exists(driver_path):
            raise FileNotFoundError(f"driver not found: {driver_path}")
        if not os.path.exists(ecw_path):
            raise FileNotFoundError(f"ECW bank not found: {ecw_path}")

        command = native_worker_command()
        if command is None:
            raise FileNotFoundError(
                "native worker not found; build native/ (see README) or set "
                "ECWSYNTH_NATIVE_WORKER to ecwsynth-worker.exe"
            )
        self.driver_kind = kind
        self.engine_mode = mode
        self._proc = None
        self._stdin = None
        self._stdout = None
        kwargs = {}
        if os.name == "nt":
            kwargs["creationflags"] = getattr(subprocess, "CREATE_NO_WINDOW", 0)
        try:
            self._proc = subprocess.Popen(
                [
                    *command,
                    kind,
                    _worker_path(driver_path),
                    _worker_path(ecw_path),
                    mode,
                ],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                bufsize=0,
                **kwargs,
            )
            self._stdin = self._proc.stdin
            self._stdout = self._proc.stdout
            status = self._read_exact(1)[0]
            if status != 0:
                length = struct.unpack("<I", self._read_exact(4))[0]
                message = self._read_exact(length).decode("utf-8", errors="replace")
                raise RuntimeError(f"native synth init failed: {message}")
        except Exception as exc:
            stderr = self._collect_stderr()
            self._cleanup_process()
            if isinstance(exc, RuntimeError):
                if stderr:
                    raise RuntimeError(f"{exc} (worker stderr: {stderr})") from exc
                raise
            raise RuntimeError(f"native synth launch failed: {exc}") from exc

    def _read_exact(self, count: int) -> bytes:
        data = bytearray()
        while len(data) < count:
            chunk = self._stdout.read(count - len(data))
            if not chunk:
                raise RuntimeError("native worker closed stdout")
            data.extend(chunk)
        return bytes(data)

    def _write_all(self, data: bytes):
        view = memoryview(data)
        while view:
            written = self._stdin.write(view)
            if written is None:
                written = len(view)
            if written <= 0:
                raise RuntimeError("native worker closed stdin")
            view = view[written:]

    def _read_status(self):
        status = self._read_exact(1)[0]
        if status != 0:
            length = struct.unpack("<I", self._read_exact(4))[0]
            message = self._read_exact(length).decode("utf-8", errors="replace")
            raise RuntimeError(f"native synth error: {message}")

    def _collect_stderr(self) -> str:
        if self._proc is None or self._proc.stderr is None:
            return ""
        try:
            self._proc.wait(timeout=1)
        except Exception:
            try:
                self._proc.kill()
                self._proc.wait(timeout=1)
            except Exception:
                return ""
        try:
            return self._proc.stderr.read().decode("utf-8", errors="replace").strip()
        except Exception:
            return ""

    def _cleanup_process(self):
        proc = self._proc
        self._proc = None
        for handle in (self._stdin, self._stdout):
            if handle is not None:
                try:
                    handle.close()
                except Exception:
                    pass
        if proc is not None:
            try:
                if proc.poll() is None:
                    proc.kill()
                proc.wait(timeout=2)
            except Exception:
                pass
            if proc.stderr is not None:
                try:
                    proc.stderr.close()
                except Exception:
                    pass
        self._stdin = None
        self._stdout = None

    def close(self):
        if self._proc is None:
            return
        try:
            if self._proc.poll() is None:
                self._write_all(b"\x05")
                self._read_status()
        except Exception:
            pass
        self._cleanup_process()

    def __del__(self):
        try:
            self.close()
        except Exception:
            pass

    def send_midi(self, dword: int):
        if self._proc is None:
            raise RuntimeError("native synth is closed")
        self._write_all(b"\x01" + struct.pack("<I", dword & 0xFFFFFFFF))
        self._read_status()

    def render_block(self) -> bytes:
        if self._proc is None:
            raise RuntimeError("native synth is closed")
        self._write_all(b"\x02")
        self._read_status()
        return self._read_exact(1024)

    def set_renderer_flags(self, flags: int) -> int:
        if self._proc is None:
            raise RuntimeError("native synth is closed")
        flags &= 0xFFFFFFFF
        self._write_all(b"\x03" + struct.pack("<I", flags))
        self._read_status()
        return flags

    def get_renderer_flags(self) -> int:
        if self._proc is None:
            raise RuntimeError("native synth is closed")
        self._write_all(b"\x04")
        self._read_status()
        return struct.unpack("<I", self._read_exact(4))[0]


class NativeCreativeSynth(NativeSynth):
    driver_kind = "vxd"
    engine_mode = "decompiled"


class NativeCreativeWdmSynth(NativeSynth):
    driver_kind = "wdm"
    engine_mode = "native"
