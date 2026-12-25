#!/usr/bin/env python3
"""Safe one-click installer for BMW NBT Live Data & Diagnostics (SSH/ENET -> /var/opt/hmi/data/rw/NbtLiveData)."""
import argparse
import hashlib
import json
import os
import sys
import threading
import webbrowser
from pathlib import Path

try:
    import paramiko
except ImportError:
    paramiko = None

APP_DIR = "/var/opt/hmi/data/rw/NbtLiveData"
PLUGIN_DIR = "/var/opt/hmi/data/rw/Plugins/NbtLiveData"
HTTP_PORT = 8090


def payload_dir() -> Path:
    base = Path(getattr(sys, "_MEIPASS", Path(__file__).resolve().parent))
    return base / "payload"


def load_manifest():
    p = payload_dir()
    mf = p / "manifest.json"
    if not mf.exists():
        raise RuntimeError(f"Brak manifest.json w {p}")
    data = json.loads(mf.read_text(encoding="utf-8"))
    for f in data["files"]:
        fp = p / f["name"]
        if not fp.exists():
            raise RuntimeError(f"Brak pliku w paczce: {f['name']}")
        h = hashlib.sha256(fp.read_bytes()).hexdigest()
        if h != f["sha256"]:
            raise RuntimeError(f"Bledna suma SHA-256 dla {f['name']}")
    return p, data


def ssh_connect(host: str, port: int, user: str, password: str):
    if paramiko is None:
        raise RuntimeError("Brak biblioteki paramiko (pip install paramiko)")
    cli = paramiko.SSHClient()
    cli.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    cli.connect(hostname=host, port=port, username=user, password=password, timeout=8, banner_timeout=8)
    return cli


def ssh_run(cli, cmd: str):
    _, stdout, stderr = cli.exec_command(cmd, timeout=20)
    rc = stdout.channel.recv_exit_status()
    out = stdout.read().decode("utf-8", errors="replace").strip()
    err = stderr.read().decode("utf-8", errors="replace").strip()
    return rc, out, err


def action_check(host: str, port: int, user: str, password: str, log):
    log(f"Laczenie SSH z {user}@{host}:{port}...")
    cli = ssh_connect(host, port, user, password)
    try:
        rc, out, _ = ssh_run(cli, "uname -a; ls -ld /var/opt/hmi/data/rw")
        log(out if out else f"(rc={rc})")
        _, installed, _ = ssh_run(cli, f"ls -la {APP_DIR}/nbt_live_data 2>/dev/null || echo NOT_INSTALLED")
        log("Demon WWW/UDS: " + ("ZAINSTALOWANO" if "NOT_INSTALLED" not in installed else "BRAK"))
        _, plugin_st, _ = ssh_run(cli, f"ls -la {PLUGIN_DIR}/libNbtLiveData.so 2>/dev/null || echo NOT_INSTALLED")
        log("Plugin iDrive (ConnectedDrive): " + ("ZAINSTALOWANY (ConnectedDrive)" if "NOT_INSTALLED" not in plugin_st else "BRAK"))
        _, proven_st, _ = ssh_run(
            cli,
            f"if [ -f {APP_DIR}/proven ]; then echo PROVEN; "
            f"elif [ -f {APP_DIR}/unproven ]; then echo UNPROVEN; "
            f"else echo NEW; fi",
        )
        log(f"Status stabilnosci HMI: {proven_st}")
        _, running, _ = ssh_run(cli, "cat /fs/ram3/nbt-live-data.pid 2>/dev/null || echo STOPPED")
        log(f"Proces: {running}")
    finally:
        cli.close()


def action_install(host: str, port: int, user: str, password: str, log):
    pdir, manifest = load_manifest()
    log(f"Zweryfikowano paczke v{manifest['version']} ({len(manifest['files'])} plikow, SHA-256 OK).")
    cli = ssh_connect(host, port, user, password)
    try:
        log("Zatrzymywanie poprzedniej instancji (jesli dziala)...")
        ssh_run(cli, "if [ -f /fs/ram3/nbt-live-data.pid ]; then kill $(cat /fs/ram3/nbt-live-data.pid) 2>/dev/null; fi; sleep 1")
        ssh_run(cli, f"mkdir -p {APP_DIR} {PLUGIN_DIR}")
        sftp = cli.open_sftp()
        try:
            # Upload app files first, plugin files last so HMI never sees a half-written plugin
            ordered = sorted(manifest["files"], key=lambda it: 1 if it.get("target") == "plugin" else 0)
            for item in ordered:
                dest_dir = PLUGIN_DIR if item.get("target") == "plugin" else APP_DIR
                local_f = pdir / item["name"]
                remote_tmp = f"{dest_dir}/{item['name']}.new"
                remote_dst = f"{dest_dir}/{item['name']}"
                log(f"Wysylanie [{item.get('target', 'app')}] {item['name']} ({item['size']} B)...")
                sftp.put(str(local_f), remote_tmp)
                ssh_run(cli, f"chmod {item['mode']} {remote_tmp} && mv -f {remote_tmp} {remote_dst}")
        finally:
            sftp.close()
        ssh_run(
            cli,
            f"rm -f {APP_DIR}/boot_strikes {APP_DIR}/disabled.by.watchdog "
            f"{APP_DIR}/disabled.by.usb {APP_DIR}/unproven {APP_DIR}/proven",
        )
        log("Uruchamianie nbt_live_data w tle (z 3-strike watchdogiem)...")
        ssh_run(cli, f"nohup /bin/sh {APP_DIR}/nbt_diag_watchdog.sh >/fs/ram3/nbt-live-data.log 2>&1 &")
        log(f"GOTOWE! Panel WWW dziala od razu: http://{host}:{HTTP_PORT}/")
        log("Wpis 'Live Data & Diagnostyka' w ConnectedDrive (iDrive) pojawi sie po restarcie iDrive / kolejnym zaplonie.")
    finally:
        cli.close()


