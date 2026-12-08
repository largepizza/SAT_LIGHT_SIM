"""make_app_ico.py — rebuild resources/windows/app.ico from assets/icon.png.

The Windows exe embeds app.ico as its GLFW_ICON resource (resources/windows/app.rc): Explorer's file icon,
the window and the taskbar all come from it. Linux reads assets/icon.png at runtime. So after changing
assets/icon.png, run this and rebuild, or the exe keeps the old icon.

    python tools/make_app_ico.py
"""
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "assets" / "icon.png"
DST = ROOT / "resources" / "windows" / "app.ico"
SIZES = [16, 24, 32, 48, 64, 128, 256]


def main():
    im = Image.open(SRC).convert("RGBA")
    if im.size != (256, 256):
        im = im.resize((256, 256), Image.LANCZOS)
    im.save(DST, format="ICO", sizes=[(s, s) for s in SIZES])
    print(f"wrote {DST.relative_to(ROOT)} ({', '.join(map(str, SIZES))} px) from {SRC.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
