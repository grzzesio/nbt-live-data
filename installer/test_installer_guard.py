#!/usr/bin/env python3
"""Automated CI safety guard verifying anti-bootloop rules, RHMI XML/manifest, and payload integrity."""
import hashlib
import json
import zipfile
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PAYLOAD = ROOT / "installer" / "payload"

REQUIRED_FILES = (
    "nbt_live_data",
    "nbt_diag_start.sh",
    "nbt_diag_watchdog.sh",
    "libNbtLiveData.so",
    "libNbtLiveDataMain.so",
    "NbtLiveData.manifest",
    "NbtLiveData.xml",
    "NbtLiveData_ALL_Texts.zip",
    "NbtLiveData_ALL_Images.zip",
)


def main() -> int:
    # 1. Verify payload manifest & SHA-256 checksums
    mf = PAYLOAD / "manifest.json"
    assert mf.exists(), f"Missing {mf}"
    data = json.loads(mf.read_text(encoding="utf-8"))
    assert data["install_dir"] == "/var/opt/hmi/data/rw/NbtLiveData"
    assert data["plugin_dir"] == "/var/opt/hmi/data/rw/Plugins/NbtLiveData"
    names = set()
    for item in data["files"]:
        p = PAYLOAD / item["name"]
        assert p.exists(), f"Missing payload file {p}"
        got = hashlib.sha256(p.read_bytes()).hexdigest()
        assert got == item["sha256"], f"SHA-256 mismatch for {item['name']}"
        names.add(item["name"])
    for req in REQUIRED_FILES:
        assert req in names, f"Required file missing from payload: {req}"

    # 2. Verify RHMI XML unique non-property IDs and ConnectedDrive applicationType
    xml_root = ET.parse(PAYLOAD / "NbtLiveData.xml").getroot()
    app = xml_root.find(".//pluginApp")
    assert app is not None, "Missing <pluginApp> in NbtLiveData.xml"
    assert app.attrib.get("applicationType") == "OnlineServices", "Expected applicationType=OnlineServices"
    seen_ids = {}
    for el in xml_root.iter():
        if el.tag == "property":
            continue
        eid = el.attrib.get("id")
        if eid is not None:
            assert eid not in seen_ids, f"Duplicate XML id={eid!r} on <{el.tag}> and <{seen_ids[eid]}>"
            seen_ids[eid] = el.tag

    # 3. Verify manifest points to loader and NbtLiveData.xml
    man_root = ET.parse(PAYLOAD / "NbtLiveData.manifest").getroot()
    assert man_root.findtext("file") == "{pluginDir}/libNbtLiveData.so"
    assert man_root.findtext("config/parameters/DescFile") == "/var/opt/hmi/data/rw/NbtLiveData/NbtLiveData.xml"
    assert man_root.findtext("config/parameters/TextDBFile") == "/var/opt/hmi/data/rw/NbtLiveData/NbtLiveData_ALL_Texts.zip"
    assert man_root.findtext("config/parameters/ImageDBFile") == "/var/opt/hmi/data/rw/NbtLiveData/NbtLiveData_ALL_Images.zip"

    # 4. Verify text resource archive contains expected languages
    with zipfile.ZipFile(PAYLOAD / "NbtLiveData_ALL_Texts.zip", "r") as zf:
        znames = set(zf.namelist())
        for lang in ("en-UK.txt", "de.txt", "en-US.txt"):
            assert lang in znames, f"Missing {lang} in NbtLiveData_ALL_Texts.zip"

    # 5. Verify anti-bootloop protections in runtime scripts & C loader
    start_sh = (PAYLOAD / "nbt_diag_start.sh").read_text(encoding="utf-8")
    assert "nbt-diag-disable" in start_sh, "USB kill-switch missing in start script"
    assert "disabled.by.watchdog" in start_sh, "Watchdog check missing in start script"
    assert "sleep 25" in start_sh, "Delayed boot guard missing in start script"

    wd_sh = (PAYLOAD / "nbt_diag_watchdog.sh").read_text(encoding="utf-8")
    assert "boot_strikes" in wd_sh and "disabled.by.watchdog" in wd_sh, "3-strike circuit breaker missing"
    assert "/fs/ram3/nbt-live-data" in wd_sh, "Watchdog must stage binary to /fs/ram3 (/var/opt/hmi/data/rw is noexec)"
    assert "nice " not in wd_sh, "Watchdog must not use 'nice' (absent on stock NBT QNX)"

    loader_c = (ROOT / "src" / "idrive" / "diag_loader.c").read_text(encoding="utf-8")
    for token in ("nbt-diag-disable", "unproven", "proven", "disabled.by.watchdog"):
        assert token in loader_c, f"Missing anti-bootloop guard {token!r} in diag_loader.c"

    # 6. Verify installer never modifies QNX read-only system partitions and never relies on SFTP (absent on stock NBT)
    inst_lines = (ROOT / "installer" / "nbt_live_data_installer.py").read_text(encoding="utf-8").splitlines()
    inst_body = "\n".join(inst_lines[1:] if inst_lines and inst_lines[0].startswith("#!") else inst_lines)
    assert "open_sftp" not in inst_body, "Installer must use SSH exec channels (NBT OpenSSH 5.2 has no SFTP)"
    assert "nohup " not in inst_body, "Installer must not use 'nohup' (absent on stock NBT QNX)"
    for forbidden in ("mount -u", " /opt/hmi/", '"/opt/hmi/', "'/opt/hmi/", "/etc/", "/usr/bin/", "rm -rf / "):
        assert forbidden not in inst_body, f"Forbidden system-modifying pattern in installer: {forbidden}"

    print(f"test_installer_guard: all checks passed ({len(REQUIRED_FILES)} files, {len(seen_ids)} unique XML IDs)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
