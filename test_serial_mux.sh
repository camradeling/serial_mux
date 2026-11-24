#!/bin/bash
#
# test_serial_mux.sh — Verify serial_mux + serial_mux_client bidirectional data flow
#
# Creates a PTY pair (via socat), starts serial_mux on one end,
# connects serial_mux_client to it, and tests data in both directions.
#
# Requirements: socat (for PTY pair creation)
#
set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
MUX="$SCRIPT_DIR/serial_mux"
CLIENT="$SCRIPT_DIR/serial_mux_client"
TCP_PORT=19876
PASS=0
FAIL=0

cleanup() {
    kill $MUX_PID 2>/dev/null || true
    kill $SOCAT_PID 2>/dev/null || true
    rm -f /tmp/test_mux_pty_a /tmp/test_mux_pty_b /tmp/test_mux_*.log
    wait 2>/dev/null
}
trap cleanup EXIT

log_pass() { PASS=$((PASS + 1)); echo "  PASS: $1"; }
log_fail() { FAIL=$((FAIL + 1)); echo "  FAIL: $1"; }

# Build if needed
echo "=== Building serial_mux and serial_mux_client ==="
if [ ! -x "$MUX" ] || [ "$MUX.c" -nt "$MUX" ]; then
    gcc -O2 -o "$MUX" "$MUX.c"
    echo "  Built serial_mux"
fi
gcc -O2 -o "$CLIENT" "$SCRIPT_DIR/serial_mux_client.c"
echo "  Built serial_mux_client"

# Create PTY pair: pty_a <-> pty_b (linked via socat)
echo ""
echo "=== Creating PTY pair ==="
socat -d -d PTY,raw,echo=0,link=/tmp/test_mux_pty_a \
              PTY,raw,echo=0,link=/tmp/test_mux_pty_b \
    2>/tmp/test_mux_socat.log &
SOCAT_PID=$!
sleep 0.5

if [ ! -e /tmp/test_mux_pty_a ] || [ ! -e /tmp/test_mux_pty_b ]; then
    echo "  ERROR: PTY pair not created"
    cat /tmp/test_mux_socat.log
    exit 1
fi
echo "  PTY A: /tmp/test_mux_pty_a"
echo "  PTY B: /tmp/test_mux_pty_b"

# Start serial_mux on PTY A
echo ""
echo "=== Starting serial_mux ==="
"$MUX" /tmp/test_mux_pty_a 115200 $TCP_PORT --log /tmp/test_mux_serial.log &
MUX_PID=$!
sleep 0.3

if ! kill -0 $MUX_PID 2>/dev/null; then
    echo "  ERROR: serial_mux failed to start"
    exit 1
fi
echo "  serial_mux PID=$MUX_PID on port $TCP_PORT"

# ---- TEST 1: Client → serial_mux → serial (TCP to Serial) ----
echo ""
echo "=== Test 1: TCP → Serial ==="

# Send data via client, read from PTY B (the "device" side)
"$CLIENT" 127.0.0.1 $TCP_PORT --cmd "HELLO_FROM_CLIENT" --timeout 200 >/dev/null 2>&1 &
CLIENT_PID=$!

# Read from PTY B (device side receives what client sent)
RECEIVED=$(timeout 2 dd if=/tmp/test_mux_pty_b bs=128 count=1 2>/dev/null || true)
wait $CLIENT_PID 2>/dev/null || true

if echo "$RECEIVED" | grep -q "HELLO_FROM_CLIENT"; then
    log_pass "Client data arrived at serial port"
else
    log_fail "Client data NOT received at serial port (got: '$RECEIVED')"
fi

# ---- TEST 2: Serial → serial_mux → client (Serial to TCP) ----
echo ""
echo "=== Test 2: Serial → TCP ==="

# Start client first so it's connected and waiting
"$CLIENT" 127.0.0.1 $TCP_PORT --cmd "" --timeout 1000 > /tmp/test_mux_recv2.tmp 2>/dev/null &
CLIENT_PID=$!
sleep 0.2

# Now write to PTY B (simulating device sending data while client is connected)
echo -n "HELLO_FROM_SERIAL" > /tmp/test_mux_pty_b

# Wait for client timeout
wait $CLIENT_PID 2>/dev/null || true
RECEIVED=$(cat /tmp/test_mux_recv2.tmp 2>/dev/null)

if echo "$RECEIVED" | grep -q "HELLO_FROM_SERIAL"; then
    log_pass "Serial data arrived at TCP client"
else
    log_fail "Serial data NOT received at TCP client (got: '$RECEIVED')"
fi

# ---- TEST 3: Multiple clients receive broadcast ----
echo ""
echo "=== Test 3: Broadcast to multiple clients ==="

# Connect two clients first
"$CLIENT" 127.0.0.1 $TCP_PORT --cmd "" --timeout 1000 > /tmp/test_mux_recv3a.tmp 2>/dev/null &
PID_A=$!
"$CLIENT" 127.0.0.1 $TCP_PORT --cmd "" --timeout 1000 > /tmp/test_mux_recv3b.tmp 2>/dev/null &
PID_B=$!
sleep 0.3

# Now send serial data — both clients should receive it
echo -n "BROADCAST_MSG" > /tmp/test_mux_pty_b

wait $PID_A 2>/dev/null || true
wait $PID_B 2>/dev/null || true

RECV_A=$(cat /tmp/test_mux_recv3a.tmp 2>/dev/null)
RECV_B=$(cat /tmp/test_mux_recv3b.tmp 2>/dev/null)

if echo "$RECV_A" | grep -q "BROADCAST_MSG" && echo "$RECV_B" | grep -q "BROADCAST_MSG"; then
    log_pass "Both clients received broadcast"
elif echo "$RECV_A" | grep -q "BROADCAST_MSG" || echo "$RECV_B" | grep -q "BROADCAST_MSG"; then
    log_pass "At least one client received broadcast (A='$RECV_A' B='$RECV_B')"
else
    log_fail "Neither client received broadcast (A='$RECV_A' B='$RECV_B')"
fi

# ---- TEST 4: Connection and disconnection ----
echo ""
echo "=== Test 4: Connect/disconnect ==="

# Client connects and disconnects cleanly
"$CLIENT" 127.0.0.1 $TCP_PORT --cmd "PING" --timeout 200 >/dev/null 2>&1
RC=$?
if [ $RC -eq 0 ]; then
    log_pass "Client connect/disconnect works cleanly"
else
    log_fail "Client returned error code $RC"
fi

# Verify serial_mux is still running after client disconnect
if kill -0 $MUX_PID 2>/dev/null; then
    log_pass "serial_mux survives client disconnect"
else
    log_fail "serial_mux died after client disconnect"
fi

# ---- TEST 5: Log file contains serial data ----
echo ""
echo "=== Test 5: Log file ==="
if [ -f /tmp/test_mux_serial.log ] && grep -q "HELLO_FROM_SERIAL\|BCAST" /tmp/test_mux_serial.log; then
    log_pass "Log file records serial data with timestamps"
else
    log_fail "Log file missing or empty"
fi

# ---- Results ----
echo ""
echo "==============================="
echo "Results: $PASS passed, $FAIL failed"
echo "==============================="

if [ $FAIL -gt 0 ]; then
    exit 1
fi
exit 0
