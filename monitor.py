#!/usr/bin/env python3
"""Reset a target board and watch its serial log for AppFS boot markers.

Usage: python monitor.py <port> [timeout-seconds] [baud-rate]

Resets the board with a plain hardware reset (RTS/EN toggle only, IO0/DTR
left untouched so the chip always boots its flashed firmware instead of
the ROM bootloader), then reads its serial output until both "Application
started from AppFS" and "Argument: Example argument text" have been seen,
or the timeout elapses.

baud-rate defaults to 115200. Some targets (e.g. esp32c2 boards with a
26MHz crystal) run their console at a different rate - CONFIG_ESPTOOLPY_MONITOR_BAUD
in that target's generated sdkconfig is the authoritative value.

Prints one of the following to stdout and exits 0 for PASS, 1 otherwise:
    PASS
    FAIL (app not started)
    FAIL (incorrect argument)
"""

import sys
import time

import serial

DEFAULT_BAUD_RATE = 115200
DEFAULT_TIMEOUT = 10

STARTED_MARKER = "Application started from AppFS"
ARGUMENT_MARKER = "Argument: Example argument text"


def reset_board(ser):
    ser.setDTR(False)  # IO0 -> HIGH (released), ensure normal (not download) boot
    ser.setRTS(True)  # EN -> LOW, chip in reset
    time.sleep(0.2)
    ser.setRTS(False)  # EN -> HIGH, chip runs its flashed firmware
    time.sleep(0.2)


def main():
    if len(sys.argv) not in (2, 3, 4):
        print(f"usage: {sys.argv[0]} <port> [timeout-seconds] [baud-rate]", file=sys.stderr)
        sys.exit(1)

    port = sys.argv[1]
    timeout = float(sys.argv[2]) if len(sys.argv) >= 3 else DEFAULT_TIMEOUT
    baud_rate = int(sys.argv[3]) if len(sys.argv) == 4 else DEFAULT_BAUD_RATE

    found_started = False
    found_argument = False
    buffer = b""

    with serial.Serial(port, baud_rate, timeout=0.1) as ser:
        reset_board(ser)

        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline and not (found_started and found_argument):
            chunk = ser.read(ser.in_waiting or 1)
            if not chunk:
                continue
            buffer += chunk
            while b"\n" in buffer:
                line, buffer = buffer.split(b"\n", 1)
                text = line.decode("utf-8", errors="replace").rstrip("\r")
                print(text, file=sys.stderr)
                if STARTED_MARKER in text:
                    found_started = True
                if ARGUMENT_MARKER in text:
                    found_argument = True

    if found_started and found_argument:
        print("PASS")
        sys.exit(0)
    elif found_started:
        print("FAIL (incorrect argument)")
        sys.exit(1)
    else:
        print("FAIL (app not started)")
        sys.exit(1)


if __name__ == "__main__":
    main()
