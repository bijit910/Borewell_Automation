#!/usr/bin/env python3
"""Send relay commands to the relay8_serial (ESP8266) or relay8_esp32 sketch over USB serial.

    python3 relay_control.py                 interactive: type int1, int4,int3, off, q
    python3 relay_control.py int4,int3       send one command and exit
    python3 relay_control.py -p /dev/ttyUSB0 int2

Close the Arduino serial monitor first. Needs pyserial.
"""
import argparse
import sys
import time

import serial
from serial.tools import list_ports

BAUD = 115200


def find_port():
    ports = [p.device for p in list_ports.comports() if p.vid is not None]  # USB only
    if len(ports) != 1:
        sys.exit(f"Found {len(ports)} USB serial ports {ports}; choose one with -p")
    return ports[0]


def show_replies(link, wait=0.5):
    end = time.time() + wait
    while time.time() < end:
        line = link.readline().decode("ascii", errors="replace").strip()
        if line:
            print("  board:", line)


def send(link, command):
    link.write((command + "\n").encode("ascii", errors="replace"))
    show_replies(link)


def main():
    ap = argparse.ArgumentParser(description="Control the 8-channel relay board")
    ap.add_argument("command", nargs="?", help="e.g. int4,int3 or off")
    ap.add_argument("-p", "--port", help="serial port (default: the only USB one)")
    args = ap.parse_args()

    port = args.port or find_port()
    try:
        with serial.Serial(port, BAUD, timeout=0.1) as link:
            print(f"Connected to {port} at {BAUD}. Waiting for the board...")
            time.sleep(2)                    # opening the port can reset the NodeMCU
            link.reset_input_buffer()        # drop the boot-time junk
            if args.command:
                send(link, args.command)
                return
            print("Type int1..int8 (comma separated), off, or q to quit.")
            while True:
                command = input("> ").strip()
                if command.lower() == "q":
                    break
                if command:
                    send(link, command)
    except serial.SerialException as e:
        sys.exit(f"Serial error: {e}")
    except (KeyboardInterrupt, EOFError):
        print()


if __name__ == "__main__":
    main()
