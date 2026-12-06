#!/usr/bin/env python3
"""Like devctl.py, but over Wi-Fi (network console, brushtimer.local:2323)."""
import json, os, socket, struct, sys, time
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


class Console:
    """The device is in real use by the kids. By default, refuse to touch it unless it's
    idle and nobody has been in front of it for 60 s (pass force=True / --force to override)."""

    def __init__(self, host="brushtimer.local", force=False):
        pw = json.load(open(os.path.join(ROOT, "data", "config.json")))["ota_password"]
        self.s = socket.create_connection((host, 2323), timeout=8)
        self.f = self.s.makefile("rwb")
        if self.cmd(pw) != "OK auth":
            sys.exit("auth failed")
        st = self.cmd("state")
        quiet = int(st.split("quiet=")[1].split("s")[0])
        state = st.split("state=")[1].split()[0]
        if not force and (state != "IDLE" or quiet < 60):
            self.s.close()
            sys.exit(f"device in use (state={state}, last presence {quiet}s ago) - not touching it. Use --force to override.")

    def cmd(self, c):
        self.f.write((c + "\n").encode()); self.f.flush()
        if c.split()[0] in ("tap", "hold", "wave", "skip", "vol", "remind", "state", "resetstats") or not c.startswith(("shot", "snap", "stats")):
            return self.f.readline().decode().strip()

    def shot(self, path):
        self.f.write(b"shot\n"); self.f.flush()
        line = self.f.readline()
        while not line.startswith(b"SHOT "):
            line = self.f.readline()
        w, h = map(int, line.split()[1:3])
        data = self.f.read(w * h * 2)
        px = struct.unpack(f">{w*h}H", data)
        img = Image.new("RGB", (w, h))
        img.putdata([((p >> 11) << 3, ((p >> 5) & 63) << 2, (p & 31) << 3) for p in px])
        img.save(path)


if __name__ == "__main__":
    args = sys.argv[1:]
    force = "--force" in args
    args = [a for a in args if a != "--force"]
    c = Console(force=force)
    i = 0
    while i < len(args):
        a = args[i]
        if a == "shot":
            c.shot(args[i + 1]); print("saved", args[i + 1]); i += 2; continue
        if a.startswith("sleep"):
            time.sleep(float(a.split()[1])); i += 1; continue
        r = c.cmd(a)
        if r: print(r)
        i += 1
