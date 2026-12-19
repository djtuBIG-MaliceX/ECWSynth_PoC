"""Run the real Creative AudioPCI (9x) software synthesizer VxD inside Unicorn.

The emulator boots CTAUD9X.VXD just far enough to initialize its heap/COS state,
then instantiates the driver's ECW software-synth object (FACTORY at 0x30560),
lets the driver load and parse DEFAULT.ECW itself, and exposes the real MIDI
receive and PCM render entry points.
"""

from __future__ import annotations

import collections
import os
import struct
from pathlib import Path

from unicorn import (
    Uc,
    UC_ARCH_X86,
    UC_MODE_32,
    UC_HOOK_CODE,
    UC_HOOK_INTR,
    UC_HOOK_MEM_INVALID,
)
from unicorn.x86_const import *
import capstone

from le_image import load_le
from pe_image import load_pe

BASE = 0x10000
STACK = 0x00200000
STACK_SIZE = 0x00020000
SENTINEL = 0x00300000
# The driver allocates an entire ECW bank (up to ~8.3 MB for eapci8m.ecw)
# plus its sample/voice structures in emulated heap. Keep enough headroom for
# large banks and relocation/helper allocations.
HEAP_BASE = 0x00400000
HEAP_LIMIT = 0x04400000  # 64 MiB
STUB_BASE = 0x04400000
STUB_SIZE = 0x00100000
FAKE_MISC = 0x04500000
FAKE_MISC_SIZE = 0x00100000

SAMPLE_RATE = 22050
CHANNELS = 2
SAMPLE_WIDTH = 2  # int16
FRAMES_PER_BLOCK = 256
BLOCK_BYTES = FRAMES_PER_BLOCK * CHANNELS * SAMPLE_WIDTH  # 1024

DEFAULT_DRIVER_DIR = Path(__file__).resolve().parent / "driver"
DEFAULT_VXD = str(DEFAULT_DRIVER_DIR / "CTAUD9X.VXD")
DEFAULT_WDM = str(DEFAULT_DRIVER_DIR / "CTAUD2K.SYS")
DEFAULT_ECW = str(DEFAULT_DRIVER_DIR / "DEFAULT.ECW")


