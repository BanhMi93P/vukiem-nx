#!/usr/bin/env python3
"""
Decode logs/crash_*.log addresses (module + 0xoffset) against ELF symbols/sections
in output/vukiem_nx/libMyGame.so, libfmodM.so, and work/game_nx/vukiem_nx.elf.
"""
import os
import re
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
NM_EXE = r"C:\devkitPro\devkitA64\bin\aarch64-none-elf-nm.exe"


def load_elf_syms(elf_path):
    if not os.path.exists(elf_path) or not os.path.exists(NM_EXE):
        return []
    out = subprocess.check_output([NM_EXE, "-n", elf_path], text=True, errors="replace")
    syms = []
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 3:
            try:
                addr = int(parts[0], 16)
                syms.append((addr, parts[2]))
            except ValueError:
                pass
    return syms


def find_nearest(syms, offset):
    best = None
    for addr, name in syms:
        if addr <= offset:
            best = (addr, name)
        else:
            break
    if best:
        return f"{best[1]} + 0x{offset - best[0]:x}"
    return f"0x{offset:x}"


def main():
    if len(sys.argv) < 2:
        print("Usage: python tools/crash_decode.py <path/to/crash_*.log>")
        sys.exit(1)

    log_path = sys.argv[1]
    with open(log_path, "r", encoding="utf-8", errors="replace") as f:
        txt = f.read()

    nro_syms = load_elf_syms(os.path.join(ROOT, "work", "game_nx", "vukiem_nx.elf"))
    pat = re.compile(r"(vukiem_nx\.nro|libMyGame\.so|libfmodM\.so)\s*\+\s*0x([0-9a-fA-F]+)")
    for line in txt.splitlines():
        m = pat.search(line)
        if m:
            mod, off_hex = m.group(1), m.group(2)
            off = int(off_hex, 16)
            if mod == "vukiem_nx.nro" and nro_syms:
                sym = find_nearest(nro_syms, off)
                print(f"{line}   <-- [{sym}]")
            else:
                print(line)
        else:
            print(line)


if __name__ == "__main__":
    main()
