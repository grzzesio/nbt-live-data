#!/bin/sh
# 3-Strike Bootloop Circuit Breaker Watchdog for nbt_live_data
# - Increments boot_strikes before each launch
# - nbt_live_data deletes boot_strikes automatically after 30 s of healthy uptime
# - If it crashes 3 times rapidly (<30 s), creates disabled.by.watchdog and permanently stops

APP_DIR="/var/opt/hmi/data/rw/NbtLiveData"
BIN="$APP_DIR/nbt_live_data"
STRIKES_FILE="$APP_DIR/boot_strikes"
DISABLED_FILE="$APP_DIR/disabled.by.watchdog"
SUMMARY_FILE="/fs/ram3/nbt-diag-summary"

if [ ! -x "$BIN" ]; then
    echo "[watchdog] binary missing: $BIN"
    exit 1
fi

# Avoid duplicate instances
if [ -f /fs/ram3/nbt-live-data.pid ]; then
    OLD_PID=$(cat /fs/ram3/nbt-live-data.pid 2>/dev/null)
    if [ -n "$OLD_PID" ] && kill -0 "$OLD_PID" 2>/dev/null; then
        echo "[watchdog] already running (pid $OLD_PID)"
        exit 0
    fi
fi

while true; do
    if [ -f "$DISABLED_FILE" ] || [ -f "$APP_DIR/disabled" ]; then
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

    echo "[watchdog] starting nbt_live_data (strike $STRIKES/3)"
    nice -n 5 "$BIN" \
        --port 8090 \
        --summary "$SUMMARY_FILE" \
        --strikes-file "$STRIKES_FILE" &
    PID=$!
    echo "$PID" > /fs/ram3/nbt-live-data.pid
    wait "$PID"
    RC=$?
    rm -f /fs/ram3/nbt-live-data.pid
    echo "[watchdog] nbt_live_data exited with code $RC"

    # Clean shutdown (SIGTERM/SIGINT) -> do not restart
    if [ "$RC" -eq 0 ] || [ "$RC" -eq 143 ] || [ "$RC" -eq 130 ]; then
        exit 0
    fi
    sleep 5
done
