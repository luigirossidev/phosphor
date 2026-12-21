#!/usr/bin/env python3
"""Joins the app and the asset pack into the one file the FreeClock portal serves (firmware/src/core/Ota.h).

usage: tools/pack_ota.py <app.bin> <assets.bin> <out.bin>

The release number is FW_CODE in firmware/src/core/Ota.h: publish the file on the portal under that same number.
"""
import hashlib
import os
import re
import struct
import sys

APP_MAX = 0x480000  # firmware/partitions.csv
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

app_path, pack_path, out = sys.argv[1:4]
src = open(os.path.join(ROOT, 'firmware', 'src', 'core', 'Ota.h')).read()
release = int(os.environ.get('FW_CODE') or re.search(r'#define FW_CODE (\d+)', src).group(1))
device = re.search(r'#define OTA_DEVICE "(\w+)"', src).group(1).encode()
app, pack = open(app_path, 'rb').read(), open(pack_path, 'rb').read()
if app[:1] != b'\xe9' or len(app) > APP_MAX:
    sys.exit(f'{app_path}: not an app image, or too big')
if pack[:4] != b'PHPK' or struct.unpack_from('<I', pack, 8)[0] != len(pack):
    sys.exit(f'{pack_path}: not an asset pack')

# The pack's digest leaves out its version string (bytes 12-27), which changes with every build: assets::digest
digest = hashlib.sha256(pack[:12] + bytes(16) + pack[28:]).digest()
head = struct.pack('<4sHHIII16s', b'FCWO', 1, 0, release, len(app), len(pack), device) + hashlib.sha256(app).digest() + digest
assert len(head) == 100
with open(out, 'wb') as f:
    f.write(head + app + pack)
print(f'{out}: release {release}, {100 + len(app) + len(pack)} bytes')
