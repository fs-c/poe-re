"""Scan PathOfExileSteam.exe for stale RVAs / AOBs after a patch."""

from __future__ import annotations

import mmap
import struct
import sys
from pathlib import Path

IMAGE_BASE = 0x140000000

COMPONENT_NAMES = [
    "Actor",
    "Base",
    "Buffs",
    "Charges",
    "Flask",
    "Inventories",
    "Life",
    "Mods",
    "Monster",
    "PetAi",
    "Player",
    "Render",
    "Tincture",
]

GET_COMPONENT_THUNK = (
    "48 89 5C 24 18 57 48 83 EC 20 48 8B F9 48 83 C1 08 E8 ?? ?? ?? ?? 48 8B "
    "D8 4C 8D 44 24 30 48 8D 05 ?? ?? ?? ?? 48 8D 54 24 38 48 89 44 24 30 48 "
    "8D 4B 28 E8 ?? ?? ?? ?? 48 8B 10 48 3B 53 30"
)
GET_COMPONENT_LEA = 30
USE_FLASK_LOCAL_PLAYER = "48 8B 8B ?? ?? ?? ?? 48 85 C9"

AOBS = {
    "LifeCtor": "C7 81 58 01 00 00 00 00 00 00 48 8D 05 ?? ?? ?? ?? 48 89 01 48 8D 05 ?? ?? ?? ?? 48 89 41 18",
    "SessionHolder": "48 39 2D ?? ?? ?? ?? 0F 85 ?? ?? ?? ?? B9 60 03 00 00",
    "TheGame": "48 39 2D ?? ?? ?? ?? 0F 85 ?? ?? ?? ?? B9 30 01 00 00",
    "AreaTick": "F3 0F 11 4C 24 10 55 53 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 E1 48 81 EC 98 00 00 00",
    "QueueSkill": "48 8B 81 60 02 00 00 48 8B 88 30 03 00 00",
    "UseFlaskSlot": "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 40 48 8B B9 ?? ?? ?? ??",
    "PopGameState": "44 8B E2 48 8B D9 45 84 C0 0F 84 ?? ?? ?? ?? 85 D2 0F 84 ?? ?? ?? ?? 48 8B 41 10 48 39 41 08",
    "SessionUnpause": "40 53 48 83 EC 40 48 8B D9 48 8B 89 ?? ?? ?? ?? E8 ?? ?? ?? ?? 84 C0 74 ?? 8B 83 ?? ?? ?? ??",
    "GetComponentThunk": GET_COMPONENT_THUNK,
    "EscapeMenuCtor": "C7 81 ?? ?? 00 00 01 03 00 00 48 8D 05 ?? ?? ?? ?? 48 89 01",
}


def parse_pe(data: mmap.mmap):
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    coff = e_lfanew + 4
    nsec = struct.unpack_from("<H", data, coff + 2)[0]
    opt_size = struct.unpack_from("<H", data, coff + 16)[0]
    opt = coff + 20
    image_base = struct.unpack_from("<Q", data, opt + 24)[0]
    sec_off = opt + opt_size
    sections = []
    for i in range(nsec):
        o = sec_off + i * 40
        name = data[o : o + 8].split(b"\0", 1)[0].decode("latin1")
        vsize, va, raw_size, raw_ptr = struct.unpack_from("<IIII", data, o + 8)
        sections.append((name, va, vsize, raw_ptr, raw_size))
    return image_base, sections


def rva_to_off(sections, rva: int):
    for name, va, vsize, raw_ptr, raw_size in sections:
        span = max(vsize, raw_size)
        if va <= rva < va + span:
            return raw_ptr + (rva - va), name
    return None, None


def off_to_rva(sections, off: int):
    for name, va, vsize, raw_ptr, raw_size in sections:
        if raw_ptr <= off < raw_ptr + raw_size:
            return va + (off - raw_ptr), name
    return None, None


def parse_aob(text: str):
    pat = []
    for tok in text.split():
        if tok == "??":
            pat.append(None)
        else:
            pat.append(int(tok, 16))
    return pat


def find_aob(blob: bytes, pat, start: int, end: int, limit=12):
    n = len(pat)
    probe_off = min(
        (i for i, b in enumerate(pat) if b is not None),
        key=lambda i: (pat[i] in (0x00, 0xFF, 0x48, 0x90), pat[i] == 0x48, i),
    )
    needle = bytes([pat[probe_off]])
    hits = []
    i = start
    while i < end and len(hits) < limit:
        j = blob.find(needle, i + probe_off, end)
        if j < 0:
            break
        i = j - probe_off
        if i < start or i + n > end:
            i = j + 1
            continue
        if all(b is None or blob[i + k] == b for k, b in enumerate(pat)):
            hits.append(i)
            i += 1
        else:
            i = j + 1
    return hits


def ascii_at(data, off, n=32):
    chunk = bytes(data[off : off + n])
    out = []
    for b in chunk:
        if 32 <= b < 127:
            out.append(chr(b))
        elif b == 0:
            break
        else:
            out.append(".")
            break
    return "".join(out)


def utf16_at(data, off, n=32):
    chunk = bytes(data[off : off + n * 2])
    chars = []
    for i in range(0, len(chunk) - 1, 2):
        c = chunk[i] | (chunk[i + 1] << 8)
        if c == 0:
            break
        if 32 <= c < 127:
            chars.append(chr(c))
        else:
            chars.append("?")
            break
    return "".join(chars)


