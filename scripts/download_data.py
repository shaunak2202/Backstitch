#!/usr/bin/env python3
"""Download benchmark datasets into data/<name>/.

    python3 -I scripts/download_data.py sift10k sift1m [deep1m]

SIFT10K and SIFT1M come from the INRIA TEXMEX corpus. DEEP1M is the first
1,000,000 vectors of Deep1B (base.1B.fbin) fetched with an HTTP range request
(about 384 MB, not the 350 GB full file), plus the 10K public queries. Its
header is rewritten to say 1M rows. SIFT100K needs no download: tools take
--max-base 100000 over the SIFT1M base.

Standard library only. Each dataset goes into its own new directory; archives
are extracted with the tarfile 'data' filter, which refuses absolute paths,
links outside the target and device files.
"""
import argparse
import hashlib
import os
import shutil
import struct
import sys
import tarfile
import urllib.request

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
DATA = os.path.join(ROOT, "data")

TEXMEX = "ftp://ftp.irisa.fr/local/texmex/corpus/"
DEEP = "https://storage.yandexcloud.net/yandex-research/ann-datasets/DEEP/"
DEEP_ROWS = 1_000_000
DEEP_DIM = 96
MAX_BYTES = 2 * 1024**3  # CLAUDE.md rule 9: ask before anything over 2 GB


def fetch(url, dest, byte_range=None, expect_max=MAX_BYTES):
    req = urllib.request.Request(url)
    if byte_range:
        req.add_header("Range", "bytes=%d-%d" % byte_range)
    tmp = dest + ".part"
    with urllib.request.urlopen(req, timeout=60) as r, open(tmp, "wb") as f:
        total = r.headers.get("Content-Length")
        total = int(total) if total else None
        if total and total > expect_max:
            sys.exit("refusing to download %s: %d bytes is over the 2 GB limit" % (url, total))
        done = 0
        while True:
            chunk = r.read(1 << 20)
            if not chunk:
                break
            f.write(chunk)
            done += len(chunk)
            if done > expect_max:
                sys.exit("download of %s passed the 2 GB limit; aborted" % url)
            if total:
                print("\r  %s: %5.1f%%" % (os.path.basename(dest), 100.0 * done / total), end="", flush=True)
    print()
    os.replace(tmp, dest)
    return dest


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def texmex(name, archive, inner_dir, files):
    out = os.path.join(DATA, name)
    if all(os.path.exists(os.path.join(out, dst)) for dst in files.values()):
        print("%s: already present" % name)
        return
    dl = os.path.join(out, "download")
    os.makedirs(dl, exist_ok=True)
    tgz = fetch(TEXMEX + archive, os.path.join(dl, archive))
    print("  sha256 %s" % sha256(tgz))
    with tarfile.open(tgz) as t:
        t.extractall(dl, filter="data")
    for src, dst in files.items():
        shutil.move(os.path.join(dl, inner_dir, src), os.path.join(out, dst))
    shutil.rmtree(dl)
    print("%s: done -> %s" % (name, out))


def deep1m():
    out = os.path.join(DATA, "deep1m")
    base, query = os.path.join(out, "base.fbin"), os.path.join(out, "query.fbin")
    os.makedirs(out, exist_ok=True)
    nbytes = 8 + DEEP_ROWS * DEEP_DIM * 4
    if not (os.path.exists(base) and os.path.getsize(base) == nbytes):
        fetch(DEEP + "base.1B.fbin", base, byte_range=(0, nbytes - 1))
        with open(base, "r+b") as f:
            n, d = struct.unpack("<II", f.read(8))
            if d != DEEP_DIM:
                sys.exit("unexpected Deep1B dimension %d" % d)
            f.seek(0)
            f.write(struct.pack("<II", DEEP_ROWS, d))
        if os.path.getsize(base) != nbytes:
            sys.exit("deep1m base has the wrong size")
    if not os.path.exists(query):
        fetch(DEEP + "query.public.10K.fbin", query)
    print("deep1m: done -> %s" % out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("datasets", nargs="+", choices=["sift10k", "sift1m", "deep1m"])
    args = ap.parse_args()
    for ds in args.datasets:
        if ds == "sift10k":
            texmex("sift10k", "siftsmall.tar.gz", "siftsmall",
                   {"siftsmall_base.fvecs": "base.fvecs", "siftsmall_query.fvecs": "query.fvecs",
                    "siftsmall_groundtruth.ivecs": "groundtruth.ivecs"})
        elif ds == "sift1m":
            texmex("sift1m", "sift.tar.gz", "sift",
                   {"sift_base.fvecs": "base.fvecs", "sift_query.fvecs": "query.fvecs",
                    "sift_groundtruth.ivecs": "groundtruth.ivecs"})
        else:
            deep1m()


if __name__ == "__main__":
    main()
