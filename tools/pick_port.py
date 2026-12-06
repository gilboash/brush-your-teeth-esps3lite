# PlatformIO pre-script: find the CoreS3 by its USB serial number (= its MAC on the
# native USB-JTAG port) instead of a port name. Port names follow the USB socket, and
# other ESP32 boards from other projects share this Mac, so a fixed name can flash the
# wrong board. Listing ports doesn't open them, so no board gets reset.
Import("env")
from serial.tools import list_ports

COREs3_SERIAL = "DC:B4:D9:77:01:78"

def _find():
    for p in list_ports.comports():
        if (p.serial_number or "").upper() == COREs3_SERIAL:
            return p.device
    return None

def _guard(source, target, env):
    port = _find()
    if not port:
        others = ", ".join(f"{p.device} ({p.serial_number})" for p in list_ports.comports() if p.serial_number)
        print(f"\n*** CoreS3 {COREs3_SERIAL} is not connected. Refusing to upload. Connected: {others or 'none'}\n")
        env.Exit(1)
    env.Replace(UPLOAD_PORT=port)
    print(f"CoreS3 found on {port}")

def _ota_guard(source, target, env):
    # An OTA reboots the device: never do it while a kid is using it.
    import json, os, socket
    root = env.subst("$PROJECT_DIR")
    try:
        pw = json.load(open(os.path.join(root, "data", "config.json")))["ota_password"]
        s = socket.create_connection(("brushtimer.local", 2323), timeout=6)
        f = s.makefile("rwb")
        f.write((pw + "\nstate\n").encode()); f.flush()
        f.readline()
        st = f.readline().decode()
        s.close()
        quiet = int(st.split("quiet=")[1].split("s")[0])
        state = st.split("state=")[1].split()[0]
    except Exception as e:
        print(f"OTA guard: couldn't query device state ({e}); continuing")
        return
    if os.environ.get("OTA_FORCE") != "1" and (state != "IDLE" or quiet < 60):
        print(f"\n*** Device in use (state={state}, last presence {quiet}s ago). Not rebooting it. OTA_FORCE=1 to override.\n")
        env.Exit(1)
    print(f"OTA guard: device idle (quiet {quiet}s), uploading")

if env.GetProjectOption("upload_protocol", "") == "espota":
    for t in ("upload", "uploadfs"):
        env.AddPreAction(t, _ota_guard)
    Return()  # network upload, no USB port involved

port = _find()
if port:
    env.Replace(UPLOAD_PORT=port, MONITOR_PORT=port)
for t in ("upload", "uploadfs", "uploadfsota"):
    env.AddPreAction(t, _guard)
