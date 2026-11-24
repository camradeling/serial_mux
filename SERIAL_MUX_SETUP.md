# Serial Mux Setup — Complete Documentation

## Overview

A TCP-based serial port multiplexer system that allows multiple clients (terminals, scripts, AI agents) to share access to physical UART ports simultaneously. Serial data is broadcast to all connected TCP clients; data from any client is forwarded to the serial port.

This replaces fragile approaches like `socat` + Unix sockets or exclusive serial port access with a clean, robust architecture.

## Architecture

```
                         ┌────────────────────┐
 /dev/ttyISP (ISP)  ◄──►│  serial_mux :9001  │◄──► TCP client (terminal window)
                         │                    │◄──► TCP client (flash_fw.py)
                         │                    │◄──► TCP client (AI agent)
                         └────────────────────┘

                         ┌────────────────────┐
 /dev/ttyMCU (MCU)  ◄──►│  serial_mux :9002  │◄──► TCP client (terminal window)
                         │                    │◄──► TCP client (debug script)
                         └────────────────────┘
```

**Data flow:**
- Serial → TCP: broadcast to ALL connected clients
- TCP → Serial: any client can write, forwarded immediately to serial port
- Logging: all serial data is written to timestamped log files

**Key properties:**
- Up to 8 simultaneous clients per port
- Non-blocking I/O via epoll (single-threaded, no mutexes)
- Auto-reconnects serial port if USB device is unplugged/replugged
- Clients can connect/disconnect freely without affecting the mux or other clients
- All config centralized in one INI file

---

## Components

### 1. `serial_mux.c` — TCP-to-Serial Multiplexer Server

Single-threaded epoll-based C program. Opens a serial port and listens on a TCP port.

**Usage:**
```bash
# Positional arguments (legacy)
./serial_mux /dev/ttyISP 115200 9001 --log /tmp/serial_logs/isp.log

# INI-based (preferred)
./serial_mux --section isp --log /tmp/serial_logs/isp.log
./serial_mux --section mcu --log /tmp/serial_logs/mcu.log
```

**Features:**
- Raw serial mode (8N1, no flow control, cfmakeraw)
- Broadcasts serial data to all connected TCP clients
- Forwards any client data to serial port
- Removes dead clients on EPIPE/ECONNRESET
- Retries serial port open every 2 seconds if device disappears
- Optional timestamped log file (appends, line-by-line with `[HH:MM:SS.mmm]` prefix)
- Clean shutdown on SIGINT/SIGTERM
- SIGPIPE ignored (write to dead socket handled gracefully)

**Build:**
```bash
gcc -O2 -o serial_mux serial_mux.c
```

No external dependencies. Pure POSIX + Linux epoll.

---

### 2. `serial_mux_client.c` — TCP Client

Connects to a serial_mux instance. Two modes of operation:

**Interactive mode** (for terminal windows):
```bash
./serial_mux_client 127.0.0.1 9001
./serial_mux_client --section isp
```
- Sets terminal to raw mode (no echo, no line buffering)
- stdin → mux → serial, serial → mux → stdout
- Ctrl+] to disconnect cleanly (like telnet)
- Terminal state restored on exit

**Command mode** (for scripts):
```bash
./serial_mux_client --section isp --cmd "reboot\r\n" --timeout 5000
```
- Sends the command string
- Reads response until timeout (ms) of silence
- Prints received data to stdout, exits

**Build:**
```bash
gcc -O2 -o serial_mux_client serial_mux_client.c
```

---

### 3. `serial_mux.ini` — Shared Configuration

Single source of truth for all addresses, ports, and serial device paths.

```ini
[isp]
serial_port = /dev/ttyISP
baud = 115200
tcp_host = 127.0.0.1
tcp_port = 9001

[mcu]
serial_port = /dev/ttyMCU
baud = 115200
tcp_host = 127.0.0.1
tcp_port = 9002

[server]
host_ip = 192.168.100.75
http_port = 8080
images_base = /var/www

[testbot4]
host = 192.168.7.100
modbus_port = 502
```

**Consumers:**
| File | How it reads the INI |
|------|---------------------|
| `serial_mux` (C) | Built-in parser, `--section` flag |
| `serial_mux_client` (C) | Built-in parser, `--section` flag |
| `serial_terminals.sh` | `sed`-based `ini_get()` function |
| `flash_fw.py` | Python `configparser` module |
| `testbot4_do_pulse.py` | Python `configparser` module |

The INI parser in the C programs is minimal (~50 lines): iterates lines, tracks current `[section]`, matches `key = value` with whitespace trimming. Resolves relative INI paths relative to the binary's own directory (via `/proc/self/exe`).