class Emu:
    def __init__(self, driver_path: str, ecw_path: str, driver_format: str | None = None):
        self.driver_path = driver_path
        self.ecw_path = os.path.abspath(ecw_path)
        imports = []
        if driver_format is None:
            with open(driver_path, "rb") as f:
                head = f.read(0x40)
                if len(head) < 0x40:
                    raise ValueError("driver file too small")
                pe_off = struct.unpack_from("<I", head, 0x3C)[0]
                f.seek(pe_off)
                ident = f.read(2)
            driver_format = "le" if ident == b"LE" else "pe" if ident == b"PE" else None
            if driver_format is None:
                raise ValueError(f"unrecognized driver format: {driver_path}")
        if driver_format == "pe":
            image, imports = load_pe(driver_path, BASE)
        elif driver_format == "le":
            _objects, image, _pf, _rf = load_le(driver_path, BASE)
        else:
            raise ValueError(f"unknown driver format {driver_format!r}")
        self.image = bytes(image)
        self.uc = Uc(UC_ARCH_X86, UC_MODE_32)
        self.uc.mem_map(BASE, (len(image) + 0xFFF) & ~0xFFF)
        self.uc.mem_write(BASE, self.image)
        self.uc.mem_map(STACK, STACK_SIZE)
        self.uc.mem_map(SENTINEL, 0x1000)
        self.uc.mem_write(SENTINEL, b"\xcc" * 8)
        self._map_range(HEAP_BASE, HEAP_LIMIT - HEAP_BASE)
        self._map_range(STUB_BASE, STUB_SIZE)
        self._map_range(FAKE_MISC, FAKE_MISC_SIZE)
        self.heap = HEAP_BASE
        self.stub_next = STUB_BASE
        self.next_handle = 0x1000
        self.objects = {}
        self.stub_map = {}
        self.fake_ptrs = {}
        self.cs = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        self.call_argbytes = {
            0x5ce6d: 16,
            0x3766d: 12,
            0x37882: 24,
            0x37894: 8,
            0x3771a: 12,
            0x5cfcc: 12,
            0x4cd21: 4,
            0x61860: 4,
            0x40d51: 4,
            0x305ff: 4,
            0x30608: 4,
            0x30747: 12,
            0x30767: 8,
        }
        self.detect_cache = {}
        self.alloc_log_count = 0
        self.input_buf = 0
        self.output_buf = 0
        self.crs_buf = 0
        self.cos_obj = 0
        self.main = 0
        self.typed_objects = {}
        self.str_pos = 0
        self.config_out = None
        self.files = {}
        self.next_fh = 0x5000
        self.alloc_map = {}
        self.import_stubs = {}

        self.uc.hook_add(UC_HOOK_INTR, self.on_intr)
        self.uc.hook_add(UC_HOOK_MEM_INVALID, self.on_invalid)
        # Only hook the sentinel and the fake method-stub region. Hooking all
        # code in Python makes Unicorn orders of magnitude slower.
        self.uc.hook_add(UC_HOOK_CODE, self.on_code, None, SENTINEL, SENTINEL + 0xFFF)
        self.uc.hook_add(UC_HOOK_CODE, self.on_code, None, STUB_BASE, STUB_BASE + STUB_SIZE - 1)
        self.setup_fakes()
        if imports:
            self.install_import_stubs(imports)

    def _map_range(self, addr, size):
        a = addr & ~0xFFF
        end = (addr + size + 0xFFF) & ~0xFFF
        self.uc.mem_map(a, end - a)

    def alloc(self, size, zero=True):
        p = (self.heap + 0xF) & ~0xF
        self.heap = p + max(0x10, (size + 0xF) & ~0xF)
        if self.heap > HEAP_LIMIT:
            raise RuntimeError("emulator heap exhausted")
        if zero and size:
            self.write(p, b"\0" * size)
        return p

    def write(self, addr, data):
        self.uc.mem_write(addr, bytes(data))

    def read(self, addr, size):
        return bytes(self.uc.mem_read(addr, size))

    def r32(self, addr):
        return struct.unpack("<I", self.read(addr, 4))[0]

    def w32(self, addr, val):
        self.write(addr, struct.pack("<I", val & 0xFFFFFFFF))

    def r16(self, addr):
        return struct.unpack("<H", self.read(addr, 2))[0]

    def w16(self, addr, val):
        self.write(addr, struct.pack("<H", val & 0xFFFF))

    def rstr(self, addr, maxlen=512):
        out = bytearray()
        for i in range(maxlen):
            b = self.read(addr + i, 1)[0]
            if b == 0:
                break
            out.append(b)
        return out.decode("latin1", errors="replace")

    def alloc_stub(self, obj, idx, typ):
        addr = self.stub_next
        self.stub_next += 4
        if self.stub_next >= STUB_BASE + STUB_SIZE:
            raise RuntimeError("stub arena exhausted")
        self.write(addr, b"\xc3\x90\x90\x90")
        self.stub_map[addr] = (obj, idx, typ)
        return addr

    def create_service_interfaces(self):
        self.ifaceA, _, _ = self.make_object("IFA", 0x200)
        self.ifaceB, _, _ = self.make_object("IFB", 0x200)
        self.ifaceC, _, _ = self.make_object("IFC", 0x200)
        self.engine, _, _ = self.make_object("ENG", 0x200)
        self.stream, _, _ = self.make_object("STR", 0x200)
        return self.ifaceA, self.ifaceB, self.ifaceC, self.engine, self.stream

    def install_import_stubs(self, imports):
        for dll, name, iat_rva in imports:
            addr = self.stub_next
            self.stub_next += 4
            if self.stub_next >= STUB_BASE + STUB_SIZE:
                raise RuntimeError("stub arena exhausted")
            self.write(addr, b"\xc3\x90\x90\x90")
            self.import_stubs[addr] = (dll, name)
            self.w32(BASE + iat_rva, addr)

    def on_import(self, uc, address):
        dll, name = self.import_stubs[address]
        esp = uc.reg_read(UC_X86_REG_ESP)
        retaddr = self.r32(esp)
        args = [self.r32(esp + 4 + 4 * i) for i in range(4)]
        if name == "ExAllocatePoolWithTag":
            size = args[1]
            buf = self.alloc(max(size, 0x10))
            self.alloc_map[buf] = size
            self.ret_with(uc, esp, retaddr, buf, ab=12)
            return
        if name == "ExFreePool":
            self.ret_with(uc, esp, retaddr, 0, ab=4)
            return
        if name == "InterlockedIncrement":
            ptr = args[0]
            value = (self.r32(ptr) + 1) & 0xFFFFFFFF
            self.w32(ptr, value)
            self.ret_with(uc, esp, retaddr, value, ab=4)
            return
        if name == "InterlockedDecrement":
            ptr = args[0]
            value = (self.r32(ptr) - 1) & 0xFFFFFFFF
            self.w32(ptr, value)
            self.ret_with(uc, esp, retaddr, value, ab=4)
            return
        if name == "InterlockedExchange":
            ptr, value = args[0], args[1]
            old = self.r32(ptr)
            self.w32(ptr, value)
            self.ret_with(uc, esp, retaddr, old, ab=8)
            return
        raise RuntimeError(
            f"unhandled driver import {dll}!{name} args={[hex(a) for a in args]} ret={retaddr:#x}"
        )

    def make_object(self, typ, n_methods=0x200):
        obj = self.alloc(0x100)
        vt = self.alloc(n_methods * 4)
        methods = []
        for i in range(n_methods):
            sa = self.alloc_stub(obj, i, typ)
            methods.append(sa)
            self.w32(vt + i * 4, sa)
        self.w32(obj, vt)
        self.objects[obj] = (typ, methods)
        self.fake_ptrs[obj] = typ
        return obj, vt, methods

    def setup_fakes(self):
        self.crs_buf = self.alloc(0x100)
        self.input_buf = self.alloc(0x200)
        self.output_buf = self.alloc(0x100)
        self.fake_ddb = self.alloc(0x100)
        self.fake_devinfo = self.alloc(0x100)
        self.cos_obj, self.cos_vt, self.cos_methods = self.make_object("COS", 0x200)

    def call(self, addr, eax=0, ebx=0, ecx=0, edx=0, esi=0, edi=0, ebp=0, stack_args=(), timeout=30_000_000):
        uc = self.uc
        sp = STACK + STACK_SIZE - 0x1000
        for v in reversed(stack_args):
            sp -= 4
            uc.mem_write(sp, struct.pack("<I", v & 0xFFFFFFFF))
        sp -= 4
        uc.mem_write(sp, struct.pack("<I", SENTINEL))
        uc.reg_write(UC_X86_REG_ESP, sp)
        uc.reg_write(UC_X86_REG_EBP, ebp)
        uc.reg_write(UC_X86_REG_EAX, eax & 0xFFFFFFFF)
        uc.reg_write(UC_X86_REG_EBX, ebx & 0xFFFFFFFF)
        uc.reg_write(UC_X86_REG_ECX, ecx & 0xFFFFFFFF)
        uc.reg_write(UC_X86_REG_EDX, edx & 0xFFFFFFFF)
        uc.reg_write(UC_X86_REG_ESI, esi & 0xFFFFFFFF)
        uc.reg_write(UC_X86_REG_EDI, edi & 0xFFFFFFFF)
        uc.reg_write(UC_X86_REG_EFLAGS, 0x202)
        try:
            uc.emu_start(addr, SENTINEL, timeout=timeout, count=0)
            ok = uc.reg_read(UC_X86_REG_EIP) == SENTINEL
        except Exception as exc:
            raise RuntimeError(
                f"emulation failed at {uc.reg_read(UC_X86_REG_EIP):#x} "
                f"calling {addr:#x}: {exc}"
            ) from exc
        if not ok:
            raise RuntimeError(
                f"call {addr:#x} did not return to sentinel (eip={uc.reg_read(UC_X86_REG_EIP):#x})"
            )
        return uc.reg_read(UC_X86_REG_EAX)

    def detect_call_arg_bytes(self, retaddr):
        uc = self.uc
        best = None
        for start in range(1, 72):
            base = retaddr - start
            try:
                code = bytes(uc.mem_read(base, start))
            except Exception:
                continue
            insns = list(self.cs.disasm(code, base))
            if not insns:
                continue
            pos = base
            ok = True
            for ins in insns:
                if ins.address != pos:
                    ok = False
                    break
                pos += ins.size
            if not ok or pos != retaddr:
                continue
            if insns[-1].mnemonic != "call":
                continue
            args_bytes = 0
            valid = True
            for ins in reversed(insns[:-1]):
                m = ins.mnemonic
                if m.startswith("j") or m in ("ret", "retf", "iret", "leave", "int", "call", "sysenter", "sysexit"):
                    break
                if m == "push":
                    args_bytes += 4
                elif m == "pop":
                    args_bytes -= 4
                elif m == "sub" and ins.op_str.startswith("esp,"):
                    try:
                        args_bytes += int(ins.op_str.split(",")[1].strip(), 0)
                    except Exception:
                        valid = False
                elif m == "add" and ins.op_str.startswith("esp,"):
                    try:
                        args_bytes -= int(ins.op_str.split(",")[1].strip(), 0)
                    except Exception:
                        valid = False
                elif m in ("mov", "lea", "movzx", "movsx", "xor", "and", "or", "cmp", "test", "inc", "dec", "imul", "shl", "shr", "cdq", "cltd"):
                    if ins.op_str.startswith("esp,"):
                        valid = False
                        break
                elif m == "enter":
                    break
            if valid and args_bytes >= 4 and args_bytes % 4 == 0:
                cand = (start, args_bytes)
                if best is None or start > best[0]:
                    best = cand
        return (best[1] if best else None)

    def on_code(self, uc, address, size, user_data):
        if address == SENTINEL:
            uc.emu_stop()
            return
        if STUB_BASE <= address < STUB_BASE + STUB_SIZE:
            self.on_stub(uc, address, size)

    def ret_with(self, uc, esp, retaddr, eax, edx=0, ab=4):
        uc.reg_write(UC_X86_REG_EAX, eax & 0xFFFFFFFF)
        uc.reg_write(UC_X86_REG_EDX, edx & 0xFFFFFFFF)
        uc.reg_write(UC_X86_REG_ESP, esp + 4 + ab)
        uc.reg_write(UC_X86_REG_EIP, retaddr)

    def on_stub(self, uc, address, size):
        if address in self.import_stubs:
            self.on_import(uc, address)
            return
        if address not in self.stub_map:
            raise RuntimeError(f"execution reached unknown stub {address:#x}")
        obj, idx, typ = self.stub_map[address]
        off = idx * 4
        esp = uc.reg_read(UC_X86_REG_ESP)
        retaddr = self.r32(esp)
        this = self.r32(esp + 4)
        args = [self.r32(esp + 4 + 4 * i) for i in range(8)]

        # ---- Actual Creative synth service interfaces ----
        if typ == "IFB":
            if off == 0:  # QueryInterface
                iid = args[1]
                out = args[2]
                target = self.ifaceC if iid in (0x12B38, 0x11F98) else self.ifaceB
                if out:
                    self.w32(out, target)
                self.ret_with(uc, esp, retaddr, 0, ab=12)
                return
            if off in (4, 8):
                self.ret_with(uc, esp, retaddr, 1 if off == 4 else 0, ab=4)
                return
            if off == 0x0C:
                out = args[1]
                if self.config_out is None:
                    self.config_out = out
                if out == self.config_out:
                    # Config block returned at synth+0x28. The driver uses
                    # (config+4) at synth+0x2c as the voice count.
                    self.w32(out, 0)
                    self.w32(out + 4, 64)
                self.ret_with(uc, esp, retaddr, 0, ab=8)
                return
            if off == 0x14:
                out = args[1]
                if out:
                    self.w32(out, 0)
                self.ret_with(uc, esp, retaddr, 0, ab=12)
                return
            if off in (0x1C, 0x20):
                self.ret_with(uc, esp, retaddr, 0, ab=8)
                return
            if off == 0x24:
                size = args[1]
                buf = self.alloc(max(size, 0x100))
                self.alloc_map[buf] = size
                self.ret_with(uc, esp, retaddr, buf, ab=12)
                return
            if off in (0x2C, 0x30, 0x34):
                self.ret_with(uc, esp, retaddr, 0, ab=8)
                return
            if off == 0x38:
                handle = args[1]
                self.ret_with(uc, esp, retaddr, handle if handle in self.alloc_map else 0, ab=8)
                return
            if off == 0x108:
                buf = args[1]
                name = self.rstr(args[2])
                sizeptr = args[3]
                if name.lower() == "default.ecw":
                    path = self.ecw_path
                elif os.path.isabs(name):
                    path = name
                else:
                    path = os.path.join(os.path.dirname(self.driver_path), name)
                if os.name == "nt":
                    path_bytes = path.encode("mbcs", errors="replace")
                else:
                    path_bytes = path.encode("utf-8", errors="replace")
                data = path_bytes + b"\0"
                if len(data) > 0x400:
                    data = data[:0x3FF] + b"\0"
                self.write(buf, data)
                if sizeptr:
                    self.w32(sizeptr, len(data))
                self.ret_with(uc, esp, retaddr, 0, ab=16)
                return
            if off == 0xDC:
                path = self.rstr(args[1])
                out = args[3]
                try:
                    data = Path(path).read_bytes()
                    fh = self.next_fh
                    self.next_fh += 1
                    self.files[fh] = [data, 0]
                    if out:
                        self.w32(out, fh)
                    self.ret_with(uc, esp, retaddr, 0, ab=16)
                except Exception:
                    if out:
                        self.w32(out, 0)
                    self.ret_with(uc, esp, retaddr, 0x80004005, ab=16)
                return
            if off == 0xE0:
                self.files.pop(args[1], None)
                self.ret_with(uc, esp, retaddr, 0, ab=8)
                return
            if off == 0xEC:
                fh, offset = args[1], args[2]
                if fh in self.files:
                    self.files[fh][1] = offset
                    self.ret_with(uc, esp, retaddr, 0, ab=16)
                else:
                    self.ret_with(uc, esp, retaddr, 0x80004005, ab=16)
                return
            if off == 0xE4:
                fh, buf, count = args[1], args[2], args[4]
                if fh in self.files:
                    data, pos = self.files[fh]
                    chunk = data[pos:pos + count]
                    if chunk:
                        self.write(buf, chunk)
                        self.files[fh][1] = pos + len(chunk)
                    self.ret_with(uc, esp, retaddr, len(chunk), ab=20)
                else:
                    self.ret_with(uc, esp, retaddr, 0, ab=20)
                return

        if typ == "IFA":
            if off == 0:
                out = args[2]
                if out:
                    self.w32(out, self.ifaceA)
                self.ret_with(uc, esp, retaddr, 0, ab=12)
                return
            if off in (4, 8):
                self.ret_with(uc, esp, retaddr, 1 if off == 4 else 0, ab=4)
                return
            if off == 0x68:
                out = args[4]
                if out:
                    self.w32(out, self.engine)
                self.ret_with(uc, esp, retaddr, 0, ab=20)
                return
            if off == 0x38:
                self.ret_with(uc, esp, retaddr, args[1], ab=8)
                return
            if off == 0x24:
                size = args[1]
                buf = self.alloc(max(size, 0x100))
                self.alloc_map[buf] = size
                self.ret_with(uc, esp, retaddr, buf, ab=12)
                return
            if off in (0x30, 0x2C, 0x34):
                self.ret_with(uc, esp, retaddr, 0, ab=8)
                return

        if typ == "IFC":
            if off == 0:
                out = args[2]
                if out:
                    self.w32(out, self.ifaceC)
                self.ret_with(uc, esp, retaddr, 0, ab=12)
                return
            if off in (4, 8):
                self.ret_with(uc, esp, retaddr, 1 if off == 4 else 0, ab=4)
                return
            if off == 0x80:
                out = args[1]
                if out:
                    self.w32(out, 0x2000)
                self.ret_with(uc, esp, retaddr, 0, ab=8)
                return
            if off in (0x84, 0x88):
                self.ret_with(uc, esp, retaddr, 0, ab=8)
                return

        if typ == "ENG":
            if off == 0:
                out = args[2]
                if out:
                    self.w32(out, self.engine)
                self.ret_with(uc, esp, retaddr, 0, ab=12)
                return
            if off in (4, 8):
                self.ret_with(uc, esp, retaddr, 1 if off == 4 else 0, ab=4)
                return
            if off == 0x18:
                out = args[5]
                if out:
                    self.w32(out, self.stream)
                self.ret_with(uc, esp, retaddr, 0, ab=24)
                return

        if typ == "STR":
            if off == 0:
                out = args[2]
                if out:
                    self.w32(out, self.stream)
                self.ret_with(uc, esp, retaddr, 0, ab=12)
                return
            if off in (4, 8):
                self.ret_with(uc, esp, retaddr, 1 if off == 4 else 0, ab=4)
                return
            if off in (0x34, 0x68, 0x8C):
                self.ret_with(uc, esp, retaddr, 0, ab=8)
                return
            if off in (0x0C, 0x14):
                self.ret_with(uc, esp, retaddr, 0, ab=4)
                return
            if off == 0x5C:
                self.ret_with(uc, esp, retaddr, self.str_pos, ab=4)
                return

        # ---- Fake COS / COS interfaces used by the VxD boot path ----
        ab = self.call_argbytes.get(retaddr)
        if ab is None:
            ab = self.detect_call_arg_bytes(retaddr)
            if ab is None:
                ab = 4
            self.call_argbytes[retaddr] = ab
        ret_eax = 0
        ret_edx = 0
        if typ == "COS":
            if off == 0:
                iid = args[1]
                out = args[2]
                if out:
                    newobj, _, _ = self.make_object(f"COS_IF_{iid:x}", 0x200)
                    self.w32(out, newobj)
                    ret_eax = 0
                else:
                    ret_eax = 0x80004003
            elif off in (4, 8):
                ret_eax = 1
            elif off == 0xBC:
                ret_eax = 0
            elif off == 0x54:
                size = args[1] if len(args) > 1 else 0
                ret_eax = self.alloc(max(size, 0x10))
                self.alloc_log_count += 1
            elif off == 0x58:
                ret_eax = 0
        elif typ.startswith("COS_IF_"):
            if off == 0x1C:
                if len(args) > 3 and args[3]:
                    self.w32(args[3], 0x1111)
            elif off in (0x2C, 0x18):
                pass
        uc.reg_write(UC_X86_REG_EAX, ret_eax & 0xFFFFFFFF)
        uc.reg_write(UC_X86_REG_EDX, ret_edx & 0xFFFFFFFF)
        ef = uc.reg_read(UC_X86_REG_EFLAGS)
        ef &= ~1
        uc.reg_write(UC_X86_REG_EFLAGS, ef)
        uc.reg_write(UC_X86_REG_ESP, esp + 4 + ab)
        uc.reg_write(UC_X86_REG_EIP, retaddr)

    def on_invalid(self, uc, access, address, size, value, user_data):
        return False

    def on_intr(self, uc, intno, user_data):
        if intno != 0x20:
            raise RuntimeError(f"unexpected interrupt {intno:#x}")
        eip = uc.reg_read(UC_X86_REG_EIP)
        esp = uc.reg_read(UC_X86_REG_ESP)
        token = struct.unpack("<I", uc.mem_read(eip, 4))[0]
        args = [struct.unpack("<I", uc.mem_read(esp + 4 * i, 4))[0] for i in range(8)]
        vxd = (token >> 16) & 0xFFFF
        svc = token & 0xFFFF
        high = bool(svc & 0x8000)
        base_svc = svc & 0x7FFF
        if high:
            ret_addr = args[0]
            call_args = args[1:]
            uc.reg_write(UC_X86_REG_ESP, esp + 4)
            uc.reg_write(UC_X86_REG_EIP, ret_addr)
        else:
            call_args = args
            uc.reg_write(UC_X86_REG_EIP, eip + 4)
        ret = 0
        edx = 0
        ebx_out = None
        if vxd == 1:
            if base_svc == 0x00:
                ret = 0x040A
            elif base_svc == 0x01:
                ret = 1
                ebx_out = 1
            elif base_svc == 0x03:
                ret = 1
                ebx_out = 1
            elif base_svc == 0x04:
                ret = 1
            elif base_svc == 0x1C:
                ax = uc.reg_read(UC_X86_REG_EAX) & 0xFFFF
                if ax == 0x141C:
                    ret = self.input_buf
                elif ax == 0x1810:
                    ret = self.output_buf
                else:
                    ret = 0xFFFFFFFF
            elif base_svc == 0x1D:
                ret = 0
            elif base_svc == 0x25:
                self.next_handle += 1
                ret = self.next_handle
            elif base_svc in (0x26, 0x27, 0x28):
                ret = 0
            elif base_svc == 0x3F:
                ret = 0
            elif base_svc == 0x4F:
                size = call_args[0] if call_args else 0
                ret = self.alloc(max(size, 4), zero=False)
            elif base_svc == 0x50:
                size = call_args[1] if len(call_args) > 1 else 0
                ret = self.alloc(max(size, 4), zero=False)
            elif base_svc in (0x51, 0x52):
                ret = 1 if base_svc == 0x51 else 0
            elif base_svc == 0x53:
                ret = 0
            elif base_svc == 0x6F:
                buf = call_args[0] if call_args else 0
                if buf:
                    self.write(buf, b"\0" * 0x40)
                    self.w32(buf + 0, 0x40000)
                    self.w32(buf + 4, 0x20000)
                    self.w32(buf + 8, 0x10000)
                    self.w32(buf + 12, 0x10000)
            elif base_svc == 0xA7:
                size = call_args[0] if call_args else 0
                ret = self.alloc(max(size, 0x100))
        elif vxd == 0x27:
            if base_svc == 1:
                ret = self.fake_ddb
                edx = self.fake_devinfo
            elif base_svc == 2:
                ret = 0
        elif vxd == 0x3FF8:
            if base_svc == 1:
                ret = self.cos_obj
            elif base_svc == 2:
                ret = 1
        elif vxd == 0x33:
            ret = 0x13
        uc.reg_write(UC_X86_REG_EAX, ret & 0xFFFFFFFF)
        uc.reg_write(UC_X86_REG_EDX, edx & 0xFFFFFFFF)
        if ebx_out is not None:
            uc.reg_write(UC_X86_REG_EBX, ebx_out & 0xFFFFFFFF)
        ef = uc.reg_read(UC_X86_REG_EFLAGS)
        ef &= ~1
        uc.reg_write(UC_X86_REG_EFLAGS, ef)


