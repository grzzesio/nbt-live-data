#!/usr/bin/env python3
"""Build nbt_live_data + iDrive HMI plugin/loader for QNX SDP 6.5.0 x86 and assemble installer/payload."""
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# The only functions libNbtLiveData.so may import (all present in libc.so.3 loaded by HmiMain3D)
LOADER_IMPORTS = {"access", "close", "dlopen", "dlsym", "fsync", "open", "sync"}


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


def find_tool(name: str) -> str:
    t = shutil.which(name)
    if t:
        return t
    qnx_host = os.environ.get("QNX_HOST", "")
    if qnx_host:
        cand = Path(qnx_host) / "usr" / "bin" / name
        if cand.exists():
            return str(cand)
    raise SystemExit(f"{name} not found in PATH or $QNX_HOST/usr/bin")


def find_hmi_libs() -> Path:
    env_dir = os.environ.get("NBT_HMI_LIBS", "")
    candidates = [Path(env_dir)] if env_dir else []
    candidates.append(ROOT / "local" / "hmi-libs")
    for cand in candidates:
        if (cand / "libAppFramework.A.so").exists() and (cand / "libCoreFramework.A.so").exists():
            return cand
    raise SystemExit(
        "hmi-libs (libAppFramework.A.so, libCoreFramework.A.so) not found; "
        "set NBT_HMI_LIBS or place them in local/hmi-libs"
    )


def check_loader(path: Path) -> None:
    """Verify libNbtLiveData.so has zero NEEDED entries and imports only LOADER_IMPORTS."""
    readelf = find_tool("ntox86-readelf")
    nm = find_tool("ntox86-nm")
    dynamic = subprocess.run(
        [readelf, "-d", str(path)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=True
    ).stdout.decode("utf-8", errors="replace")
    if "(NEEDED)" in dynamic:
        raise SystemExit(f"{path} names a library (NEEDED):\n{dynamic}")
    symbols = subprocess.run(
        [nm, "-D", str(path)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=True
    ).stdout.decode("utf-8", errors="replace").splitlines()
    imports = {line.split()[-1] for line in symbols if line.split()[:1] == ["U"]}
    extra = sorted(imports - LOADER_IMPORTS)
    if extra:
        raise SystemExit(f"{path} imports unexpected symbol(s): {', '.join(extra)}")
    print(f"Loader check passed: {path.name} (0 NEEDED, imports={sorted(imports)})", flush=True)


def run_cmd(cmd, cwd=None) -> None:
    print("+", " ".join(str(c) for c in cmd), flush=True)
    subprocess.run([str(c) for c in cmd], cwd=str(cwd) if cwd else None, check=True)


def main() -> int:
    qcc = find_qcc()
    strip = shutil.which("ntox86-strip") or ""
    hmi_libs = find_hmi_libs()

    out_dir = ROOT / "build" / "qnx"
    out_dir.mkdir(parents=True, exist_ok=True)
    idrive_dir = ROOT / "src" / "idrive"
    res_dir = out_dir / "idrive_res"

    # 1. Build daemon binary (nbt_live_data)
    bin_path = out_dir / "nbt_live_data"
    run_cmd([
        qcc, "-V4.4.2,gcc_ntox86_cpp", "-lang-c++", "-O2", "-Wall", "-D_QNX_SOURCE",
        "-I" + str(ROOT / "src"),
        str(ROOT / "src" / "daemon" / "nbt_live_data.cpp"),
        "-lsocket", "-lm", "-o", str(bin_path),
    ])
    if strip:
        run_cmd([strip, str(bin_path)])
    print(f"Built QNX daemon: {bin_path} ({bin_path.stat().st_size} bytes)", flush=True)

    # 2. Build isolated main iDrive HMI plugin (libNbtLiveDataMain.so) — unstripped to match nbt-aacp
    main_so = out_dir / "libNbtLiveDataMain.so"
    run_cmd([
        qcc, "-V4.4.2,gcc_ntox86_cpp-ne", "-O2", "-Wall", "-Wextra",
        "-shared", "-fPIC", "-fno-exceptions", "-fno-rtti", "-Wl,-z,defs",
        "diag_entry_plugin.cpp", "-o", str(main_so),
        "-L" + hmi_libs.as_posix(), "-lAppFramework.A", "-lCoreFramework.A",
    ], cwd=idrive_dir)
    print(f"Built QNX HMI plugin: {main_so} ({main_so.stat().st_size} bytes)", flush=True)

    # 3. Build anti-bootloop loader (libNbtLiveData.so) — pure C, -nostdlib, 0 NEEDED
    loader_so = out_dir / "libNbtLiveData.so"
    run_cmd([
        qcc, "-V4.4.2,gcc_ntox86", "-O2", "-Wall", "-Wextra",
        "-shared", "-fPIC", "-nostdlib",
        "diag_loader.c", "-o", str(loader_so),
    ], cwd=idrive_dir)
    check_loader(loader_so)
    print(f"Built QNX HMI loader: {loader_so} ({loader_so.stat().st_size} bytes)", flush=True)

    # 4. Generate & validate RHMI resources (XML, manifest, texts zip, images zip)
    run_cmd([sys.executable, str(idrive_dir / "make_diag_resources.py"), str(res_dir)])

    # 5. Assemble installer/payload
    payload = ROOT / "installer" / "payload"
    if payload.exists():
        shutil.rmtree(payload)
    payload.mkdir(parents=True)

    # Upload app files first, plugin files last so HMI never sees a half-written plugin
    files_to_pack = [
        (bin_path, "nbt_live_data", "app", "0755"),
        (ROOT / "runtime" / "nbt_diag_start.sh", "nbt_diag_start.sh", "app", "0755"),
        (ROOT / "runtime" / "nbt_diag_watchdog.sh", "nbt_diag_watchdog.sh", "app", "0755"),
        (main_so, "libNbtLiveDataMain.so", "app", "0755"),
        (res_dir / "NbtLiveData.xml", "NbtLiveData.xml", "app", "0644"),
        (res_dir / "NbtLiveData_ALL_Texts.zip", "NbtLiveData_ALL_Texts.zip", "app", "0644"),
        (res_dir / "NbtLiveData_ALL_Images.zip", "NbtLiveData_ALL_Images.zip", "app", "0644"),
        (loader_so, "libNbtLiveData.so", "plugin", "0755"),
        (res_dir / "NbtLiveData.manifest", "NbtLiveData.manifest", "plugin", "0644"),
    ]
    entries = []
    for src, dst_name, target, mode in files_to_pack:
        dst = payload / dst_name
        shutil.copy2(src, dst)
        entries.append({
            "name": dst_name,
            "target": target,
            "mode": mode,
            "size": dst.stat().st_size,
            "sha256": sha256_file(dst),
        })

    manifest = {
        "app": "nbt-live-data",
        "version": time.strftime("%Y.%m.%d"),
        "install_dir": "/var/opt/hmi/data/rw/NbtLiveData",
        "plugin_dir": "/var/opt/hmi/data/rw/Plugins/NbtLiveData",
        "http_port": 8090,
        "files": entries,
    }
    (payload / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(f"Assembled installer payload: {payload} ({len(entries)} files)", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
