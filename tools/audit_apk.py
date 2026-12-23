#!/usr/bin/env python3
"""
Audit VuKiemOff_1.32.apk:
  - ELF64 PT_LOAD VA spans & UNDEF/DEF symbols for libMyGame.so and libfmodM.so
  - Cross-reference against 9dragons reference shims (read-only)
  - Extract Cocos2d-x JNI class/method references from libMyGame.so and classes.dex
  - Check APK Sig Block 42 / CERT.RSA / fork / execl references
Outputs:
  temp/symbol_matrix.md
  temp/jni_audit.txt
"""
import os
import re
import struct
import zipfile
from collections import defaultdict

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
APK_PATH = os.path.join(ROOT, "VuKiemOff_1.32.apk")
REF_SRC = r"G:\!Project\!port\9dragons\work\game_nx\source"
TEMP_DIR = os.path.join(ROOT, "temp")


def parse_elf64(data: bytes):
    e_phoff, e_shoff = struct.unpack_from("<QQ", data, 32)
    e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHHHH", data, 54)

    min_va = None
    max_va = 0
    has_tls = False
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = struct.unpack_from("<IIQQQQQQ", data, off)
        if p_type == 1:  # PT_LOAD
            if min_va is None or p_vaddr < min_va:
                min_va = p_vaddr
            if p_vaddr + p_memsz > max_va:
                max_va = p_vaddr + p_memsz
        elif p_type == 7:
            has_tls = True

    shstr_off = struct.unpack_from("<Q", data, e_shoff + e_shstrndx * e_shentsize + 24)[0]
    sections = {}
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size, sh_link, sh_info, sh_addralign, sh_entsize = struct.unpack_from("<IIQQQQIIQQ", data, off)
        end = data.find(b"\x00", shstr_off + sh_name)
        name = data[shstr_off + sh_name:end].decode("ascii", errors="replace")
        sections[name] = (sh_offset, sh_size, sh_entsize)

    needed = []
    if ".dynamic" in sections and ".dynstr" in sections:
        dyn_off, dyn_sz, _ = sections[".dynamic"]
        str_off, _, _ = sections[".dynstr"]
        for o in range(dyn_off, dyn_off + dyn_sz, 16):
            d_tag, d_val = struct.unpack_from("<qQ", data, o)
            if d_tag == 0:
                break
            if d_tag == 1:
                e = data.find(b"\x00", str_off + d_val)
                needed.append(data[str_off + d_val:e].decode("ascii", errors="replace"))

    undef, defs = set(), set()
    sym_off, sym_sz, entsz = sections[".dynsym"]
    str_off, _, _ = sections[".dynstr"]
    for o in range(sym_off, sym_off + sym_sz, entsz or 24):
        st_name, st_info, st_other, st_shndx, st_value, st_size = struct.unpack_from("<IBBHQQ", data, o)
        e = data.find(b"\x00", str_off + st_name)
        sname = data[str_off + st_name:e].decode("ascii", errors="replace")
        if not sname:
            continue
        if st_shndx == 0:
            undef.add(sname)
        else:
            defs.add(sname)

    return {
        "min_va": min_va or 0,
        "max_va": max_va,
        "va_span_mb": (max_va - (min_va or 0)) / (1024.0 * 1024.0),
        "has_tls": has_tls,
        "needed": needed,
        "undef": undef,
        "defs": defs,
    }


def load_ref_syms():
    syms = set()
    if not os.path.isdir(REF_SRC):
        return syms
    for fn in ["imports.c", "unity_imports.c", "nd_imports.c", "sd2_imports.c", "imports_audio.inc", "libc_shim.c"]:
        p = os.path.join(REF_SRC, fn)
        if os.path.exists(p):
            with open(p, "r", encoding="utf-8", errors="ignore") as f:
                for m in re.findall(r'"([A-Za-z0-9_]+)"', f.read()):
                    syms.add(m)
    return syms


def categorize(sym: str) -> str:
    if sym.startswith("gl") or sym.startswith("egl"):
        return "GL / EGL"
    if sym.startswith("AAsset"):
        return "Android AAssetManager"
    if sym.startswith("SL_IID_") or sym == "slCreateEngine":
        return "OpenSL ES"
    if sym.startswith("pthread_") or sym.startswith("sem_"):
        return "Pthread / Sync"
    if sym in {
        "socket", "connect", "bind", "listen", "accept", "send", "recv",
        "sendto", "recvfrom", "select", "poll", "setsockopt", "getsockopt",
        "getsockname", "getpeername", "shutdown", "getaddrinfo", "freeaddrinfo",
        "gai_strerror", "getnameinfo", "gethostbyname", "gethostname",
        "inet_addr", "inet_ntoa", "inet_ntop", "inet_pton", "if_nametoindex", "socketpair"
    }:
        return "Socket / Network"
    if sym.startswith("dl") and sym in {"dlopen", "dlsym", "dlclose", "dlerror", "dl_iterate_phdr"}:
        return "Dynamic Linker"
    if sym.startswith("__android"):
        return "Android Log"
    return "Libc / Math / POSIX"


