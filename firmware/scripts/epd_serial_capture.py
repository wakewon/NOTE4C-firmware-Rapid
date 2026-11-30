#!/usr/bin/env python3
"""Capture a boot log from the Note4C over USB, leaving the chip running.

On ESP32-S3 the native USB-Serial-JTAG peripheral derives EN and GPIO0 from
DTR and RTS, so a session that closes the port while those lines are in the
wrong state can leave the chip in download mode: no application, no serial
output and no button response until the board is power cycled. This script
pulses reset to start the capture and always restores both lines before
closing.

Usage:
    python3 epd_serial_capture.py <port> <output> [seconds]
    python3 epd_serial_capture.py <port> <output> 150 --until "BENCH DONE"
"""

import argparse
import sys
import time

import serial


def capture(port: str, out_path: str, seconds: float, until: str | None = None) -> bool:
    link = serial.Serial(port, 115200, timeout=0.2)
    try:
        # Reset into the application: GPIO0 must stay released the whole time,
        # otherwise the chip comes back up in download mode.
        link.dtr = False
        link.rts = True
        time.sleep(0.15)
        link.rts = False
        link.reset_input_buffer()

        deadline = time.monotonic() + seconds
        tail = ""
        with open(out_path, "w") as out:
            while time.monotonic() < deadline:
                line = link.readline()
                if line:
                    decoded = line.decode("utf-8", "replace")
                    out.write(decoded)
                    out.flush()
                    if until:
                        tail += decoded
                        if until in tail:
                            return True
                        tail = tail[-len(until):]
        return until is None
    finally:
        # Leave both lines released so closing the port cannot latch reset or
        # download mode.
        link.dtr = False
        link.rts = False
        time.sleep(0.05)
        link.close()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("port")
    parser.add_argument("output")
    parser.add_argument("seconds", type=float, nargs="?", default=60.0)
    parser.add_argument("--until", help="stop when this marker arrives; fail on timeout")
    args = parser.parse_args()
    if args.seconds <= 0:
        parser.error("seconds must be positive")
    if args.until == "":
        parser.error("--until must not be empty")
    complete = capture(args.port, args.output, args.seconds, args.until)
    print(f"captured from {args.port} to {args.output}")
    if not complete:
        print(f"timed out after {args.seconds:.0f}s waiting for {args.until!r}", file=sys.stderr)
    return 0 if complete else 1


if __name__ == "__main__":
    raise SystemExit(main())
