#!/usr/bin/env python3
"""Drive the toothbrush timer over USB serial (no reset on open).

  tools/devctl.py "tap 160 120" state         send commands, print replies
  tools/devctl.py shot out.png                 screenshot to PNG
"""
import struct, sys, time
import serial
from PIL import Image

CORES3_SERIAL = "DC:B4:D9:77:01:78"


def find_port():
    from serial.tools import list_ports
    for p in list_ports.comports():
        if (p.serial_number or "").upper() == CORES3_SERIAL:
            return p.device
    sys.exit(f"CoreS3 {CORES3_SERIAL} not connected (won't touch other boards)")


def open_port():
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = find_port(), 115200, 0.3
    s.dtr = s.rts = False  # don't reset the board
    s.open()
    time.sleep(4)  # macOS toggles DTR/RTS on open, which resets the board; wait for boot
    s.reset_input_buffer()
    return s


def shot(s, path):
    s.write(b"shot\n")
    buf, deadline = b"", time.time() + 5
    while b"SHOT " not in buf and time.time() < deadline:
        buf += s.read(4096)
    i = buf.index(b"SHOT ")
    j = buf.index(b"\n", i)
    w, h = map(int, buf[i + 5:j].split())
    data = buf[j + 1:]
    while len(data) < w * h * 2 and time.time() < deadline + 5:
        data += s.read(w * h * 2 - len(data))
    px = struct.unpack(f">{w*h}H", data[:w * h * 2])
    img = Image.new("RGB", (w, h))
    img.putdata([((p >> 11) << 3, ((p >> 5) & 63) << 2, (p & 31) << 3) for p in px])
    img.save(path)
    print("saved", path)


def main():
    s = open_port()
    args = sys.argv[1:]
    k = 0
    while k < len(args):
        a = args[k]
        if a == "shot":
            shot(s, args[k + 1]); k += 2; continue
        if a == "now":  # set the device clock to this computer's time
            a = f"time {int(time.time())}"
        if a.startswith("sleep"):
            time.sleep(float(a.split()[1])); k += 1; continue
        s.write((a + "\n").encode())
        time.sleep(0.25)
        out = s.read(4096).decode(errors="replace").strip()
        for line in out.splitlines():
            if line.startswith(("OK", "ERR", "STATS")):
                print(line)
        k += 1


if __name__ == "__main__":
    main()