def find_cstr(hay: bytes, s: bytes, limit=40):
    hits = []
    start = 0
    needle = s + b"\0"
    while len(hits) < limit:
        i = hay.find(needle, start)
        if i < 0:
            break
        # reject if previous byte looks like identifier continuation
        if i > 0 and hay[i - 1] not in (0, 9, 10, 13) and 32 <= hay[i - 1] < 127:
            start = i + 1
            continue
        hits.append(i)
        start = i + 1
    return hits


def index_leas(blob: bytes, text_start: int, text_end: int, sections):
    """Map target RVA -> list of LEA instruction file offsets."""
    from collections import defaultdict

    out = defaultdict(list)
    opcodes = (b"\x48\x8d\x05", b"\x48\x8d\x0d", b"\x48\x8d\x15",
               b"\x4c\x8d\x05", b"\x4c\x8d\x0d", b"\x4c\x8d\x15")
    for sig in opcodes:
        start = text_start
        while True:
            i = blob.find(sig, start, text_end)
            if i < 0 or i + 7 > text_end:
                break
            disp = struct.unpack_from("<i", blob, i + 3)[0]
            rip, _ = off_to_rva(sections, i + 7)
            if rip is not None:
                out[rip + disp].append(i)
            start = i + 1
    return out


def main():
    path = Path(sys.argv[1] if len(sys.argv) > 1 else r"C:\Program Files (x86)\Steam\steamapps\common\Path of Exile\PathOfExileSteam.exe")
    print(f"file {path} size={path.stat().st_size}")
    with path.open("rb") as f:
        data = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        image_base, sections = parse_pe(data)
        print(f"image_base 0x{image_base:X}")
        for s in sections:
            print(f"  sect {s[0]:8s} va=0x{s[1]:08X} vsize=0x{s[2]:X} raw=0x{s[3]:X}+0x{s[4]:X}")

        text = next(s for s in sections if s[0] == ".text")
        text_start, text_end = text[3], text[3] + text[4]
        blob = bytes(data)
        print(f"indexing LEAs in .text ({text_end - text_start} bytes)...")
        leas = index_leas(blob, text_start, text_end, sections)
        print(f"  {len(leas)} distinct LEA targets")

        print("\n== AOB hits in .text (rva) ==")
        for name, pat_s in AOBS.items():
            pat = parse_aob(pat_s)
            limit = 200 if name == "GetComponentThunk" else 8
            hits = find_aob(blob, pat, text_start, text_end, limit=limit)
            rvas = []
            for h in hits[:8]:
                rva, _ = off_to_rva(sections, h)
                rvas.append(f"0x{rva:X}")
            extra_n = "" if len(hits) <= 8 else "..."
            print(f"  {name:22s} n={len(hits)} {rvas}{extra_n}")
            if name == "LifeCtor" and hits:
                h = hits[0]
                lea1 = h + 10
                lea2 = h + 21
                for label, lea in (("vt0", lea1), ("vt18", lea2)):
                    disp = struct.unpack_from("<i", data, lea + 3)[0]
                    rip, _ = off_to_rva(sections, lea + 7)
                    print(f"    {label} -> rva 0x{rip + disp:X}")
            if name == "EscapeMenuCtor" and hits:
                h = hits[0]
                lea = h + 10
                disp = struct.unpack_from("<i", data, lea + 3)[0]
                rip, _ = off_to_rva(sections, lea + 7)
                print(f"    vtable -> rva 0x{rip + disp:X}")
            if name == "UseFlaskSlot" and len(hits) == 1:
                h = hits[0]
                area = struct.unpack_from("<i", data, h + 18)[0]
                print(f"    session+area disp=0x{area:X}")
                local_pat = parse_aob(USE_FLASK_LOCAL_PLAYER)
                body = blob[h : h + 0x180]
                local_hits = find_aob(body, local_pat, 0, len(body), limit=4)
                if local_hits:
                    player = struct.unpack_from("<i", body, local_hits[0] + 3)[0]
                    print(f"    session+local_player disp=0x{player:X} body_hits={len(local_hits)}")
            if name == "GetComponentThunk" and hits:
                wanted = set(COMPONENT_NAMES)
                found = {}
                for h in hits:
                    lea = h + GET_COMPONENT_LEA
                    disp = struct.unpack_from("<i", data, lea + 3)[0]
                    rip, _ = off_to_rva(sections, lea + 7)
                    if rip is None:
                        continue
                    name_rva = rip + disp
                    off, _ = rva_to_off(sections, name_rva)
                    if off is None:
                        continue
                    got = ascii_at(data, off)
                    if got in wanted and got not in found:
                        found[got] = name_rva
                missing = [n for n in COMPONENT_NAMES if n not in found]
                print(f"    matched {len(found)}/{len(COMPONENT_NAMES)} missing={missing}")

        print("\n== type-name strings (bounded) + LEA xrefs ==")
        for name in COMPONENT_NAMES:
            needle = name.encode("ascii")
            str_hits = find_cstr(blob, needle, limit=25)
            print(f"  {name}: {len(str_hits)} cstring hits")
            scored = []
            for off in str_hits:
                rva, sect = off_to_rva(sections, off)
                if rva is None:
                    continue
                xrefs = leas.get(rva, [])
                scored.append((len(xrefs), rva, sect, off, xrefs))
            scored.sort(key=lambda t: (-t[0], t[1]))
            for nref, rva, sect, off, xrefs in scored[:6]:
                xref_rvas = [f"0x{off_to_rva(sections, x)[0]:X}" for x in xrefs[:6]]
                print(f"    rva=0x{rva:X} {sect} lea_xrefs={nref} {xref_rvas}")

        print("\ndone")


if __name__ == "__main__":
    main()
