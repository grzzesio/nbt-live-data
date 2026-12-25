#!/usr/bin/env python3
"""Safe one-click installer for BMW NBT Live Data & Diagnostics (SSH/ENET -> /var/opt/hmi/data/rw/NbtLiveData)."""
import argparse
import hashlib
import json
import os
import socket
import sys
import threading
import time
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
    try:
        cli.connect(
            hostname=host,
            port=port,
            username=user,
            password=password,
            look_for_keys=False,
            allow_agent=False,
            timeout=20,
            banner_timeout=60,
            auth_timeout=60,
        )
    except paramiko.AuthenticationException:
        raise RuntimeError("Bledny login lub haslo SSH do NBT.")
    except paramiko.SSHException as exc:
        raise RuntimeError(f"Blad SSH ({host}:{port}): {exc}")
    except (socket.timeout, OSError) as exc:
        raise RuntimeError(f"Brak polaczenia z {host}:{port} ({exc}). Sprawdz kabel ENET, IP i zaplon.")
    tr = cli.get_transport()
    if tr is not None:
        tr.set_keepalive(15)
    return cli


def ssh_exec(cli, cmd: str, stdin: bytes = b"", timeout: int = 120, check: bool = False):
    """Run a command over an SSH exec channel (BMW NBT OpenSSH 5.2 has no reliable SFTP subsystem)."""
    tr = cli.get_transport()
    if tr is None or not tr.is_active():
        raise RuntimeError("Polaczenie SSH zostalo przerwane.")
    channel = tr.open_session(timeout=20)
    channel.settimeout(timeout)
    channel.exec_command(cmd)
    if stdin:
        view = memoryview(stdin)
        for offset in range(0, len(view), 32768):
            channel.sendall(view[offset:offset + 32768])
    channel.shutdown_write()
    out = bytearray()
    err = bytearray()
    deadline = time.monotonic() + timeout
    while True:
        while channel.recv_ready():
            out.extend(channel.recv(65536))
        while channel.recv_stderr_ready():
            err.extend(channel.recv_stderr(65536))
        if (channel.eof_received or channel.closed) and channel.exit_status_ready() \
                and not channel.recv_ready() and not channel.recv_stderr_ready():
            break
        if time.monotonic() > deadline:
            channel.close()
            raise RuntimeError(f"Przekroczono czas wykonania polecenia: {cmd}")
        time.sleep(0.02)
    rc = channel.recv_exit_status()
    channel.close()
    if check and rc != 0:
        msg = (err or out).decode("utf-8", errors="replace").strip()
        raise RuntimeError(f"Polecenie zakonczone bledem (rc={rc}): {cmd}\n{msg}")
    return rc, bytes(out), bytes(err)


def ssh_run(cli, cmd: str, timeout: int = 30):
    rc, out_b, err_b = ssh_exec(cli, cmd, timeout=timeout, check=False)
    return rc, out_b.decode("utf-8", errors="replace").strip(), err_b.decode("utf-8", errors="replace").strip()


def ssh_put(cli, data: bytes, target: str, mode: str):
    """Upload file atomically over SSH exec channel with byte-for-byte read-back verification."""
    tmp = f"{target}.new"
    ssh_exec(cli, f"cat > '{tmp}'", stdin=data, timeout=120, check=True)
    _, back, _ = ssh_exec(cli, f"cat '{tmp}'", timeout=120, check=True)
    if back != data:
        ssh_exec(cli, f"rm -f '{tmp}'", timeout=20, check=False)
        raise RuntimeError(f"Blad weryfikacji zapisu {target} (odebrano {len(back)} z {len(data)} B)")
    ssh_exec(cli, f"chmod {mode} '{tmp}' && mv -f '{tmp}' '{target}'", timeout=30, check=True)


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
        log(f"PID z pliku: {running}")
        _, proc_out, _ = ssh_run(cli, "pidin -p nbt_live_data arg 2>/dev/null || ps -ef 2>/dev/null | grep nbt_live_data | grep -v grep || echo BRAK_PROCESU")
        log("Proces na NBT:\n" + (proc_out or "BRAK"))
        _, log_out, _ = ssh_run(cli, "tail -n 10 /fs/ram3/nbt-live-data.log 2>/dev/null || echo BRAK_LOGU")
        log("Ostatnie logi:\n" + (log_out or "BRAK"))
    finally:
        cli.close()


