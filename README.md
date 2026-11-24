# serial_mux

A **serial-to-TCP multiplexer** for embedded test benches: one daemon per serial port lets
several TCP clients share a single UART — e.g. an interactive console *and* an automated
flashing/test script on the same device at the same time — with optional logging of all traffic.

- `serial_mux` (C, epoll) — opens the UART and accepts up to 8 TCP clients; serial output is
  broadcast to every client, input from any client goes to the UART
- `serial_mux_client` (C) — terminal client
- Shared INI config for all ports and tools
- systemd template unit `serial_mux@.service`, launcher and test scripts

```sh
./serial_mux /dev/ttyUSB0 115200 9001 --log /tmp/serial_logs/port0.log
./serial_mux --section <name> --config serial_mux.ini   # port settings from the INI file
```

```sh
mkdir build && cd build
cmake .. -DINSTALL_SYSTEMD_SERVICE=ON && make && sudo make install
```
