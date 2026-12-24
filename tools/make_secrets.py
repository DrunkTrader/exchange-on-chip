"""Create the relay's private files in a folder that Git ignores. Never replaces existing ones.

  key.pem, cert.pem  the relay's own TLS key and certificate, which the chip checks against its copy
  chip_token         the chip shows this to the relay
  admin_token        needed for the /admin commands

usage: python make_secrets.py [FOLDER, default secrets]        needs openssl on the PATH
"""
import secrets
import subprocess
import sys
from pathlib import Path

folder = Path(sys.argv[1] if len(sys.argv) > 1 else "secrets")
if folder.exists():
    sys.exit(f"FAIL: {folder} exists. Delete it yourself if you really want new secrets.")
folder.mkdir(mode=0o700, parents=True)
# The chip pins this exact certificate, so nobody else has to sign it and ten years is fine.
subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
                "-nodes", "-days", "3650", "-subj", "/CN=exchange-relay",
                "-addext", "subjectAltName=DNS:exchange-relay",
                "-keyout", folder / "key.pem", "-out", folder / "cert.pem"],
               check=True, stderr=subprocess.DEVNULL)
for name in ("chip_token", "admin_token"):
    (folder / name).write_text(secrets.token_hex(32) + "\n", newline="\n")
print(f"PASS: wrote key.pem, cert.pem, chip_token and admin_token to {folder}")