def action_install(host: str, port: int, user: str, password: str, log):
    pdir, manifest = load_manifest()
    log(f"Zweryfikowano paczke v{manifest['version']} ({len(manifest['files'])} plikow, SHA-256 OK).")
    cli = ssh_connect(host, port, user, password)
    try:
        log("Zatrzymywanie poprzedniej instancji (jesli dziala)...")
        ssh_run(cli, "if [ -f /fs/ram3/nbt-live-data.pid ]; then kill $(cat /fs/ram3/nbt-live-data.pid) 2>/dev/null; fi; sleep 1")
        ssh_exec(cli, f"mkdir -p '{APP_DIR}' '{PLUGIN_DIR}'", timeout=20, check=True)
        # Upload app files first, plugin files last so HMI never sees a half-written plugin
        ordered = sorted(manifest["files"], key=lambda it: 1 if it.get("target") == "plugin" else 0)
        for item in ordered:
            dest_dir = PLUGIN_DIR if item.get("target") == "plugin" else APP_DIR
            local_f = pdir / item["name"]
            remote_dst = f"{dest_dir}/{item['name']}"
            log(f"Wysylanie [{item.get('target', 'app')}] {item['name']} ({item['size']} B)...")
            ssh_put(cli, local_f.read_bytes(), remote_dst, item["mode"])
        ssh_run(
            cli,
            f"rm -f {APP_DIR}/boot_strikes {APP_DIR}/disabled.by.watchdog "
            f"{APP_DIR}/disabled.by.usb {APP_DIR}/unproven {APP_DIR}/proven",
        )
        log("Uruchamianie nbt_live_data w tle (z /fs/ram3 + 3-strike watchdogiem)...")
        ssh_run(cli, f"trap '' HUP; (/bin/sh '{APP_DIR}/nbt_diag_watchdog.sh' </dev/null >/fs/ram3/nbt-live-data.log 2>&1 &)")
        time.sleep(2)
        _, pid_out, _ = ssh_run(cli, "cat /fs/ram3/nbt-live-data.pid 2>/dev/null || echo BRAK")
        _, log_out, _ = ssh_run(cli, "cat /fs/ram3/nbt-live-data.log 2>/dev/null | tail -n 8")
        if log_out:
            log("Log startu:\n" + log_out)
        if pid_out and pid_out != "BRAK":
            log(f"GOTOWE! Demon dziala (PID {pid_out}). Panel WWW: http://{host}:{HTTP_PORT}/")
        else:
            log("UWAGA: Demon nie zapisal PID — sprawdz powyzszy log startu.")
        log("Wpis 'Live Data & Diagnostyka' w ConnectedDrive (iDrive) pojawi sie po restarcie iDrive / kolejnym zaplonie.")
    finally:
        cli.close()


def action_uninstall(host: str, port: int, user: str, password: str, log):
    log(f"Odinstalowywanie z {host}...")
    cli = ssh_connect(host, port, user, password)
    try:
        ssh_run(cli, "if [ -f /fs/ram3/nbt-live-data.pid ]; then kill $(cat /fs/ram3/nbt-live-data.pid) 2>/dev/null; fi; sleep 1")
        ssh_run(cli, f"rm -rf {PLUGIN_DIR} {APP_DIR} /fs/ram3/nbt-live-data /fs/ram3/nbt-diag-* /fs/ram3/nbt-live-data.*")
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
