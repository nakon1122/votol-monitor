# Finds the COM port of the board for the FLASH_*.bat scripts (Windows).
#   py -3.11 tools\find_port.py <chip> <out file> [--new]
# chip: esp32 / esp32s3 / esp32p4. Writes the port (e.g. COM7) into <out file>.
#  1. lists the serial ports and keeps the ones on a USB bridge an ESP32 board uses
#  2. one left: that is it.  None: waits up to 60 s for a board to be plugged in.
#  3. several: asks each one which chip it is (esptool) and keeps the matching chip;
#     still several: a numbered list to pick from.
# --new: the board was just re-plugged (BOOT held): takes the port that appears.
# Messages go to the console in Thai and English; exit code 1 = not found.
import os, subprocess, sys, time

# USB vendor:product of the bridges on ESP32 boards
KNOWN = {
    (0x303A, None): "ESP32 USB",          # Espressif native USB (S3 / P4 / C3 ...)
    (0x1A86, 0x7523): "CH340",            # CYD 3.5"
    (0x1A86, 0x55D3): "CH343",            # S3 DevKitC-1 UART port, P4 boards
    (0x1A86, 0x55D4): "CH9102",
    (0x1A86, None): "WCH USB-serial",
    (0x10C4, 0xEA60): "CP210x",
    (0x0403, None): "FTDI",
}
CHIP_NAME = {"esp32": "ESP32", "esp32s3": "ESP32-S3", "esp32p4": "ESP32-P4"}


def say(th, en=""):
    try:
        print(th + ("  /  " + en if en else ""), flush=True)
    except UnicodeEncodeError:      # console without Thai: English only
        print(en or th.encode("ascii", "replace").decode(), flush=True)


def bridge(p):
    vid, pid = getattr(p, "vid", None), getattr(p, "pid", None)
    if vid is None:
        return None
    return KNOWN.get((vid, pid)) or KNOWN.get((vid, None))


def candidates(ports):
    return [p for p in ports if bridge(p)]


def ask_chip(port, run=subprocess.run):
    """Which chip answers on this port? '' if none (busy / not an ESP32)."""
    try:
        r = run([sys.executable, "-m", "esptool", "--port", port, "--before", "default_reset",
                 "--after", "hard_reset", "--connect-attempts", "2", "chip_id"],
                capture_output=True, text=True, timeout=25)
    except Exception:
        return ""
    out = (r.stdout or "") + (r.stderr or "")
    det = chip = ""
    for line in out.splitlines():
        t = line.strip()
        if t.startswith("Detecting chip type...") and not det:
            det = t.split("...", 1)[1].strip()
        elif t.startswith("Chip is ") and not chip:
            chip = t[8:].strip()
        elif t.startswith("Chip type:") and not chip:
            chip = t[10:].strip()
    if det and det.lower() != "unsupported detection protocol, switching and trying again":
        return det
    return chip


def chip_matches(found, chip):
    want = CHIP_NAME.get(chip, chip).upper()
    got = found.upper().replace(" ", "")
    if not got:
        return False
    if want == "ESP32":   # plain ESP32 (ESP32-D0WD...) only: not ESP32-S3 / -C3 / -H2 / -P4
        return got.startswith("ESP32") and not got.startswith(("ESP32-S", "ESP32-C", "ESP32-H", "ESP32-P"))
    return got.startswith(want.replace(" ", ""))


def pick(chip, list_ports, run=subprocess.run, wait=90, ask=input, new=False, sleep=time.sleep):
    before = {p.device for p in list_ports()}
    if new:   # re-plugged in download mode: wait for the port to go and come back (or a new one)
        say("รอเสียบบอร์ดใหม่ (กด BOOT ค้างไว้ตอนเสียบ)...", "waiting for the board to be re-plugged with BOOT held")
        gone = False
        for _ in range(wait * 2):
            c = candidates(list_ports())
            now = {p.device for p in c}
            if before - now:
                gone = True
            fresh = [p for p in c if p.device not in before or gone]
            if fresh:
                sleep(1.5)            # let Windows finish installing the port
                return fresh[0].device
            sleep(0.5)
        c = candidates(list_ports())
        return c[0].device if len(c) == 1 else ""
    c = candidates(list_ports())
    if not c:
        say("ไม่เจอบอร์ด เสียบสาย USB ของบอร์ดตอนนี้ (รอ %d วินาที)..." % wait, "no board found, plug the USB cable in now")
        for _ in range(wait * 2):
            sleep(0.5)
            c = candidates(list_ports())
            if c:
                sleep(1.5)            # let Windows finish installing the port
                c = candidates(list_ports())
                break
    if not c:
        say("ไม่เจอบอร์ด: ลองสายอื่น (ต้องเป็นสายที่ส่งข้อมูลได้) หรือลงไดรเวอร์ CH340/CH343",
            "no board: try another cable (data cable) or install the CH340/CH343 driver")
        return ""
    if len(c) == 1:
        p = c[0]
        say("เจอบอร์ดที่ %s (%s)" % (p.device, bridge(p)), "found")
        return p.device
    say("เจอหลายพอร์ต กำลังตรวจว่าตัวไหนเป็น %s ..." % CHIP_NAME.get(chip, chip), "several ports, checking which one is the board")
    match = []
    for p in c:
        got = ask_chip(p.device, run)
        say("  %s: %s" % (p.device, got or "-"))
        if chip_matches(got, chip):
            match.append(p)
    if len(match) == 1:
        say("ใช้ %s" % match[0].device, "using")
        return match[0].device
    show = match or c
    say("เลือกพอร์ตของบอร์ด:", "pick the board's port")
    for i, p in enumerate(show, 1):
        say("  %d) %s  %s" % (i, p.device, getattr(p, "description", "") or bridge(p)))
    a = ask("พิมพ์เลข 1-%d แล้วกด Enter: " % len(show)).strip()
    if a.isdigit() and 1 <= int(a) <= len(show):
        return show[int(a) - 1].device
    if a.upper().startswith("COM"):
        return a.upper()
    return ""


def main(argv):
    if len(argv) < 3:
        print("usage: find_port.py <esp32|esp32s3|esp32p4> <out file> [--new]")
        return 1
    chip, out = argv[1], argv[2]
    try:
        from serial.tools import list_ports
    except ImportError:
        say("ยังไม่มี pyserial", "pyserial missing")
        return 1
    port = pick(chip, list_ports.comports, new="--new" in argv)
    if not port:
        return 1
    with open(out, "w") as f:
        f.write(port)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
