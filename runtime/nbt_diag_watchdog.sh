#!/bin/sh
trap '' HUP
# 3-Strike Bootloop Circuit Breaker Watchdog for nbt_live_data (BMW NBT QNX 6.5.0)
# - Copies binary to /fs/ram3/nbt-live-data/ before executing (/var/opt/hmi/data/rw is noexec on NBT!)
# - Increments boot_strikes before each launch
# - nbt_live_data deletes boot_strikes automatically after 30 s of healthy uptime
# - If it crashes 3 times rapidly (<30 s), creates disabled.by.watchdog and permanently stops

APP_DIR="/var/opt/hmi/data/rw/NbtLiveData"
SRC_BIN="$APP_DIR/nbt_live_data"
RAM_DIR="/fs/ram3/nbt-live-data"
RAM_BIN="$RAM_DIR/nbt_live_data"
STRIKES_FILE="$APP_DIR/boot_strikes"
DISABLED_FILE="$APP_DIR/disabled.by.watchdog"
SUMMARY_FILE="/fs/ram3/nbt-diag-summary"
PID_FILE="/fs/ram3/nbt-live-data.pid"

if [ ! -f "$SRC_BIN" ]; then
    echo "[watchdog] binary missing: $SRC_BIN"
    exit 1
fi

# Avoid duplicate instances
if [ -f "$PID_FILE" ]; then
    OLD_PID=$(cat "$PID_FILE" 2>/dev/null)
    if [ -n "$OLD_PID" ] && kill -0 "$OLD_PID" 2>/dev/null; then
        echo "[watchdog] already running (pid $OLD_PID)"
        exit 0
    fi
fi

mkdir -p "$RAM_DIR"
cp "$SRC_BIN" "$RAM_BIN" && chmod 700 "$RAM_BIN"
if [ ! -x "$RAM_BIN" ]; then
    echo "[watchdog] failed to stage executable in $RAM_BIN"
    exit 1
fi

while true; do
    if [ -f "$DISABLED_FILE" ] || [ -f "$APP_DIR/disabled" ] || [ -f "$APP_DIR/disabled.by.usb" ]; then
        echo "[watchdog] disabled flag present, exiting"
        exit 0
    fi

    STRIKES=0
    if [ -f "$STRIKES_FILE" ]; then
        STRIKES=$(cat "$STRIKES_FILE" 2>/dev/null || echo 0)
    fi
    STRIKES=$((STRIKES + 1))
    echo "$STRIKES" > "$STRIKES_FILE"

    if [ "$STRIKES" -gt 3 ]; then
        echo "[watchdog] 3 rapid crashes detected — tripping circuit breaker ($DISABLED_FILE)"
        date > "$DISABLED_FILE" 2>/dev/null || touch "$DISABLED_FILE"
        exit 1
    fi

    echo "[watchdog] starting nbt_live_data from $RAM_BIN (strike $STRIKES/3)"
    LD_LIBRARY_PATH=/opt/sys/lib:/lib:/usr/lib "$RAM_BIN" \
        --port 8090 \
        --summary "$SUMMARY_FILE" \
        --strikes-file "$STRIKES_FILE" &
    PID=$!
    echo "$PID" > "$PID_FILE"
    wait "$PID"
    RC=$?
    rm -f "$PID_FILE"
    echo "[watchdog] nbt_live_data exited with code $RC"

    # Clean shutdown (SIGTERM/SIGINT) -> do not restart
    if [ "$RC" -eq 0 ] || [ "$RC" -eq 143 ] || [ "$RC" -eq 130 ]; then
        exit 0
    fi
    sleep 5
done