---

### 4. `serial_terminals.sh` — Launcher Script

Starts serial_mux daemons for all configured ports and opens gnome-terminal windows with serial_mux_client connected.

```bash
./utils/serial_terminals.sh
```

**What it does:**
1. Reads port config from `serial_mux.ini`
2. Builds `serial_mux` and `serial_mux_client` if binaries are missing
3. Starts one `serial_mux` per port (ISP, MCU) with logging
4. Opens gnome-terminal windows, each running `serial_mux_client`
5. Prints connection info for additional clients
6. Waits; Ctrl+C kills all mux daemons

---

### 5. `flash_fw.py` — Firmware Flash Script

Automates the full OTA firmware update flow over serial:

1. Connects to serial_mux on the ISP TCP port (from INI)
2. Wakes the device via a testbot4 GPIO button press
3. Logs in (user from `dut.ini`, password from `$DUT_PASSWORD`)
4. Waits for the DUT's network interface to get an IP
5. Pings the firmware server (IP from INI)
6. Issues the firmware upgrade command with the image URL
7. Monitors progress until reboot
8. Verifies firmware version after reboot

```bash
python3 utils/flash_fw.py                    # auto-finds the latest image
python3 utils/flash_fw.py "<upgrade-cmd> http://<server>/<image>"
```

---

### 6. `test_serial_mux.sh` — Automated Test Suite

Creates a PTY loopback pair (via socat), starts serial_mux on one end, and verifies:

1. **TCP → Serial**: client sends data, arrives at serial port
2. **Serial → TCP**: serial data arrives at connected client
3. **Broadcast**: multiple clients all receive serial data
4. **Stability**: mux survives client disconnect
5. **Logging**: log file records data with timestamps

```bash
./utils/test_serial_mux.sh
```

No hardware required — uses virtual PTY pair.

---

### 7. Skills (AI Agent Instructions)

**`flash-fw/SKILL.md`** — Step-by-step instructions for an AI agent to flash firmware:
- Pre-check: verify serial_mux running
- Execute: `python3 utils/flash_fw.py`
- Post-check: confirm version matches build

**`serial-monitor/SKILL.md`** — Instructions for monitoring/analyzing serial logs:
- Verify mux running
- Locate log files
- Grep for patterns on demand

---

## How It Was Created

### Design Decisions

1. **TCP over Unix sockets**: TCP allows standard tools (`nc`, `telnet`) as fallback clients. No filesystem permission issues. Port numbers are portable and easy to configure.

2. **C over Python for the mux**: The multiplexer runs continuously and handles real-time serial data. C with epoll gives deterministic latency, zero dependencies, and tiny memory footprint (~2KB RSS). No Python runtime startup delay.

3. **Separate server and client binaries**: The mux server owns the serial port exclusively (avoids contention). Clients are ephemeral — connect, do work, disconnect. This separation means scripts can use the serial port without worrying about other users.

4. **INI file for config**: Hardcoded addresses scattered across 5 files is fragile. A single INI file means changing a port number is a one-line edit. The INI format is trivial to parse in C (~50 lines), shell (`sed`), and Python (`configparser`).

5. **Broadcast model**: Serial output goes to ALL clients. This means a terminal window shows what's happening while a script simultaneously reads the same data. No coordination needed.

### Implementation Steps

1. Wrote `serial_mux.c` — epoll loop, serial open with termios raw config, TCP listener, client array, broadcast logic, signal handling, log writer.

2. Wrote `serial_mux_client.c` — TCP connect, two modes (interactive with raw terminal + command with timeout), Ctrl+] escape.

3. Wrote `test_serial_mux.sh` — PTY loopback via socat, 6 automated tests covering both directions and edge cases.

4. Extracted hardcoded values into `serial_mux.ini`.

5. Added INI parsing to both C programs (`--section` flag) and updated `serial_terminals.sh`, `flash_fw.py`, `testbot4_do_pulse.py` to read from it.

6. Updated AI agent skill files to reference the INI instead of hardcoded values.

---

## Guidelines for Another AI Agent Implementing a Similar Setup

### When to Use This Pattern

- You have a physical serial port (UART, USB-serial) that multiple tools need to access
- You need to automate device interaction (flash, test, log) while keeping a human-visible terminal
- You want log recording without a separate logging tool
- Your workflow involves an AI agent sending commands to hardware

### Step-by-Step Implementation Guide

#### 1. Write the Multiplexer Server

```
Language: C (for reliability and zero dependencies)
I/O model: epoll (Linux) or kqueue (macOS) — single-threaded
Serial config: cfmakeraw(), CLOCAL|CREAD, VMIN=0 VTIME=0
TCP: SOCK_STREAM, SO_REUSEADDR, bind to 127.0.0.1 (loopback only for security)
```

