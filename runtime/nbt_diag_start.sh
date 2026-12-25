#!/bin/sh
trap '' HUP
# Safe, non-blocking startup launcher for BMW NBT Live Data & Diagnostics
# Installed strictly in /var/opt/hmi/data/rw/NbtLiveData (never modifies QNX system files).

APP_DIR="/var/opt/hmi/data/rw/NbtLiveData"
LOG_FILE="/fs/ram3/nbt-live-data.log"

# 1. Emergency USB Kill-Switch (insert any USB drive with nbt-diag-disable or nbt-diag-uninstall)
for usb in /fs/usb0 /fs/usb1 /mnt/usb0 /mnt/usb1; do
    if [ -f "$usb/nbt-diag-uninstall" ]; then
        echo "[nbt_diag] USB uninstall trigger detected — disabling and cleaning up" >> "$LOG_FILE"
        touch "$APP_DIR/disabled.by.usb"
        exit 0
    fi
    if [ -f "$usb/nbt-diag-disable" ]; then
        echo "[nbt_diag] USB kill-switch detected — skipping start" >> "$LOG_FILE"
        exit 0
    fi
done

# 2. Respect watchdog circuit breaker or manual disable flag
if [ -f "$APP_DIR/disabled.by.watchdog" ] || [ -f "$APP_DIR/disabled.by.usb" ] || [ -f "$APP_DIR/disabled" ]; then
    echo "[nbt_diag] startup blocked by safety flag" >> "$LOG_FILE"
    exit 0
fi

# 3. Non-blocking delayed start (25 s) so iDrive HMI, MOST, and Ethernet always boot first
(
    sleep 25
    exec /bin/sh "$APP_DIR/nbt_diag_watchdog.sh"
) </dev/null >> "$LOG_FILE" 2>&1 &
exit 0
