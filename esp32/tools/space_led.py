#!/usr/bin/env python3
"""Press Space in this terminal to toggle the ESP32's LED.

Space is sent to the board over USB serial; the board answers
"LED ON" or "LED OFF". Other keys are ignored. Ctrl+C quits.
"""

import argparse
import os
import select
import sys
import termios
import threading
import tty

try:
    import serial
    from serial.tools import list_ports
except ImportError:
    sys.exit("pyserial is missing: see esp32/README.md")

# USB vendor IDs of the serial chips on ESP32 boards.
BOARD_VIDS = {
    0x303A: "Espressif USB",
    0x10C4: "CP210x",
    0x1A86: "CH34x",
    0x0403: "FTDI",
}


def find_port():
    ports = [p for p in list_ports.comports() if p.vid in BOARD_VIDS]
    if len(ports) == 1:
        return ports[0].device
    if not ports:
        seen = ", ".join(p.device for p in list_ports.comports()) or "none"
        sys.exit(f"No ESP32 board found (serial ports: {seen}).\n"
                 "Plug it in, or pass --port.")
    sys.exit("Several boards found, pick one with --port:\n" +
             "\n".join(f"  {p.device}  ({BOARD_VIDS[p.vid]})" for p in ports))


def open_port(name, baud):
    ser = serial.Serial()
    ser.port = name
    ser.baudrate = baud
    ser.timeout = 0.2
    # Leave DTR/RTS low: on ESP32 boards they drive reset and boot mode.
    ser.dtr = False
    ser.rts = False
    ser.open()
    return ser


def print_replies(ser, stop):
    """Copies what the board sends to the terminal."""
    while not stop.is_set():
        try:
            data = ser.read(256)
        except (serial.SerialException, OSError):
            if not stop.is_set():
                stop.set()
                os.write(1, b"\r\nboard disconnected\r\n")
            return
        if data:
            # The terminal is in raw mode, so lines need "\r\n".
            data = data.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
            os.write(1, data)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-p", "--port", help="serial port (default: find the board)")
    ap.add_argument("-b", "--baud", type=int, default=115200,
                    help="baud rate (default: 115200)")
    args = ap.parse_args()

    if not sys.stdin.isatty():
        sys.exit("Run this in a terminal: it reads keys as you press them.")

    port = args.port or find_port()
    try:
        ser = open_port(port, args.baud)
    except serial.SerialException as e:
        sys.exit(f"Cannot open {port}: {e}")
    print(f"Connected to {port}. Space = toggle LED, Ctrl+C = quit.")

    stop = threading.Event()
    reader = threading.Thread(target=print_replies, args=(ser, stop))
    reader.start()

    fd = sys.stdin.fileno()
    saved = termios.tcgetattr(fd)
    tty.setraw(fd)      # get each key at once, without echo
    try:
        while not stop.is_set():
            ready, _, _ = select.select([fd], [], [], 0.2)
            if not ready:
                continue
            keys = os.read(fd, 32)
            if b"\x03" in keys:                 # Ctrl+C
                break
            for _ in range(keys.count(b" ")):
                ser.write(b" ")
    except (serial.SerialException, OSError):
        os.write(1, b"\r\nboard disconnected\r\n")
    finally:
        stop.set()
        termios.tcsetattr(fd, termios.TCSADRAIN, saved)
        reader.join()
        ser.close()


if __name__ == "__main__":
    main()
