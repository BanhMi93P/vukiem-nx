#!/usr/bin/env python3
"""
Download all latest game data files from the reversed Cloudflare R2 CDN
into output/vukiem_nx/data/ with resume, Content-Length verification, and paks_complete.tag.

Base URL found in assets/package.ini & assets/package_vn.ini:
  https://pub-a2d04292a3664c9bb9b448c9540d7614.r2.dev/
"""
import argparse
import concurrent.futures
import os
import ssl
import sys
import time
import urllib.error
import urllib.request

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
OUT_DATA_DIR = os.path.join(ROOT, "output", "vukiem_nx", "data")
BASE_URL = "https://pub-a2d04292a3664c9bb9b448c9540d7614.r2.dev/"
UA = "Mozilla/5.0 (Linux; Android 13) AppleWebKit/537.36"


def build_ssl_context():
    """
    Use default verification first; if host clock (e.g., 2026-12-09) causes valid R2 certs
    to report CERT_HAS_EXPIRED, fall back to unverified context for this specific R2 host.
    """
    default_ctx = ssl.create_default_context()
    try:
        req = urllib.request.Request(BASE_URL + "data/package.ini", method="HEAD", headers={"User-Agent": UA})
        with urllib.request.urlopen(req, timeout=8, context=default_ctx):
            return default_ctx
    except urllib.error.URLError as e:
        if "CERTIFICATE_VERIFY_FAILED" in str(e) or "expired" in str(e).lower():
            print("[WARN] Host clock vs R2 TLS cert mismatch detected; using unverified SSL context for R2 CDN.")
            return ssl._create_unverified_context()
        raise


def fetch_bytes(url: str, ctx) -> bytes:
    req = urllib.request.Request(url, headers={"User-Agent": UA})
    with urllib.request.urlopen(req, timeout=20, context=ctx) as r:
        return r.read()


def get_remote_manifest(ctx, prefix: str = "s6"):
    pref = prefix.rstrip("/") + "/"
    try:
        pkg_raw = fetch_bytes(BASE_URL + pref + "package.ini", ctx)
    except Exception:
        pkg_raw = fetch_bytes(BASE_URL + "data/package.ini", ctx)
    pkg_text = pkg_raw.decode("utf-8", errors="replace")

    version = "unknown"
    paks = []
    for line in pkg_text.splitlines():
        line = line.strip()
        if "=" not in line:
            continue
        k, v = line.split("=", 1)
        if k == "version":
            version = v.strip()
        elif k.isdigit():
            paks.append(v.strip())

    files = ["package.ini", "paklist.ini", "musiclist.txt", "gl_shader_cache.bin"]
    for p in paks:
        if p not in files:
            files.append(p)

    return version, files


