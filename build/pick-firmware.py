#!/usr/bin/env python3
"""Ambil hanya firmware yang memang diminta modul driver dari linux-firmware.

    pick-firmware.py REPO TAG GIT_URL LIST DEST

REPO    : direktori clone linux-firmware (sparse, dibuat bila belum ada)
LIST    : berkas berisi nama firmware (hasil `modinfo -F firmware`), satu per baris
DEST    : direktori tujuan (isi menjadi /lib/firmware)

Link yang didefinisikan di WHENCE ("Link: a -> b") ikut diselesaikan, dan
berkas lisensi untuk setiap folder vendor yang dipakai ikut disalin.
"""
import fnmatch
import os
import posixpath
import re
import shutil
import subprocess
import sys

repo, tag, url, listfile, dest = sys.argv[1:6]
commit = sys.argv[6] if len(sys.argv) > 6 else ""
SKIP_PREFIX = ("nvidia/",       # GSP NVIDIA sangat besar; nouveau dipakai hanya untuk GPU lama
               "ath11k/QCN9074/", "ath11k/IPQ", "ath12k/QCN9274/", "ath12k/IPQ")   # chip access point


def git(*a, **kw):
    return subprocess.run(["git", "-C", repo, *a], check=True, text=True,
                          stdout=subprocess.PIPE, **kw).stdout


stamp = os.path.join(repo, ".senja-tag")
want = commit or tag
if not (os.path.isdir(os.path.join(repo, ".git")) and open(stamp).read().strip() == want
        if os.path.exists(stamp) else False):
    shutil.rmtree(repo, ignore_errors=True)
    subprocess.run(["git", "clone", "-q", "--depth", "1", "--branch", tag,
                    "--filter=blob:none", "--no-checkout", url, repo], check=True)
    if commit:
        git("checkout", "-q", commit)
    open(stamp, "w").write(want + "\n")

files = set(git("ls-tree", "-r", "--name-only", "HEAD").split("\n")) - {""}
git("sparse-checkout", "set", "--no-cone", "/WHENCE")
git("checkout", "-q", "HEAD")
links = {}
for line in open(os.path.join(repo, "WHENCE"), encoding="utf-8", errors="replace"):
    m = re.match(r"^Link:\s*(\S+)\s*->\s*(\S+)", line)
    if m:
        links[m.group(1)] = posixpath.normpath(posixpath.join(posixpath.dirname(m.group(1)), m.group(2)))

def resolve(n):
    real, hops = n, 0
    while real in links and hops < 8:
        real, hops = links[real], hops + 1
    return real if real in files else None


allnames = files | set(links)
wanted = sorted({l.strip() for l in open(listfile) if l.strip()})
pick = {}            # nama di /lib/firmware -> path nyata di repo
missing = []
for name in wanted:
    if name.startswith(SKIP_PREFIX):
        continue
    names = [name]
    if any(c in name for c in "*?["):
        # "*" tidak melewati "/" (seperti permintaan firmware kernel: satu folder)
        names = sorted(n for n in allnames if fnmatch.fnmatch(n, name)
                       and n.count("/") == name.count("/") and not n.startswith(SKIP_PREFIX))
    for n in names:
        real = resolve(n)
        if real is None:
            # iwlwifi dkk. meminta API tertinggi (X-NN.ucode) yang mungkin belum ada
            # di linux-firmware: pakai versi tertinggi yang tersedia (<= NN)
            m = re.match(r"^(.*-)(\d+)(\.ucode)$", n)
            if m:
                pat = re.compile(re.escape(m.group(1)) + r"(\d+)" + re.escape(m.group(3)) + "$")
                cands = sorted(((int(x.group(1)), f) for f in allnames for x in [pat.match(f)]
                                if x and int(x.group(1)) <= int(m.group(2)) and resolve(f)), reverse=True)
                if cands:
                    n = cands[0][1]
                    real = resolve(n)
        if real is None:
            missing.append(n)
            continue
        pick[n] = real
        # iwlwifi AX210 ke atas juga butuh berkas .pnvm (tanpa nomor API)
        m = re.match(r"^(.*iwlwifi-[^/]*?)-\d+\.ucode$", n)
        if m and resolve(m.group(1) + ".pnvm"):
            pick[m.group(1) + ".pnvm"] = resolve(m.group(1) + ".pnvm")

def vendor(n):
    return n.split("/")[0] if "/" in n else re.split(r"[-_.]", n)[0]


vendors = sorted({vendor(n) for n in pick})
lic = sorted(f for f in files if "/" not in f and re.match(r"LICEN[CS]E", f)
             and any(v.lower() in f.lower() for v in vendors))
git("sparse-checkout", "set", "--no-cone", "/WHENCE", *("/" + p for p in sorted(set(pick.values()) | set(lic))))
git("checkout", "-q", "HEAD")

shutil.rmtree(dest, ignore_errors=True)
os.makedirs(dest)
total = 0
for n, real in pick.items():
    d = os.path.join(dest, n)
    os.makedirs(os.path.dirname(d), exist_ok=True)
    shutil.copyfile(os.path.join(repo, real), d)
    total += os.path.getsize(d)
for f in lic + ["WHENCE"]:
    shutil.copyfile(os.path.join(repo, f), os.path.join(dest, f))

print(f"  firmware: {len(pick)} berkas, {total / 1048576:.1f} MB "
      f"({', '.join(vendors)}); tidak ada di {tag}: {len(missing)}")
for n in missing[:12]:
    print(f"    (tidak ada) {n}")
for v in vendors:
    s = sum(os.path.getsize(os.path.join(dest, n)) for n in pick if vendor(n) == v)
    print(f"    {v:10s} {s / 1048576:6.1f} MB")