def main():
    os.makedirs(TEMP_DIR, exist_ok=True)
    ref_syms = load_ref_syms()

    with zipfile.ZipFile(APK_PATH, "r") as z:
        mg = z.read("lib/arm64-v8a/libMyGame.so")
        fm = z.read("lib/arm64-v8a/libfmodM.so")
        dex = z.read("classes.dex")
        certs = [n for n in z.namelist() if n.startswith("META-INF/") and (n.endswith(".RSA") or n.endswith(".DSA") or n.endswith(".EC"))]

    info_mg = parse_elf64(mg)
    info_fm = parse_elf64(fm)
    all_undef = info_mg["undef"] | info_fm["undef"]

    grouped = defaultdict(list)
    for s in sorted(all_undef):
        grouped[categorize(s)].append(s)

    non_gl = {s for s in all_undef if categorize(s) != "GL / EGL"}
    missing_vs_ref = sorted(non_gl - ref_syms)

    # Write temp/symbol_matrix.md
    sym_md = os.path.join(TEMP_DIR, "symbol_matrix.md")
    with open(sym_md, "w", encoding="utf-8") as f:
        f.write("# VuKiemOff_1.32.apk — Symbol & ELF64 Matrix\n\n")
        f.write("## ELF64 Modules (`arm64-v8a`)\n\n")
        f.write("| Module | File Size | VA Span | PT_TLS | DT_NEEDED | UNDEF | DEF |\n")
        f.write("|---|---:|---:|---|---|---:|---:|\n")
        f.write(f"| `libMyGame.so` | {len(mg):,} B | {info_mg['va_span_mb']:.2f} MB | {info_mg['has_tls']} | {', '.join(info_mg['needed'])} | {len(info_mg['undef'])} | {len(info_mg['defs'])} |\n")
        f.write(f"| `libfmodM.so` | {len(fm):,} B | {info_fm['va_span_mb']:.2f} MB | {info_fm['has_tls']} | {', '.join(info_fm['needed'])} | {len(info_fm['undef'])} | {len(info_fm['defs'])} |\n\n")
        f.write(f"**Total unique UNDEF**: {len(all_undef)} (`GL/EGL`: {len(grouped['GL / EGL'])}, `non-GL`: {len(non_gl)})\n")
        f.write(f"**Ref coverage (non-GL)**: {len(non_gl) - len(missing_vs_ref)}/{len(non_gl)}\n\n")
        f.write("## Missing non-GL vs 9dragons reference (34)\n\n")
        f.write(", ".join(f"`{s}`" for s in missing_vs_ref) + "\n\n")
        f.write("## All UNDEF Symbols by Category\n\n")
        for cat in sorted(grouped.keys()):
            syms = grouped[cat]
            f.write(f"### {cat} ({len(syms)})\n\n")
            f.write(", ".join(f"`{s}`" for s in syms) + "\n\n")

    # Write temp/jni_audit.txt
    jni_txt = os.path.join(TEMP_DIR, "jni_audit.txt")
    with open(jni_txt, "w", encoding="utf-8") as f:
        f.write("=== EXPORTED JNI SYMBOLS (libMyGame.so) ===\n")
        for s in sorted(info_mg["defs"]):
            f.write(f"  {s}\n")
        f.write("\n=== EXPORTED SYMBOLS (libfmodM.so) ===\n")
        for s in sorted(info_fm["defs"]):
            f.write(f"  {s}\n")
        f.write(f"\n=== META-INF CERTS IN APK ===\n  {certs}\n")

        f.write("\n=== COCOS / ANDROID JNI STRINGS IN libMyGame.so ===\n")
        mg_strs = sorted(set(s.decode("ascii", "ignore") for s in re.findall(rb"[ -~]{4,}", mg)))
        for s in mg_strs:
            if any(k in s for k in [
                "org/cocos2dx/", "Cocos2dx", "android/content/pm", "PackageManager",
                "Signature", "getPackageName", "getAssets", "APK Sig", "CERT.RSA",
                "verify_sig", "api_sync", "openIMEKeyboard", "closeIMEKeyboard",
                "getCocos2dx", "libfmodM", "FMOD_System_Create", "data/paks_complete"
            ]):
                f.write(f"  {s}\n")

        f.write("\n=== FORK / EXECL / SYSTEM CONTEXT IN libMyGame.so & libfmodM.so ===\n")
        for label, buf in [("libMyGame.so", mg), ("libfmodM.so", fm)]:
            for pat in [rb"fork", rb"execl", rb"system", rb"APK Sig Block 42", rb"CERT\.RSA"]:
                for m in re.finditer(pat, buf):
                    pos = m.start()
                    chunk = buf[max(0, pos - 120):min(len(buf), pos + 160)]
                    near = [x.decode("ascii", "ignore") for x in re.findall(rb"[ -~]{4,}", chunk)]
                    f.write(f"  [{label} {pat.decode()} @{hex(pos)}]: {near}\n")

        f.write("\n=== DEX COCOS2DX METHOD SIGNATURES ===\n")
        dex_strs = sorted(set(s.decode("ascii", "ignore") for s in re.findall(rb"[ -~]{4,}", dex)))
        for s in dex_strs:
            if "org/cocos2dx/" in s or s.startswith("native") or "Cocos2dx" in s:
                if len(s) < 160:
                    f.write(f"  {s}\n")

    print(f"Audit complete: {sym_md} and {jni_txt}")
    print(f"libMyGame.so span={info_mg['va_span_mb']:.2f} MB, libfmodM.so span={info_fm['va_span_mb']:.2f} MB")
    print(f"UNDEF total={len(all_undef)}, non-GL={len(non_gl)}, missing_vs_ref={len(missing_vs_ref)}")
    print(f"Certs in APK: {certs}")


if __name__ == "__main__":
    main()
