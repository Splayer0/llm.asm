"""Pack the bare-metal mbedTLS blob (static ELF64 linked with --emit-relocs)
into a relocatable flat binary + fixup table, matching the m3/m3_blob.py
contract.

usage: tls_blob.py MBEDTLS.elf OUT.bin

Output format (identical 64-byte header layout to m3/m3_blob.py):
  [0..8)   magic       = b"BMTLS001"
  [8..16)  file_end    = loadable image bytes (PT_LOAD span, gaps zeroed)
  [16..24) mem_end     = total runtime memory bytes (4 KiB page-aligned, incl. .bss)
  [24..32) entry_off   = e_entry - link_base (tls_client_run)
  [32..40) fixup_count = number of (offset, width) qword pairs appended after image
  [40..48) link_base   = page-aligned base vaddr from link time
  [48..64) reserved    = 0

Followed by:
  - file_end bytes of loadable image
  - fixup_count * 16 bytes of <QQ (offset_from_base, width_bytes)

Strict safety checks:
  - Refuses PT_INTERP or PT_DYNAMIC (must be fully static, -nostdlib)
  - Refuses ANY undefined symbol (SHN_UNDEF) in SHT_SYMTAB so missing libc
    or platform symbols can never silently produce a broken blob
  - Refuses any unsupported relocation type in allocated sections
  - Refuses any fixup outside the stored loadable image
"""
import struct
import sys

R_X86_64_NONE = 0
R_X86_64_64 = 1
R_X86_64_32 = 10
R_X86_64_32S = 11
# PC-relative / GOT-relaxed relocations already resolved to relative offsets by static ld
PC_REL = {
    R_X86_64_NONE,
    2,   # R_X86_64_PC32
    4,   # R_X86_64_PLT32
    9,   # R_X86_64_GOTPCREL
    24,  # R_X86_64_PC64
    26,  # R_X86_64_GOTPC32
    41,  # R_X86_64_GOTPCRELX
    42,  # R_X86_64_REX_GOTPCRELX
}

PT_LOAD, PT_DYNAMIC, PT_INTERP = 1, 2, 3
SHT_SYMTAB, SHT_STRTAB, SHT_RELA = 2, 3, 4
SHF_ALLOC = 2
SHN_UNDEF = 0
SHN_ABS = 0xFFF1


def read_cstr(buf, off):
    end = buf.find(b"\0", off)
    if end == -1:
        return ""
    return buf[off:end].decode("utf-8", errors="replace")


