"""Store the Wi-Fi details and the relay's address, certificate and token on the board.

Reads the Wi-Fi name and password as two lines from stdin, so neither shows up in a command line, a
file in this repo, or the firmware image. The temporary files are deleted. On the board everything is
stored unencrypted, so anyone who holds the board can read it. Replaces all earlier settings.

usage (ESP-IDF shell): <two lines> | python provision.py PORT RELAY[:PORT] [SECRETS_FOLDER]
The relay's own port is 8443, used if none is given. Behind a proxy it is 443, see docs/DEPLOY.md.
"""
import csv
import os
import subprocess
import sys
import tempfile
from pathlib import Path

# Must match the nvs line of the partition table (partitions_singleapp_large.csv in ESP-IDF).
OFFSET, SIZE = "0x9000", "0x6000"

port = sys.argv[1]
host, _, relay_port = sys.argv[2].partition(":")
relay_port = relay_port or "8443"
relay = Path(sys.argv[3] if len(sys.argv) > 3 else Path(__file__).parent / "../secrets")
lines = [line.rstrip("\r\n") for line in sys.stdin.readlines()]
if len(lines) < 2 or not lines[0] or len(lines[0]) > 32 or not 8 <= len(lines[1]) <= 63:
    sys.exit("FAIL: expected a name of 1 to 32 characters, then a password of 8 to 63")

generator = Path(os.environ["IDF_PATH"]) / "components/nvs_flash/nvs_partition_generator/nvs_partition_gen.py"
with tempfile.TemporaryDirectory() as folder:
    table, image = Path(folder) / "wifi.csv", Path(folder) / "wifi.bin"
    with table.open("w", newline="", encoding="utf-8") as file:
        csv.writer(file).writerows([
            ("key", "type", "encoding", "value"),
            ("wifi", "namespace", "", ""),
            ("ssid", "data", "string", lines[0]),
            ("password", "data", "string", lines[1]),
            ("relay", "namespace", "", ""),
            ("host", "data", "string", host),
            ("port", "data", "string", relay_port),
            ("cert", "data", "string", (relay / "cert.pem").read_text()),
            ("token", "data", "string", (relay / "chip_token").read_text().strip()),
        ])
    subprocess.run([sys.executable, generator, "generate", table, image, SIZE],
                   check=True, stdout=subprocess.DEVNULL)
    subprocess.run([sys.executable, "-m", "esptool", "--chip", "esp32s3", "-p", port,
                    "write_flash", OFFSET, image], check=True)
print(f"PASS: Wi-Fi details and the relay at {host}:{relay_port} stored on the board")
