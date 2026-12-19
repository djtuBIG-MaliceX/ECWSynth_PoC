"""Minimal 32-bit PE loader for the Creative WDM audio driver."""

from __future__ import annotations

from pathlib import Path
import struct


def _cstr(data: bytes, off: int) -> str:
    end = data.index(b"\0", off)
    return data[off:end].decode("latin1", errors="replace")


def load_pe(path, load_base=0x10000):
    """Load a 32-bit PE image at its preferred base.

    Returns ``(image, imports)`` where ``image`` is the mapped image bytes and
    ``imports`` is a list of ``(dll_name, function_name, iat_rva)`` tuples.
    Relative relocations are not applied; the image must already be based at
    ``load_base`` (both bundled Creative drivers use 0x10000).
    """
    data = Path(path).read_bytes()
    if len(data) < 0x40 or data[:2] != b"MZ":
        raise ValueError("not an MZ/PE image")
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off:pe_off + 4] != b"PE\0\0":
        raise ValueError("not a PE image")
    machine = struct.unpack_from("<H", data, pe_off + 4)[0]
    num_sections = struct.unpack_from("<H", data, pe_off + 6)[0]
    opt_size = struct.unpack_from("<H", data, pe_off + 20)[0]
    opt = pe_off + 24
    magic = struct.unpack_from("<H", data, opt)[0]
    if machine != 0x14C or magic != 0x10B:
        raise ValueError("not a 32-bit PE32 image")
    image_base = struct.unpack_from("<I", data, opt + 28)[0]
    if image_base != load_base:
        raise ValueError(
            f"unsupported PE image base {image_base:#x} (expected {load_base:#x})"
        )
    size_of_image = struct.unpack_from("<I", data, opt + 56)[0]

    sections = []
    sec_off = opt + opt_size
    for i in range(num_sections):
        name, vsize, vaddr, raw_size, raw_off = struct.unpack_from(
            "<8sIIII", data, sec_off + i * 40
        )
        sections.append((name.rstrip(b"\0").decode("latin1", errors="replace"),
                         vaddr, vsize, raw_off, raw_size))

    image = bytearray((size_of_image + 0xFFF) & ~0xFFF)
    for _name, vaddr, _vsize, raw_off, raw_size in sections:
        if raw_size:
            image[vaddr:vaddr + raw_size] = data[raw_off:raw_off + raw_size]

    imports = []
    imp_rva, imp_size = struct.unpack_from("<II", data, opt + 104)
    if imp_rva and imp_size:
        desc = imp_rva
        while True:
            ilt, _ts, _fc, name_rva, iat_rva = struct.unpack_from("<IIIII", data, desc)
            if not ilt and not name_rva and not iat_rva:
                break
            dll = _cstr(data, name_rva)
            thunk_rva = ilt or iat_rva
            index = 0
            while True:
                value = struct.unpack_from("<I", data, thunk_rva + index * 4)[0]
                if not value:
                    break
                if value & 0x80000000:
                    func = f"ord{value & 0xFFFF:04x}"
                else:
                    func = _cstr(data, value + 2)
                imports.append((dll, func, iat_rva + index * 4))
                index += 1
            desc += 20

    return bytes(image), imports