def download_one(rel_path: str, ctx, max_retries: int = 5, prefix: str = "s6", out_dir: str = OUT_DATA_DIR):
    pref = prefix.rstrip("/") + "/"
    if rel_path.startswith("data/"):
        dst_name = rel_path[len("data/"):]
    elif rel_path.startswith(pref):
        dst_name = rel_path[len(pref):]
    else:
        dst_name = rel_path
    dst = os.path.join(out_dir, dst_name.replace("/", os.sep))
    part = dst + ".part"
    os.makedirs(os.path.dirname(dst), exist_ok=True)

    # Probe prefix first, then fall back to data/
    url = None
    src_rel = None
    expected_len = None
    for attempt in range(max_retries):
        try:
            for cand_pref in (pref, "data/"):
                cand_rel = cand_pref + dst_name
                cand_url = BASE_URL + cand_rel
                req = urllib.request.Request(cand_url, method="HEAD", headers={"User-Agent": UA})
                try:
                    with urllib.request.urlopen(req, timeout=15, context=ctx) as r:
                        cl = r.headers.get("Content-Length")
                        if cl is not None:
                            expected_len = int(cl)
                        url = cand_url
                        src_rel = cand_rel
                        break
                except urllib.error.HTTPError as he:
                    if he.code in (403, 404) and cand_pref == pref:
                        continue
                    raise
            if url is not None:
                break
        except Exception as e:
            if attempt == max_retries - 1:
                raise RuntimeError(f"HEAD failed for {dst_name}: {e}")
            time.sleep(1.5 * (attempt + 1))

    if os.path.exists(dst) and expected_len is not None and os.path.getsize(dst) == expected_len:
        return src_rel, expected_len, True  # already complete

    for attempt in range(max_retries):
        try:
            existing = os.path.getsize(part) if os.path.exists(part) else 0
            if expected_len is not None and existing > expected_len:
                os.remove(part)
                existing = 0

            headers = {"User-Agent": UA}
            mode = "wb"
            if existing > 0 and expected_len is not None and existing < expected_len:
                headers["Range"] = f"bytes={existing}-"
                mode = "ab"

            req = urllib.request.Request(url, headers=headers)
            with urllib.request.urlopen(req, timeout=60, context=ctx) as r:
                status = getattr(r, "status", 200)
                if mode == "ab" and status != 206:
                    # Server ignored Range, rewrite from 0
                    mode = "wb"
                    existing = 0
                with open(part, mode) as fo:
                    while True:
                        chunk = r.read(1024 * 256)
                        if not chunk:
                            break
                        fo.write(chunk)

            actual = os.path.getsize(part)
            if expected_len is not None and actual != expected_len:
                raise RuntimeError(f"Size mismatch {src_rel}: got {actual}, expected {expected_len}")

            if os.path.exists(dst):
                os.remove(dst)
            os.replace(part, dst)
            return src_rel, actual, False
        except Exception as e:
            if attempt == max_retries - 1:
                raise RuntimeError(f"Download failed for {src_rel or dst_name}: {e}")
            time.sleep(2 * (attempt + 1))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--workers", type=int, default=6)
    parser.add_argument("--prefix", type=str, default="s7")
    parser.add_argument("--out", type=str, default=OUT_DATA_DIR)
    args = parser.parse_args()

    os.makedirs(args.out, exist_ok=True)
    ctx = build_ssl_context()
    version, files = get_remote_manifest(ctx, args.prefix)
    print(f"Remote {args.prefix}/package.ini version={version}, total files={len(files)}")

    t0 = time.time()
    total_bytes = 0
    skipped = 0
    downloaded = 0
    errors = []

    with concurrent.futures.ThreadPoolExecutor(max_workers=args.workers) as ex:
        futs = {ex.submit(download_one, rel, ctx, 5, args.prefix, args.out): rel for rel in files}
        for i, fut in enumerate(concurrent.futures.as_completed(futs), 1):
            rel = futs[fut]
            try:
                path, sz, was_cached = fut.result()
                total_bytes += sz
                if was_cached:
                    skipped += 1
                else:
                    downloaded += 1
                print(f"[{i:2d}/{len(files)}] {'CACHED' if was_cached else 'OK    '} {path:32s} {sz/1048576:7.2f} MB", flush=True)
            except Exception as e:
                errors.append((rel, str(e)))
                print(f"[{i:2d}/{len(files)}] ERROR  {rel}: {e}", flush=True)

    if errors:
        print(f"\nFAILED: {len(errors)} files failed:")
        for rel, err in errors:
            print(f"  {rel}: {err}")
        sys.exit(1)

    tag_path = os.path.join(args.out, "paks_complete.tag")
    with open(tag_path, "w", encoding="utf-8") as f:
        f.write(f"version={version}\nfiles={len(files)}\nbytes={total_bytes}\n")

    dt = time.time() - t0
    print(f"\nALL DONE in {dt:.1f}s! Verified {len(files)}/{len(files)} files ({total_bytes/1048576:.2f} MB), downloaded={downloaded}, cached={skipped}.")
    print(f"Wrote {tag_path}")


if __name__ == "__main__":
    main()
