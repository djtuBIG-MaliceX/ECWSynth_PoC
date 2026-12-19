from pathlib import Path
import struct
import sys


def load_le(path, load_base=0x10000):
    b = Path(path).read_bytes()
    u32 = lambda off: struct.unpack_from("<I", b, off)[0]
    h = u32(0x3C)
    if b[h:h + 2] != b"LE":
        raise ValueError("not an LE image")
    page_count = u32(h + 0x14)
    page_size = u32(h + 0x28)
    last_page = u32(h + 0x2C)
    obj_count = u32(h + 0x44)
    obj_table = h + u32(h + 0x40)
    page_table = h + u32(h + 0x48)
    data_pages = u32(h + 0x80)

    objects = []
    next_off = 0
    for i in range(obj_count):
        size, decl_base, flags, first_page, page_count_obj, _ = struct.unpack_from(
            "<6I", b, obj_table + i * 24
        )
        image_off = 0 if i == 0 else (next_off + 0xFFFFF) & ~0xFFFFF
        next_off = image_off + size
        objects.append(
            dict(
                size=size,
                decl=decl_base,
                flags=flags,
                first_page=first_page,
                page_count=page_count_obj,
                off=image_off,
            )
        )

    image = bytearray(next_off)
    page_dest = [0] * page_count
    page_cap = [0] * page_count
    for obj in objects:
        for p in range(obj["page_count"]):
            page = obj["first_page"] - 1 + p
            dest = obj["off"] + p * page_size
            cap = min(page_size, max(0, obj["size"] - p * page_size))
            page_dest[page] = dest
            page_cap[page] = cap
            phys_page = struct.unpack_from(">I", b, page_table + page * 4)[0] >> 8
            if phys_page == 0:
                continue
            n = min(cap, last_page if page + 1 == page_count else page_size)
            src = data_pages + (phys_page - 1) * page_size
            image[dest:dest + n] = b[src:src + n]

    fixup_page_table = h + u32(h + 0x68)
    fixup_records = h + u32(h + 0x6C)
    pos_fixups = 0
    rel_fixups = 0
    for page in range(page_count):
        rec = fixup_records + u32(fixup_page_table + page * 4)
        end = fixup_records + u32(fixup_page_table + (page + 1) * 4)
        while rec < end:
            source_type = b[rec]
            target_flags = b[rec + 1]
            rec += 2
            source_kind = source_type & 0x0F
            target_kind = target_flags & 3
            if source_kind not in (7, 8) or target_kind != 0:
                raise ValueError(f"unsupported fixup at {rec-2:#x}: {source_type:#x} {target_flags:#x}")
            source_offsets = []
            list_flag = bool(source_type & 0x20)
            count = 1
            if list_flag:
                count = b[rec]
                rec += 1
            else:
                source_offsets.append(struct.unpack_from("<h", b, rec)[0])
                rec += 2
            if target_flags & 0x40:
                obj_num = struct.unpack_from("<H", b, rec)[0]
                rec += 2
            else:
                obj_num = b[rec]
                rec += 1
            if target_flags & 0x10:
                target = struct.unpack_from("<I", b, rec)[0]
                rec += 4
            else:
                target = struct.unpack_from("<H", b, rec)[0]
                rec += 2
            if target_flags & 0x04:
                add = struct.unpack_from("<I" if target_flags & 0x20 else "<H", b, rec)[0]
                rec += 4 if target_flags & 0x20 else 2
                target += add
            if list_flag:
                for _ in range(count):
                    source_offsets.append(struct.unpack_from("<h", b, rec)[0])
                    rec += 2
            if not 1 <= obj_num <= len(objects):
                raise ValueError(f"bad fixup object {obj_num}")
            tobj = objects[obj_num - 1]
            target_addr = (load_base + tobj["off"] + tobj["decl"] + target) & 0xFFFFFFFF
            for so in source_offsets:
                if source_kind == 8:
                    src_addr = (load_base + page_dest[page] + so) & 0xFFFFFFFF
                    value = (target_addr - (src_addr + 4)) & 0xFFFFFFFF
                    rel_fixups += 1
                else:
                    value = target_addr
                    pos_fixups += 1
                for byte in range(4):
                    within = so + byte
                    if 0 <= within < page_cap[page]:
                        image[page_dest[page] + within] = (value >> (byte * 8)) & 0xFF

    return objects, image, pos_fixups, rel_fixups


def patch_int20(image):
    b = bytearray(image)
    hits = []
    i = 0
    while i < len(b) - 5:
        if b[i] == 0xCD and b[i + 1] == 0x20:
            token = struct.unpack_from("<I", b, i + 2)[0]
            hits.append((i, token))
            b[i:i + 6] = b"\x90" * 6
            i += 6
        else:
            i += 1
    return b, hits


if __name__ == "__main__":
    src = Path(sys.argv[1])
    outdir = Path(sys.argv[2])
    outdir.mkdir(parents=True, exist_ok=True)
    base = int(sys.argv[3], 0) if len(sys.argv) > 3 else 0x10000
    objs, image, pos_fixups, rel_fixups = load_le(src, base)
    print("objects:", objs)
    print(f"image: {len(image):#x}, fixups: pos={pos_fixups} rel={rel_fixups}")
    (outdir / f"{src.stem}.relocated.bin").write_bytes(image)
    patched, hits = patch_int20(image)
    print(f"int20 sites: {len(hits)}")
    (outdir / f"{src.stem}.patched.bin").write_bytes(patched)
    for i, token in hits:
        print(f"  int20 {i:#x}: {token:#x}")
