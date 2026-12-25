#!/usr/bin/env python3
"""Automated CI safety guard verifying anti-bootloop rules and payload integrity."""
import hashlib
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PAYLOAD = ROOT / "installer" / "payload"


def main() -> int:
    # 1. Verify payload manifest & SHA-256 checksums
    mf = PAYLOAD / "manifest.json"
    assert mf.exists(), f"Missing {mf}"
    data = json.loads(mf.read_text(encoding="utf-8"))
    assert data["install_dir"] == "/var/opt/hmi/data/rw/NbtLiveData"
    names = set()
    for item in data["files"]:
        p = PAYLOAD / item["name"]
        assert p.exists(), f"Missing payload file {p}"
        got = hashlib.sha256(p.read_bytes()).hexdigest()
        assert got == item["sha256"], f"SHA-256 mismatch for {item['name']}"
        names.add(item["name"])
    for req in ("nbt_live_data", "nbt_diag_start.sh", "nbt_diag_watchdog.sh", "NbtLiveData.xml"):
        assert req in names, f"Required file missing from payload: {req}"

    # 2. Verify anti-bootloop protections in runtime scripts
    start_sh = (PAYLOAD / "nbt_diag_start.sh").read_text(encoding="utf-8")
    assert "nbt-diag-disable" in start_sh, "USB kill-switch missing in start script"
    assert "disabled.by.watchdog" in start_sh, "Watchdog check missing in start script"
    assert "sleep 25" in start_sh, "Delayed boot guard missing in start script"

    wd_sh = (PAYLOAD / "nbt_diag_watchdog.sh").read_text(encoding="utf-8")
    assert "boot_strikes" in wd_sh and "disabled.by.watchdog" in wd_sh, "3-strike circuit breaker missing"

    # 3. Verify installer never modifies QNX read-only system partitions (skip shebang line; /var/opt/hmi/data/rw is RW)
    inst_lines = (ROOT / "installer" / "nbt_live_data_installer.py").read_text(encoding="utf-8").splitlines()
    inst_body = "\n".join(inst_lines[1:] if inst_lines and inst_lines[0].startswith("#!") else inst_lines)
    for forbidden in ("mount -u", " /opt/hmi/", '"/opt/hmi/', "'/opt/hmi/", "/etc/", "/usr/bin/", "rm -rf / "):
        assert forbidden not in inst_body, f"Forbidden system-modifying pattern in installer: {forbidden}"

    print("test_installer_guard: all anti-bootloop & SHA-256 checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