def action_uninstall(host: str, port: int, user: str, password: str, log):
    log(f"Odinstalowywanie z {host}...")
    cli = ssh_connect(host, port, user, password)
    try:
        ssh_run(cli, "if [ -f /fs/ram3/nbt-live-data.pid ]; then kill $(cat /fs/ram3/nbt-live-data.pid) 2>/dev/null; fi; sleep 1")
        ssh_run(cli, f"rm -rf {PLUGIN_DIR} {APP_DIR} /fs/ram3/nbt-diag-* /fs/ram3/nbt-live-data.*")
        log("Odinstalowano czysto (wraz z pluginem iDrive) — brak zmian w plikach systemowych NBT i NbtAndroidAuto.")
    finally:
        cli.close()


def run_gui():
    import tkinter as tk
    from tkinter import scrolledtext

    root = tk.Tk()
    root.title("BMW NBT Live Data — Instalator")
    root.geometry("620x440")
    root.configure(bg="#10151c")

    frm = tk.Frame(root, bg="#10151c", padx=14, pady=12)
    frm.pack(fill="both", expand=True)

    tk.Label(frm, text="BMW NBT Live Data & Diagnostyka — Instalator", fg="#e8eef5", bg="#10151c",
             font=("Segoe UI", 13, "bold")).pack(anchor="w")
    tk.Label(frm, text="Bezpieczna instalacja w /var/opt/hmi/data/rw/NbtLiveData (3-strike watchdog + USB kill-switch)",
             fg="#8b9bb0", bg="#10151c", font=("Segoe UI", 9)).pack(anchor="w", pady=(2, 10))

    row = tk.Frame(frm, bg="#10151c")
    row.pack(fill="x", pady=4)
    tk.Label(row, text="IP NBT:", fg="#e8eef5", bg="#10151c").pack(side="left")
    e_host = tk.Entry(row, width=18)
    e_host.insert(0, "169.254.199.99")
    e_host.pack(side="left", padx=(4, 10))
    tk.Label(row, text="SSH port:", fg="#e8eef5", bg="#10151c").pack(side="left")
    e_port = tk.Entry(row, width=6)
    e_port.insert(0, "22")
    e_port.pack(side="left", padx=(4, 10))
    tk.Label(row, text="Haslo root:", fg="#e8eef5", bg="#10151c").pack(side="left")
    e_pass = tk.Entry(row, width=14, show="*")
    e_pass.pack(side="left", padx=4)

    log_box = scrolledtext.ScrolledText(frm, height=14, bg="#0b0f14", fg="#cfe0f5", font=("Consolas", 9))
    log_box.pack(fill="both", expand=True, pady=10)

    def log(msg):
        root.after(0, lambda: (log_box.insert("end", msg + "\n"), log_box.see("end")))

    def run_bg(fn):
        def worker():
            try:
                fn(e_host.get().strip(), int(e_port.get().strip() or "22"), "root", e_pass.get(), log)
            except Exception as ex:
                log(f"BLAD: {ex}")
        threading.Thread(target=worker, daemon=True).start()

    btns = tk.Frame(frm, bg="#10151c")
    btns.pack(fill="x")
    tk.Button(btns, text="Sprawdz polaczenie", command=lambda: run_bg(action_check)).pack(side="left", padx=(0, 6))
    tk.Button(btns, text="Zainstaluj / Aktualizuj", bg="#1e88e5", fg="white",
              command=lambda: run_bg(action_install)).pack(side="left", padx=6)
    tk.Button(btns, text="Odinstaluj", bg="#c0392b", fg="white",
              command=lambda: run_bg(action_uninstall)).pack(side="left", padx=6)
    tk.Button(btns, text="Otworz panel :8090",
              command=lambda: webbrowser.open(f"http://{e_host.get().strip()}:{HTTP_PORT}/")).pack(side="right")

    root.mainloop()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cli", choices=["check", "install", "uninstall"])
    ap.add_argument("--host", default="169.254.199.99")
    ap.add_argument("--port", type=int, default=22)
    ap.add_argument("--user", default="root")
    ap.add_argument("--password", default="")
    args = ap.parse_args()
    if args.cli:
        fn = {"check": action_check, "install": action_install, "uninstall": action_uninstall}[args.cli]
        fn(args.host, args.port, args.user, args.password, print)
        return 0
    run_gui()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