class CreativeSynth:
    def __init__(self, vxd_path: str | None = None, ecw_path: str | None = None):
        if vxd_path is None:
            vxd_path = DEFAULT_VXD
        if ecw_path is None:
            ecw_path = DEFAULT_ECW
        if not os.path.exists(vxd_path):
            raise FileNotFoundError(f"VxD not found: {vxd_path}")
        if not os.path.exists(ecw_path):
            raise FileNotFoundError(f"ECW bank not found: {ecw_path}")

        self.e = Emu(vxd_path, ecw_path)
        e = self.e

        # Boot the VxD through its normal init entry so its heap/COS state is valid.
        ctrl = BASE + 0x534EF
        e.call(ctrl, eax=0x1B)
        main = e.r32(BASE + 0x2F88C)
        if not main:
            raise RuntimeError("VxD dynamic init did not produce main object")
        e.call(0x5D530, ecx=main)
        self.main = main

        (
            self.ifaceA,
            self.ifaceB,
            self.ifaceC,
            self.engine,
            self.stream,
        ) = e.create_service_interfaces()

        out = e.alloc(4)
        e.w32(out, 0)
        hr = e.call(0x30560, stack_args=(self.ifaceA, self.ifaceB, 0, out))
        synth = e.r32(out)
        if hr < 0 or not synth:
            raise RuntimeError(f"synth object creation failed: hr={hr:#x}")
        self.synth = synth

        # The secondary interface init method creates the voice engine state
        # and other runtime fields.
        hr = e.call(0x309F0, stack_args=(synth + 4, 1))
        if hr < 0 or not e.r32(synth + 0x30):
            raise RuntimeError(f"synth state init failed: hr={hr:#x}")

        # Primary +0x10 opens the synth, loads DEFAULT.ECW through the driver's
        # own ECW parser, creates the port object, and starts the stream.
        port_out = e.alloc(4)
        e.w32(port_out, 0)
        hr = e.call(0x30B90, stack_args=(synth, 0, port_out))
        port = e.r32(port_out)
        if hr < 0 or not port:
            raise RuntimeError(f"synth start/ECW load failed: hr={hr:#x}")

        self.port = port
        self.state = e.r32(synth + 0x30)
        self.buf = e.r32(synth + 0x48)
        self.half_bytes = e.r32(synth + 0x4C)
        if not self.buf or self.half_bytes != BLOCK_BYTES:
            raise RuntimeError(
                f"unexpected synth buffer: buf={self.buf:#x}, half={self.half_bytes:#x}"
            )

        # Renderer post-effects flag word: state+0x0C -> renderer, renderer+8=flags.
        # renderer+0x14 is a self-pointer to renderer+8.
        self.renderer = e.r32(self.state + 0x0C)
        self.renderer_flags_ptr = e.r32(self.renderer + 0x14) if self.renderer else 0
        self.renderer_flags = e.r32(self.renderer_flags_ptr) if self.renderer_flags_ptr else 0

    def set_renderer_flags(self, flags: int) -> int:
        """Write the raw renderer post-effects flag word."""
        if not self.renderer_flags_ptr:
            raise RuntimeError("renderer flags pointer not initialized")
        flags &= 0xFFFFFFFF
        self.e.w32(self.renderer_flags_ptr, flags)
        self.renderer_flags = flags
        return flags

    def set_effects(self, reverb: int = 0, chorus: int = 0, spatial: int = 0) -> int:
        """Set software post-effects.

        Each field is the driver's 2-bit value 0..3:
          reverb:  0=off, 1..3 increasing wet level (flags bits 16..17)
          chorus:  0=off, 1=low, 2=full, 3=low (same as 1) (bits 8..9)
          spatial: 0=off, 1/2=stereo modes, 3=bypass (bits 0..1)
        """
        vals = {"reverb": reverb, "chorus": chorus, "spatial": spatial}
        for name, value in vals.items():
            if not isinstance(value, int) or not 0 <= value <= 3:
                raise ValueError(f"{name} must be an integer 0..3")
        flags = ((reverb & 3) << 16) | ((chorus & 3) << 8) | (spatial & 3)
        return self.set_renderer_flags(flags)

    def get_renderer_flags(self) -> int:
        if not self.renderer_flags_ptr:
            raise RuntimeError("renderer flags pointer not initialized")
        return self.e.r32(self.renderer_flags_ptr)

    def get_effects(self) -> dict:
        """Return the current software post-effect field values."""
        flags = self.get_renderer_flags()
        return {
            "reverb": (flags >> 16) & 3,
            "chorus": (flags >> 8) & 3,
            "spatial": flags & 3,
            "flags": flags,
        }

    def _port_send(self, dword: int):
        # Port interface +0x10 (FUN_000311b0) feeds one short MIDI message to
        # the synth. WinMM MIM_DATA gives exactly this little-endian dword form.
        self.e.call(0x311B0, stack_args=(self.port, dword & 0xFFFFFFFF), timeout=2_000_000)

    def send_midi(self, dword: int):
        """Queue/send a raw MIM_DATA dword (status | data1<<8 | data2<<16)."""
        self._port_send(dword)

    def reset_gm(self):
        """Apply General MIDI System On defaults through driver short messages.

        CTAUD9X's software-synth dispatcher (FUN_0004ef40) only accepts
        channel messages, so GM reset SysEx is translated here into the same
        controller/program/pitch-bend messages a GM synth would apply.
        """
        for ch in range(16):
            status_cc = 0xB0 | ch
            for cc, value in (
                (120, 0),   # all sound off
                (123, 0),   # all notes off
                (121, 0),   # reset all controllers
                (64, 0),    # sustain off
                (66, 0),    # sostenuto off
                (67, 0),    # soft pedal off
                (65, 0),    # portamento off
                (1, 0),     # modulation off
                (2, 0),     # breath controller off
                (5, 0),     # portamento time
                (68, 0),    # legato footswitch off
                (69, 0),    # hold 2 off
                (7, 100),   # channel volume
                (10, 64),   # pan center
                (11, 127),  # expression
                (0, 0),     # bank select MSB
                (32, 0),    # bank select LSB
            ):
                self.send_midi(status_cc | (cc << 8) | (value << 16))
            # Pitch bend center (14-bit 0x2000).
            self.send_midi(0xE0 | ch | (0 << 8) | (0x40 << 16))
            # Program 0 (piano); channel 10's percussion selection is driver-defined.
            self.send_midi(0xC0 | ch)
            # Pitch-bend sensitivity RPN 0/0 = 2 semitones, then deselect RPN.
            for cc, value in (
                (101, 0),
                (100, 0),
                (6, 2),
                (38, 0),
                (101, 127),
                (100, 127),
            ):
                self.send_midi(status_cc | (cc << 8) | (value << 16))

    def send_sysex(self, data: bytes) -> bool:
        """Process one complete F0..F7 SysEx message.

        The CTAUD9X synth engine has no SysEx dispatcher; GM System On/Off
        (Universal Non-Real-Time sub-ID 09, messages 01/02/03) is translated
        into driver short messages. Returns True when a message was handled.
        """
        if isinstance(data, (bytearray, memoryview)):
            raw = bytes(data)
        else:
            raw = bytes(data)
        if len(raw) < 2 or raw[0] != 0xF0 or raw[-1] != 0xF7:
            raise ValueError("SysEx message must start with F0 and end with F7")
        # Universal Non-Real-Time: F0 7E <device> 09 <on/off/gm2> F7
        if (
            len(raw) == 6
            and raw[1] == 0x7E
            and raw[2] < 0x80
            and raw[3] == 0x09
            and raw[4] in (0x01, 0x02, 0x03)
        ):
            self.reset_gm()
            return True
        return False

    def send_midi_event(self, event) -> bool:
        """Dispatch a short integer event or a SysEx bytes event."""
        if isinstance(event, (bytes, bytearray, memoryview)):
            return self.send_sysex(event)
        self.send_midi(int(event))
        return True

    def render_block(self) -> bytes:
        """Render one 256-frame 16-bit stereo block (1024 bytes, 22050 Hz)."""
        self.e.str_pos = 0  # selects base + half_bytes as destination
        self.e.call(0x30D90, stack_args=(self.synth,), timeout=2_000_000)
        return self.e.read(self.buf + self.half_bytes, self.half_bytes)


