"""Reset the board and print what it says. Writes nothing to the board.

usage (ESP-IDF shell): python read_report.py PORT            until the benchmark's report ends
                       python read_report.py PORT SECONDS    for that long, for the exchange
"""
import sys
import time

import serial
from esptool.reset import HardReset

SECONDS = int(sys.argv[2]) if len(sys.argv) > 2 else None
TIMEOUT_S = SECONDS or 180
END = b"END OF REPORT"

port = serial.Serial(sys.argv[1], 115200, timeout=0.1)
port.dtr = False  # with DTR set, the chip's USB port ignores the reset signal on RTS
HardReset(port, uses_usb=True)()
output = bytearray()
deadline = time.monotonic() + TIMEOUT_S
while END not in output and time.monotonic() < deadline:
    try:
        output += port.read(4096)
    except serial.SerialException:  # the USB port can vanish for a moment during a reset
        time.sleep(0.2)
        try:
            port.close()
            port.open()
        except serial.SerialException:
            pass
port.close()

print(output.decode("ascii", "backslashreplace"))
if SECONDS:
    sys.exit()
if END not in output:
    sys.exit(f"FAIL: no complete report within {TIMEOUT_S} s")
if b": PASS" not in output:
    sys.exit("FAIL: the event hash differs from the PC")