def main():
    if len(sys.argv) != 3:
        sys.exit("usage: tls_blob.py MBEDTLS.elf OUT.bin")

    elf = open(sys.argv[1], "rb").read()
    if elf[:4] != b"\x7fELF" or elf[4] != 2 or struct.unpack_from("<H", elf, 18)[0] != 62:
        sys.exit("error: not an ELF64 x86-64 file")

    e_entry, e_phoff, e_shoff = struct.unpack_from("<QQQ", elf, 24)
    e_phentsize, e_phnum, e_shentsize, e_shnum = struct.unpack_from("<HHHH", elf, 54)

    loads = []
    for i in range(e_phnum):
        p_type, _fl, p_off, p_vaddr, _pa, p_filesz, p_memsz, _al = struct.unpack_from(
            "<IIQQQQQQ", elf, e_phoff + i * e_phentsize
        )
        if p_type in (PT_INTERP, PT_DYNAMIC):
            sys.exit("error: blob requires a dynamic loader (PT_INTERP / PT_DYNAMIC present)")
        if p_type == PT_LOAD:
            loads.append((p_off, p_vaddr, p_filesz, p_memsz))

    if not loads:
        sys.exit("error: no PT_LOAD segments found")

    base = min(v for _, v, _, _ in loads) & ~0xFFF
    file_end = max(v + f for _, v, f, _ in loads) - base
    mem_end = (max(v + m for _, v, _, m in loads) - base + 0xFFF) & ~0xFFF

    if not (base <= e_entry < base + file_end):
        sys.exit(f"error: entry point {e_entry:#x} is outside PT_LOAD image [{base:#x}, {base + file_end:#x})")

    secs = [
        struct.unpack_from("<IIQQQQIIQQ", elf, e_shoff + i * e_shentsize)
        for i in range(e_shnum)
    ]

    # Strict check: refuse ANY undefined symbols in SHT_SYMTAB.
    undef_syms = []
    for (_n, sh_type, _f, _a, sh_off, sh_size, sh_link, _sh_info, _al, sh_entsize) in secs:
        if sh_type != SHT_SYMTAB:
            continue
        strtab_off = secs[sh_link][4]
        stride = sh_entsize or 24
        count = sh_size // stride
        for idx in range(1, count):  # skip STN_UNDEF (index 0)
            st_name, st_info, _st_other, st_shndx, _st_val, _st_size = struct.unpack_from(
                "<IBBHQQ", elf, sh_off + idx * stride
            )
            if st_shndx == SHN_UNDEF:
                sym_name = read_cstr(elf, strtab_off + st_name)
                if sym_name:
                    undef_syms.append(sym_name)

    if undef_syms:
        uniq = sorted(set(undef_syms))
        sys.exit(
            f"error: refusing to pack blob with {len(uniq)} undefined symbol(s): "
            + ", ".join(uniq[:20])
            + (" ..." if len(uniq) > 20 else "")
        )

    image = bytearray(file_end)
    for off, vaddr, size, _ in loads:
        image[vaddr - base:vaddr - base + size] = elf[off:off + size]

    fixups = []
    seen_offs = set()
    for (_n, sh_type, _f, _a, sh_off, sh_size, sh_link, sh_info, _al, _es) in secs:
        if sh_type != SHT_RELA:
            continue
        target = secs[sh_info]
        if not (target[2] & SHF_ALLOC):
            continue
        symtab = secs[sh_link]
        strtab_off = secs[symtab[6]][4]
        for j in range(sh_size // 24):
            r_off, r_info, _add = struct.unpack_from("<QQq", elf, sh_off + j * 24)
            kind, sym = r_info & 0xFFFFFFFF, r_info >> 32
            if kind in PC_REL:
                continue
            if kind not in (R_X86_64_64, R_X86_64_32, R_X86_64_32S):
                sys.exit(f"error: unsupported relocation type {kind} at {r_off:#x}")
            st_name, _st_info, _st_other, st_shndx = struct.unpack_from(
                "<IBBH", elf, symtab[4] + sym * 24
            )
            if st_shndx == SHN_UNDEF:
                sym_name = read_cstr(elf, strtab_off + st_name)
                sys.exit(f"error: relocation at {r_off:#x} references undefined symbol '{sym_name}'")
            if st_shndx == SHN_ABS:
                continue
            if not (base <= r_off < base + file_end):
                sys.exit(f"error: fixup outside stored image at {r_off:#x}")
            rel_off = r_off - base
            if rel_off in seen_offs:
                sys.exit(f"error: duplicate fixup at offset {rel_off:#x}")
            seen_offs.add(rel_off)
            fixups.append((rel_off, 8 if kind == R_X86_64_64 else 4))

    fixups.sort()
    hdr = struct.pack(
        "<8sQQQQQ", b"BMTLS001", file_end, mem_end, e_entry - base, len(fixups), base
    ).ljust(64, b"\0")
    out = hdr + bytes(image) + b"".join(struct.pack("<QQ", o, w) for o, w in fixups)
    open(sys.argv[2], "wb").write(out)

    w4 = sum(1 for _, w in fixups if w == 4)
    w8 = len(fixups) - w4
    print(
        f"remote-tls blob: link base {base:#x}, image {file_end} B, memory {mem_end} B, "
        f"entry +{e_entry - base:#x}, fixups {len(fixups)} ({w8} 64-bit, {w4} 32-bit), "
        f"file {len(out)} B"
    )


if __name__ == "__main__":
    main()