class CreativeWdmSynth(CreativeSynth):
    """Drive the Creative WDM driver (CTAUD2K.SYS) ECW software synth.

    CTAUD2K.SYS is a 32-bit WDM kernel driver that contains the same ECW
    software synthesizer engine behind a COM-style synth object. Like the VxD
    path, it is instantiated directly with fake OS service interfaces and
    loads the ECW bank through its own bundled parser.
    """

    def __init__(self, wdm_path: str | None = None, ecw_path: str | None = None):
        if wdm_path is None:
            wdm_path = DEFAULT_WDM
        if ecw_path is None:
            ecw_path = DEFAULT_ECW
        if not os.path.exists(wdm_path):
            raise FileNotFoundError(f"WDM driver not found: {wdm_path}")
        if not os.path.exists(ecw_path):
            raise FileNotFoundError(f"ECW bank not found: {ecw_path}")

        self.e = Emu(wdm_path, ecw_path, driver_format="pe")
        e = self.e
        (
            self.ifaceA,
            self.ifaceB,
            self.ifaceC,
            self.engine,
            self.stream,
        ) = e.create_service_interfaces()

        # FUN_37093(IFA, IFB, reserved, out): primary synth factory.
        out = e.alloc(4)
        e.w32(out, 0)
        hr = e.call(0x37093, stack_args=(self.ifaceA, self.ifaceB, 0, out))
        synth = e.r32(out)
        if hr & 0x80000000 or not synth:
            raise RuntimeError(f"WDM synth object creation failed: hr={hr:#x}")
        self.synth = synth

        # Secondary interface +0x1C (FUN_37421) creates the voice engine state,
        # the 0x800-byte output buffer, and the per-synth file-service context.
        hr = e.call(0x37421, stack_args=(synth + 4, 1))
        if hr & 0x80000000 or not e.r32(synth + 0x30) or not e.r32(synth + 0x54):
            raise RuntimeError(f"WDM synth state init failed: hr={hr:#x}")

        # Primary +0x10 (FUN_37565) loads DEFAULT.ECW through the driver's own
        # parser, creates the port object, and starts the render stream.
        port_out = e.alloc(4)
        e.w32(port_out, 0)
        hr = e.call(0x37565, stack_args=(synth, 0, port_out), timeout=100_000_000)
        port = e.r32(port_out)
        if hr & 0x80000000 or not port:
            raise RuntimeError(f"WDM synth start/ECW load failed: hr={hr:#x}")

        self.port = port
        self.state = e.r32(synth + 0x30)
        self.buf = e.r32(synth + 0x48)
        self.half_bytes = e.r32(synth + 0x4C)
        if not self.buf or self.half_bytes != BLOCK_BYTES:
            raise RuntimeError(
                f"unexpected WDM synth buffer: buf={self.buf:#x}, half={self.half_bytes:#x}"
            )

        # state+0x0C points at the renderer core object; core+0x14 is a
        # self-pointer to the flags word at core+8 (same layout as the VxD).
        self.renderer = e.r32(self.state + 0x0C)
        self.renderer_flags_ptr = e.r32(self.renderer + 0x14) if self.renderer else 0
        self.renderer_flags = e.r32(self.renderer_flags_ptr) if self.renderer_flags_ptr else 0

    def send_midi(self, dword: int):
        """Queue/send a raw MIM_DATA dword through primary method +0x24."""
        self.e.call(
            0x37922,
            stack_args=(self.synth, dword & 0xFFFFFFFF),
            timeout=2_000_000,
        )

    def render_block(self) -> bytes:
        """Render one 256-frame 16-bit stereo block (1024 bytes, 22050 Hz)."""
        self.e.str_pos = 0  # selects base + half_bytes as destination
        self.e.call(0x376FA, stack_args=(self.synth,), timeout=2_000_000)
        return self.e.read(self.buf + self.half_bytes, self.half_bytes)


if __name__ == "__main__":
    import time

    s = CreativeSynth()
    print("synth ready", hex(s.synth), "port", hex(s.port), "buf", hex(s.buf))
    s.send_midi(0x90 | (60 << 8) | (100 << 16))
    t0 = time.perf_counter()
    for i in range(50):
        b = s.render_block()
    t1 = time.perf_counter()
    print("render ms/block:", (t1 - t0) / 50 * 1000, "bytes", len(b), "nz", sum(1 for x in b if x))
