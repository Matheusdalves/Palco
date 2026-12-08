"""Gera resources/mac/Palco.icns a partir do PNG 1024 px da logo (precisa do Pillow).

    python tools/make_icns.py caminho/palco-icon-1024.png
"""
import sys
from pathlib import Path

from PIL import Image

src = Path(sys.argv[1])
out = Path(__file__).resolve().parent.parent / "resources" / "mac" / "Palco.icns"
img = Image.open(src).convert("RGBA")
img.save(out, sizes=[(16, 16), (32, 32), (64, 64), (128, 128), (256, 256), (512, 512), (1024, 1024)])
print(out)