Key behaviors:
- Accept up to N clients (8 is plenty for dev use)
- Set all fds non-blocking
- Serial read → write to all clients
- Client read → write to serial
- Client error → remove from list silently (don't crash)
- Serial error → close fd, retry open on timer
- SIGPIPE → SIG_IGN (handle EPIPE on write instead)

#### 2. Write the Client

Two modes are essential:
- **Interactive**: raw terminal, bidirectional relay, escape character to quit
- **Scripted**: send bytes, read with timeout, print to stdout

The interactive mode MUST:
- Save and restore terminal state (use `atexit()`)
- Disable ECHO, ICANON, ISIG, IXON
- Pass through Ctrl+C to the device (don't handle it locally)
- Have an escape character (Ctrl+] is the telnet convention)

#### 3. Create the Configuration File

Use INI format — it's the simplest format parseable by C, shell, and Python without libraries:

```ini
[port_name]
serial_port = /dev/ttyXXX
baud = 115200
tcp_host = 127.0.0.1
tcp_port = 9001
```

Write a minimal INI parser for C (~50 lines):
- Read line by line
- Track current section (`[name]`)
- Match `key = value` with whitespace trimming
- Return first match, close file

For shell, use sed:
```bash
ini_get() {
    sed -n "/^\[$1\]/,/^\[/{ /^$2\s*=/ { s/^$2\s*=\s*//; s/\s*$//; p; q; } }" "$INI_FILE"
}
```

For Python, use `configparser` (stdlib).

#### 4. Write the Launcher Script

The launcher should:
- Read config from INI
- Build binaries if missing (compile from source next to script)
- Start one mux per port
- Open terminal windows (gnome-terminal, xterm, etc.)
- Trap EXIT/INT/TERM → kill all children
- Print connection info for manual use

#### 5. Write the Automation Script

For device flash/test automation:
- Connect via TCP socket (not serial directly — let the mux own it)
- Implement `read_until(pattern, timeout)` — the core primitive
- Send commands as raw bytes + newline
- Parse responses with regex
- Handle the full lifecycle: wake → login → wait-ready → do-work → verify

#### 6. Write Tests

Use a PTY pair (socat) to test without hardware:
```bash
socat PTY,raw,echo=0,link=/tmp/pty_a PTY,raw,echo=0,link=/tmp/pty_b &
```
Then start mux on pty_a, write to pty_b, verify client receives it (and vice versa).

Test cases:
- TCP → Serial (client data reaches device)
- Serial → TCP (device data reaches client)
- Broadcast (multiple clients receive same data)
- Client disconnect doesn't crash mux
- Log file has timestamps and content

#### 7. Security Considerations

- Bind TCP to `127.0.0.1` only (not 0.0.0.0) — serial ports should not be network-accessible
- No authentication needed for localhost-only use
- Limit max clients to prevent fd exhaustion
- The INI file may contain network addresses but no credentials

#### 8. Common Pitfalls

| Pitfall | Solution |
|---------|----------|
| Serial port "Device or resource busy" | Another process (screen, minicom, ModemManager) has it. Kill or disable. |
| Data loss on connect | Client only sees data arriving AFTER connect. Don't expect to capture historical data. |
| Terminal state corrupted on crash | Always use `atexit()` to restore termios. |
| Write to dead client blocks | Set O_NONBLOCK on all client fds. Check EPIPE/ECONNRESET on write. |
| Client sends break/interrupt to device | In raw mode, Ctrl+C passes through. Need an escape char (Ctrl+]) for local disconnect. |
| Python socket recv blocks | Use `setblocking(False)` or poll/select with timeout. |

---

## File Manifest

| File | Purpose | Lines |
|------|---------|-------|
| `utils/serial_mux.c` | TCP-to-Serial multiplexer server | ~370 |
| `utils/serial_mux_client.c` | TCP client (interactive + command mode) | ~260 |
| `utils/serial_mux.ini` | Shared configuration (ports, addresses) | ~20 |
| `utils/serial_terminals.sh` | Launcher: starts mux daemons + terminal windows | ~115 |
| `utils/flash_fw.py` | Firmware flash automation over serial_mux | ~310 |
| `utils/testbot4_do_pulse.py` | Testbot4 GPIO pulse (device wake) | ~50 |
| `utils/test_serial_mux.sh` | Automated loopback test suite | ~120 |
| `skills/flash-fw/SKILL.md` | AI agent skill: flash firmware | ~80 |
| `skills/serial-monitor/SKILL.md` | AI agent skill: monitor serial logs | ~100 |
