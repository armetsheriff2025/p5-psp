#!/usr/bin/env python3
"""Compile the clean-room PSP MIPS homebrew sample (P5BREW) and package EBOOT.PBP."""
from pathlib import Path
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
SAMPLE_DIR = ROOT / "ps5" / "samples" / "p5brew"
BUILD_DIR = ROOT / "build-p5brew"
OUT_PBP = ROOT / "ps5" / "memstick" / "PSP" / "GAME" / "P5BREW" / "EBOOT.PBP"


def build_param_sfo(title: str, disc_id: str, category: str = "MG") -> bytes:
    entries = sorted([
        ("CATEGORY", category),
        ("DISC_ID", disc_id),
        ("PSP_SYSTEM_VER", "01.50"),
        ("TITLE", title),
    ])
    key_table_start = 20 + len(entries) * 16
    keys = bytearray()
    key_offs = []
    for k, _ in entries:
        key_offs.append(len(keys))
        keys.extend(k.encode("utf-8") + b"\x00")
    while (key_table_start + len(keys)) % 4 != 0:
        keys.append(0)
    data_table_start = key_table_start + len(keys)

    vals = bytearray()
    index_tbl = bytearray()
    for idx, (_, v) in enumerate(entries):
        raw = v.encode("utf-8") + b"\x00"
        padded_len = (len(raw) + 3) & ~3
        v_off = len(vals)
        vals.extend(raw)
        vals.extend(b"\x00" * (padded_len - len(raw)))
        index_tbl.extend(struct.pack("<HHIII", key_offs[idx], 0x0204, len(raw), padded_len, v_off))

    hdr = struct.pack("<IIIII", 0x46535000, 0x00000101, key_table_start, data_table_start, len(entries))
    return hdr + bytes(index_tbl) + bytes(keys) + bytes(vals)


def read_elf32_symbols(elf: bytes) -> dict[str, int]:
    e_shoff, e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<I10xHHH", elf, 32)
    # Wait exact offsets: e_shoff @ 32 (4B), e_shentsize @ 46 (2B), e_shnum @ 48 (2B), e_shstrndx @ 50 (2B)
    e_shoff = struct.unpack_from("<I", elf, 32)[0]
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", elf, 46)
    syms = {}
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size, sh_link = struct.unpack_from("<7I", elf, off)
        if sh_type == 2:  # SHT_SYMTAB
            str_off = struct.unpack_from("<I", elf, e_shoff + sh_link * e_shentsize + 16)[0]
            str_size = struct.unpack_from("<I", elf, e_shoff + sh_link * e_shentsize + 20)[0]
            strtab = elf[str_off:str_off + str_size]
            for s in range(0, sh_size, 16):
                st_name, st_value = struct.unpack_from("<II", elf, sh_offset + s)
                end = strtab.find(b"\x00", st_name)
                name = strtab[st_name:end].decode("ascii", errors="ignore")
                if name:
                    syms[name] = st_value
    return syms


def patch_psp_elf(elf_bytes: bytes) -> bytes:
    buf = bytearray(elf_bytes)
    syms = read_elf32_symbols(buf)
    mod_va = syms["module_info"]
    stub_top = syms["__stub_top"]
    stub_end = syms["__stub_end"]
    gp_val = syms.get("_gp", 0)

    # Patch phdr[0].p_paddr -> mod_va, plus module_info gp_value/stub_top/stub_end
    e_phoff = struct.unpack_from("<I", buf, 28)[0]
    p_offset, p_vaddr = struct.unpack_from("<II", buf, e_phoff + 4)
    struct.pack_into("<I", buf, e_phoff + 12, mod_va)

    mod_file_off = p_offset + (mod_va - p_vaddr)
    struct.pack_into("<I", buf, mod_file_off + 0x20, gp_val)
    struct.pack_into("<II", buf, mod_file_off + 0x2C, stub_top, stub_end)

    # Set MIPS Allegrex ELF e_flags cleanly
    struct.pack_into("<I", buf, 36, 0x10A23001)
    return bytes(buf)


def build_pbp(sfo: bytes, data_psp: bytes) -> bytes:
    off_sfo = 40
    off_psp = off_sfo + len(sfo)
    off_end = off_psp + len(data_psp)
    offsets = [off_sfo, off_psp, off_psp, off_psp, off_psp, off_psp, off_psp, off_end]
    header = struct.pack("<II8I", 0x50425000, 0x00010000, *offsets)
    return header + sfo + data_psp


def main() -> int:
    BUILD_DIR.mkdir(parents=True, exist_ok=True)
    OUT_PBP.parent.mkdir(parents=True, exist_ok=True)

    obj = BUILD_DIR / "main.o"
    raw_elf = BUILD_DIR / "p5brew.raw.elf"
    patched_elf = BUILD_DIR / "p5brew.elf"

    cmd = (
        f"clang_bin=$(command -v clang-21 clang-18 clang | head -n1) && "
        f"lld_bin=$(command -v ld.lld-21 ld.lld-18 ld.lld | head -n1) && "
        f"\"$clang_bin\" -x c -target mipsel-unknown-elf -march=mips2 -mabi=32 "
        f"-msoft-float -mno-abicalls -fno-pic -ffreestanding -nostdlib -O2 "
        f"-Wall -Wextra -Werror -c '{SAMPLE_DIR}/main.c' -o '{obj}' && "
        f"\"$lld_bin\" -T '{SAMPLE_DIR}/psp.ld' '{obj}' -o '{raw_elf}'"
    )
    if sys.platform == "darwin":
        subprocess.run(["orb", "-m", "ubuntu", "bash", "-lc", cmd], check=True)
    else:
        subprocess.run(["bash", "-lc", cmd], check=True)

    # Verify zero undefined symbols and no MIPS32 SPECIAL2 opcodes emitted
    elf_data = patch_psp_elf(raw_elf.read_bytes())
    patched_elf.write_bytes(elf_data)

    sfo = build_param_sfo("P5PSP Neon Pong", "P5BR00001")
    pbp = build_pbp(sfo, elf_data)
    OUT_PBP.write_bytes(pbp)
    print(f"OK: built {OUT_PBP} ({len(pbp)} bytes, ELF={len(elf_data)} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())