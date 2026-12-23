#!/usr/bin/env python3
"""
Stage loose files from VuKiemOff_1.32.apk into output/vukiem_nx/ without copying the APK itself.
Preserves saves/, logs/, debug.cfg, controls.ini, data/ (downloaded paks), and *.nro on re-runs.
Also generates assets/vapk_index.txt and work/game_nx/icon.jpg (256x256 baseline JPEG).
"""
import os
import shutil
import zipfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
APK_PATH = os.path.join(ROOT, "VuKiemOff_1.32.apk")
OUT_DIR = os.path.join(ROOT, "output", "vukiem_nx")
ICON_OUT = os.path.join(ROOT, "work", "game_nx", "icon.jpg")


def make_icon_jpg(z: zipfile.ZipFile):
    os.makedirs(os.path.dirname(ICON_OUT), exist_ok=True)
    # Try to find a square PNG/icon in APK
    candidates = [n for n in z.namelist() if n.endswith(".png") and ("icon" in n.lower() or "avatar/0.png" in n or "HelloWorld.png" in n or "64x64.png" in n)]
    # Check res/ mipmap or png files too
    res_pngs = [n for n in z.namelist() if n.startswith("res/") and n.endswith(".png")]
    best_data = None
    best_size = 0
    for n in res_pngs + candidates:
        info = z.getinfo(n)
        if info.file_size > best_size:
            best_size = info.file_size
            best_data = z.read(n)

    try:
        from PIL import Image
        import io
        if best_data:
            im = Image.open(io.BytesIO(best_data)).convert("RGB")
            im = im.resize((256, 256), Image.Resampling.LANCZOS)
            im.save(ICON_OUT, format="JPEG", quality=92, progressive=False, optimize=False)
            print(f"Generated 256x256 baseline JPEG icon: {ICON_OUT}")
            return
    except Exception as e:
        print(f"Pillow icon conversion skipped ({e}), trying fallback")

    # Fallback: copy ref icon or write minimal valid 256x256 JPEG via pure python?
    # Check if PIL wasn't installed; try tkinter or matplotlib or minimal fallback
    ref_icon = r"G:\!Project\!port\9dragons\work\game_nx\icon.jpg"
    if not os.path.exists(ICON_OUT) and os.path.exists(ref_icon):
        shutil.copy2(ref_icon, ICON_OUT)
        print(f"Copied fallback baseline icon to {ICON_OUT}")


def main():
    if not os.path.exists(APK_PATH):
        raise FileNotFoundError(f"APK not found: {APK_PATH}")

    os.makedirs(OUT_DIR, exist_ok=True)
    os.makedirs(os.path.join(OUT_DIR, "saves"), exist_ok=True)
    os.makedirs(os.path.join(OUT_DIR, "logs"), exist_ok=True)
    os.makedirs(os.path.join(OUT_DIR, "data"), exist_ok=True)
    os.makedirs(os.path.join(OUT_DIR, "server_data", "pak"), exist_ok=True)

    extracted_assets = 0
    vapk_entries = []

    with zipfile.ZipFile(APK_PATH, "r") as z:
        # 1. Extract .so binaries
        for src, dst in [
            ("lib/arm64-v8a/libMyGame.so", os.path.join(OUT_DIR, "libMyGame.so")),
            ("lib/arm64-v8a/libfmodM.so", os.path.join(OUT_DIR, "libfmodM.so")),
        ]:
            with z.open(src) as fi, open(dst, "wb") as fo:
                shutil.copyfileobj(fi, fo)
            print(f"Extracted {dst} ({os.path.getsize(dst):,} B)")

        # 2. Extract signing cert if present
        certs = [n for n in z.namelist() if n.startswith("META-INF/") and (n.endswith(".RSA") or n.endswith(".DSA") or n.endswith(".EC"))]
        if certs:
            cert_dst = os.path.join(OUT_DIR, "CERT.RSA")
            with z.open(certs[0]) as fi, open(cert_dst, "wb") as fo:
                shutil.copyfileobj(fi, fo)
            print(f"Extracted {certs[0]} -> {cert_dst} ({os.path.getsize(cert_dst):,} B)")

        # 3. Extract all assets/* as loose files
        for info in z.infolist():
            if not info.filename.startswith("assets/") or info.is_dir():
                continue
            rel = info.filename[len("assets/"):]
            if not rel:
                continue
            # Windows cannot create files with '?' or ':' etc., though Android assets normally don't
            dst = os.path.join(OUT_DIR, "assets", rel.replace("/", os.sep))
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            with z.open(info) as fi, open(dst, "wb") as fo:
                shutil.copyfileobj(fi, fo)
            extracted_assets += 1
            vapk_entries.append((rel, info.file_size))

        # 4. Mirror assets/server_data/pak/* -> server_data/pak/*
        src_srv_pak = os.path.join(OUT_DIR, "assets", "server_data", "pak")
        dst_srv_pak = os.path.join(OUT_DIR, "server_data", "pak")
        if os.path.isdir(src_srv_pak):
            for fn in os.listdir(src_srv_pak):
                s = os.path.join(src_srv_pak, fn)
                d = os.path.join(dst_srv_pak, fn)
                if os.path.isfile(s):
                    shutil.copy2(s, d)

        # 5. Also mirror assets/jx50ai -> saves/jx50ai if saves/jx50ai doesn't exist yet
        src_ai = os.path.join(OUT_DIR, "assets", "jx50ai")
        dst_ai = os.path.join(OUT_DIR, "saves", "jx50ai")
        if os.path.isdir(src_ai) and not os.path.exists(dst_ai):
            shutil.copytree(src_ai, dst_ai)

        # 6. Icon for NRO
        make_icon_jpg(z)

    # Write assets/vapk_index.txt (size<TAB>rel_path per line)
    idx_path = os.path.join(OUT_DIR, "assets", "vapk_index.txt")
    with open(idx_path, "w", encoding="utf-8") as f:
        for rel, sz in sorted(vapk_entries):
            f.write(f"{sz}\t{rel}\n")

    print(f"Staged {extracted_assets} loose asset files into {os.path.join(OUT_DIR, 'assets')}")
    print(f"Wrote {idx_path} ({len(vapk_entries)} entries)")


if __name__ == "__main__":
    main()
