#!/usr/bin/env python3
"""Build nbt_live_data for QNX SDP 6.5.0 x86 and assemble installer/payload with SHA-256 manifest."""
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def find_qcc() -> str:
    qcc = shutil.which("qcc")
    if qcc:
        return qcc
    qnx_host = os.environ.get("QNX_HOST", "")
    if qnx_host:
        cand = Path(qnx_host) / "usr" / "bin" / "qcc"
        if cand.exists():
            return str(cand)
    raise SystemExit("qcc not found in PATH or $QNX_HOST/usr/bin")


def main() -> int:
    qcc = find_qcc()
    strip = shutil.which("ntox86-strip") or ""
    out_dir = ROOT / "build" / "qnx"
    out_dir.mkdir(parents=True, exist_ok=True)
    bin_path = out_dir / "nbt_live_data"

    cmd = [
        qcc,
        "-V4.4.2,gcc_ntox86_cpp",
        "-lang-c++",
        "-O2",
        "-Wall",
        "-D_QNX_SOURCE",
        "-I" + str(ROOT / "src"),
        str(ROOT / "src" / "daemon" / "nbt_live_data.cpp"),
        "-lsocket",
        "-lm",
        "-o",
        str(bin_path),
    ]
    print("+", " ".join(cmd), flush=True)
    subprocess.run(cmd, check=True)
    if strip:
        subprocess.run([strip, str(bin_path)], check=True)
    print(f"Built QNX binary: {bin_path} ({bin_path.stat().st_size} bytes)", flush=True)

    # Assemble installer/payload
    payload = ROOT / "installer" / "payload"
    if payload.exists():
        shutil.rmtree(payload)
    payload.mkdir(parents=True)

    files_to_pack = [
        (bin_path, "nbt_live_data", "0755"),
        (ROOT / "runtime" / "nbt_diag_start.sh", "nbt_diag_start.sh", "0755"),
        (ROOT / "runtime" / "nbt_diag_watchdog.sh", "nbt_diag_watchdog.sh", "0755"),
        (ROOT / "src" / "idrive" / "NbtLiveData.xml", "NbtLiveData.xml", "0644"),
    ]
    entries = []
    for src, dst_name, mode in files_to_pack:
        dst = payload / dst_name
        shutil.copy2(src, dst)
        entries.append({
            "name": dst_name,
            "mode": mode,
            "size": dst.stat().st_size,
            "sha256": sha256_file(dst),
        })

    manifest = {
        "app": "nbt-live-data",
        "version": time.strftime("%Y.%m.%d"),
        "install_dir": "/var/opt/hmi/data/rw/NbtLiveData",
        "http_port": 8090,
        "files": entries,
    }
    (payload / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(f"Assembled installer payload: {payload} ({len(entries)} files)", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
