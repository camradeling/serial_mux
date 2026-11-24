#!/bin/sh
# Launcher for serial_mux template service — reads config from ini file
SECTION="$1"
INI_FILE="/etc/serial_mux.ini"

ini_get() {
    sed -n "/^\[${1}\]/,/^\[/{ /^${2}\s*=/ { s/^${2}\s*=\s*//; s/\s*$//; p; q; } }" "$INI_FILE"
}

SERIAL_PORT=$(ini_get "$SECTION" serial_port)
BAUD=$(ini_get "$SECTION" baud)
TCP_PORT=$(ini_get "$SECTION" tcp_port)

if [ -z "$SERIAL_PORT" ] || [ -z "$BAUD" ] || [ -z "$TCP_PORT" ]; then
    echo "ERROR: Missing config for section [$SECTION] in $INI_FILE" >&2
    exit 1
fi

mkdir -p /tmp/serial_logs
exec /usr/bin/serial_mux "$SERIAL_PORT" "$BAUD" "$TCP_PORT" --log "/tmp/serial_logs/${SECTION}.log"
