#!/bin/bash
# serial_terminals.sh — Starts serial_mux daemons and opens terminal windows
#
# Each serial port gets its own TCP multiplexer. Multiple clients can
# connect simultaneously (user terminal, flash script, log viewer).
#
# Ports:
#   ISP (/dev/ttyISP) → localhost:9001
#   MCU (/dev/ttyMCU) → localhost:9002
#
# Run as: ./utils/serial_terminals.sh
# Stop:   Ctrl+C (kills mux daemons and terminals)

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
MUX_BIN="${SCRIPT_DIR}/serial_mux"
CLIENT_BIN="${SCRIPT_DIR}/serial_mux_client"
INI_FILE="${SCRIPT_DIR}/serial_mux.ini"
LOG_DIR="/tmp/serial_logs"
TIMESTAMP=$(date +%Y%m%d_%H%M%S)

# Read a value from the INI file: ini_get <section> <key>
ini_get() {
    local section="$1" key="$2"
    sed -n "/^\[${section}\]/,/^\[/{ /^${key}\s*=/ { s/^${key}\s*=\s*//; s/\s*$//; p; q; } }" "$INI_FILE"
}

if [ ! -f "$INI_FILE" ]; then
    echo "ERROR: Config file not found: $INI_FILE"
    exit 1
fi

ISP_PORT=$(ini_get isp serial_port)
ISP_BAUD=$(ini_get isp baud)
ISP_TCP_HOST=$(ini_get isp tcp_host)
ISP_TCP=$(ini_get isp tcp_port)

MCU_PORT=$(ini_get mcu serial_port)
MCU_BAUD=$(ini_get mcu baud)
MCU_TCP_HOST=$(ini_get mcu tcp_host)
MCU_TCP=$(ini_get mcu tcp_port)

# Build serial_mux if needed
if [ ! -x "$MUX_BIN" ]; then
    echo "Building serial_mux..."
    gcc -O2 -o "$MUX_BIN" "${SCRIPT_DIR}/serial_mux.c" || { echo "ERROR: Failed to build serial_mux"; exit 1; }
fi

# Build serial_mux_client if needed
if [ ! -x "$CLIENT_BIN" ]; then
    echo "Building serial_mux_client..."
    gcc -O2 -o "$CLIENT_BIN" "${SCRIPT_DIR}/serial_mux_client.c" || { echo "ERROR: Failed to build serial_mux_client"; exit 1; }
fi

mkdir -p "$LOG_DIR"

PIDS=()

cleanup() {
    echo ""
    echo "Stopping serial_mux daemons..."
    for pid in "${PIDS[@]}"; do
        kill "$pid" 2>/dev/null
    done
    wait "${PIDS[@]}" 2>/dev/null
    echo "Done."
    exit 0
}
trap cleanup EXIT INT TERM

# Start ISP mux
if [ -e "$ISP_PORT" ]; then
    "$MUX_BIN" "$ISP_PORT" "$ISP_BAUD" "$ISP_TCP" --log "${LOG_DIR}/isp_${TIMESTAMP}.log" &
    PIDS+=($!)
    echo "ISP: $ISP_PORT → localhost:$ISP_TCP (PID $!)"
else
    echo "ISP: $ISP_PORT not found, skipping"
fi

# Start MCU mux
if [ -e "$MCU_PORT" ]; then
    "$MUX_BIN" "$MCU_PORT" "$MCU_BAUD" "$MCU_TCP" --log "${LOG_DIR}/mcu_${TIMESTAMP}.log" &
    PIDS+=($!)
    echo "MCU: $MCU_PORT → localhost:$MCU_TCP (PID $!)"
else
    echo "MCU: $MCU_PORT not found, skipping"
fi

if [ ${#PIDS[@]} -eq 0 ]; then
    echo "ERROR: No serial ports available"
    exit 1
fi

sleep 0.5

# Open terminal windows with serial_mux_client (raw mode, Ctrl+] to disconnect)
if [ -e "$ISP_PORT" ]; then
    gnome-terminal --title="[ISP] $ISP_PORT :$ISP_TCP" -- bash -c "
        echo 'ISP serial — connected to $ISP_TCP_HOST:$ISP_TCP'
        echo 'Ctrl+] to disconnect (mux keeps running)'
        echo '---'
        '$CLIENT_BIN' $ISP_TCP_HOST $ISP_TCP
        echo '[Disconnected]'
        read -p 'Press Enter to close...'
    " 2>/dev/null
fi

if [ -e "$MCU_PORT" ]; then
    gnome-terminal --title="[MCU] $MCU_PORT :$MCU_TCP" -- bash -c "
        echo 'MCU serial — connected to $MCU_TCP_HOST:$MCU_TCP'
        echo 'Ctrl+] to disconnect (mux keeps running)'
        echo '---'
        '$CLIENT_BIN' $MCU_TCP_HOST $MCU_TCP
        echo '[Disconnected]'
        read -p 'Press Enter to close...'
    " 2>/dev/null
fi

echo ""
echo "=== Serial Mux Running ==="
echo "  ISP: $CLIENT_BIN $ISP_TCP_HOST $ISP_TCP  (log: ${LOG_DIR}/isp_${TIMESTAMP}.log)"
echo "  MCU: $CLIENT_BIN $MCU_TCP_HOST $MCU_TCP  (log: ${LOG_DIR}/mcu_${TIMESTAMP}.log)"
echo ""
echo "Connect additional clients: $CLIENT_BIN $ISP_TCP_HOST $ISP_TCP"
echo "Press Ctrl+C to stop all."
echo ""

# Keep alive
wait "${PIDS[@]}"
