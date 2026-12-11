#!/usr/bin/env python3
"""Encode the existing Editroom app artwork as a multi-size Windows icon."""
from io import BytesIO
from pathlib import Path
from struct import pack

from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
ARTWORK = ROOT / 'Editroom/Assets.xcassets/AppIcon.appiconset/icon_512x512@2x.png'
OUTPUT = ROOT / 'scripts/windows/Editroom.ico'
SIZES = (16, 24, 32, 48, 64, 128, 256)

with Image.open(ARTWORK) as original:
    artwork = original.convert('RGBA')
    images = []
    for size in SIZES:
        png = BytesIO()
        artwork.resize((size, size), Image.Resampling.LANCZOS).save(png, format='PNG')
        images.append(png.getvalue())

offset = 6 + 16 * len(images)
header = bytearray(pack('<HHH', 0, 1, len(images)))
for size, image in zip(SIZES, images):
    header += pack('<BBBBHHII', size % 256, size % 256, 0, 0, 1, 32, len(image), offset)
    offset += len(image)
OUTPUT.write_bytes(header + b''.join(images))
