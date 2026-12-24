"""Fail unless the built bootloader calls the XM25QH128A overrides.

usage (ESP-IDF shell): python check_bootloader_fix.py [bootloader.elf]
"""
import re
import subprocess
import sys
from pathlib import Path

default = Path(__file__).parent / "build/bootloader/bootloader.elf"
elf = sys.argv[1] if len(sys.argv) > 1 else str(default)
asm = subprocess.run(
    ["xtensa-esp32s3-elf-objdump", "-d", elf], check=True, capture_output=True, text=True
).stdout

caller = None
bad, good = [], 0
for line in asm.splitlines():
    if m := re.match(r"[0-9a-f]+ <(.+)>:", line):
        caller = m[1]
    elif m := re.search(r"call\d+\s+\S+ <(\S*(?:xmc_startup|flash_unlock)\S*)>", line):
        inside_fix = caller in ("__wrap_bootloader_flash_xmc_startup", "bootloader_flash_unlock")
        stock = m[1] in ("bootloader_flash_xmc_startup", "bootloader_flash_unlock_default")
        print(f"{caller} -> {m[1]}")
        good += not stock
        if stock and not inside_fix:
            bad.append(line.strip())
if bad or good < 2:
    sys.exit("FAIL: the bootloader still uses the stock flash check. Do not flash it.")
print("PASS: the bootloader uses the XM25QH128A fix")
