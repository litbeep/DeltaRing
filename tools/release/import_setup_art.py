# /// script
# requires-python = ">=3.11"
# dependencies = ["numpy", "pefile", "pillow", "pycdlib"]
# ///
"""Takes the pictures and sounds of DeltaRing Setup from the disc of Halo for Windows (2003).

    uv run tools/release/import_setup_art.py D:\\path\\to\\HALO.iso

They belong to Microsoft. Only one thing is changed: the companies' logos at the bottom of two
screens are replaced by background, because this Setup isn't theirs.
"""

from __future__ import annotations

import io
from pathlib import Path
import sys

import numpy as np
import pefile
from PIL import Image, ImageFilter
import pycdlib

OUT = Path(__file__).resolve().parents[2] / "release" / "installer" / "art"
# The companies' logos (left, top, right, bottom). The left one is covered from another screen with the
# same background; the others aren't free on any, so their blue pixels are filled from around them.
LOGO_LEFT = (6, 442, 110, 476)
LOGO_MIDDLE = (278, 442, 376, 476)
LOGO_RIGHT = (541, 442, 636, 476)

PICTURES = {
    "BUTTON_MAIN.PNG": "button.png",
    "BUTTON_CLOSE.PNG": "close.png",
    "BUTTON_MINIMIZE.PNG": "minimize.png",
    "SPRITE_PROGRESS.PNG": "progress.png",
    "FRAME_BILLBOARDS.PNG": "billboards.png",
    "05_SCREEN_FILECOPY.PNG": "filecopy.png",
}
WITH_LOGOS = {"01_SCREEN_AUTORUN.PNG": "autorun.png", "06_SCREEN_COMPLETE.PNG": "complete.png"}
SOUNDS = {
    "SFX_AUTORUN.WAV": "opening.wav",
    "SFX_AUTORUN2.WAV": "filecopy.wav",
    "SFX_AUTORUN3.WAV": "complete.wav",
    "SFX_BUTTONROLLOVER.WAV": "rollover.wav",
    "SFX_BUTTONCLICK.WAV": "click.wav",
}


def read_iso(iso: pycdlib.PyCdlib, wanted: str) -> bytes:
    """A file by its path, whatever the case and the ISO 9660 version suffix."""
    for folder, _, files in iso.walk(iso_path="/"):
        for name in files:
            path = f"{folder.rstrip('/')}/{name}"
            if path.split(";")[0].lower() == wanted.lower():
                data = io.BytesIO()
                iso.get_file_from_iso_fp(data, iso_path=path)
                return data.getvalue()
    raise SystemExit(f"{wanted} isn't on this disc")


def resources(dll: bytes) -> dict[str, bytes]:
    pe = pefile.PE(data=dll)
    found = {}
    for kind in pe.DIRECTORY_ENTRY_RESOURCE.entries:
        for entry in kind.directory.entries:
            if entry.name is not None:
                place = entry.directory.entries[0].data.struct
                found[str(entry.name).upper()] = pe.get_data(place.OffsetToData, place.Size)
    return found


def without_blue(area: Image.Image) -> Image.Image:
    """The area without a logo's blue pixels; what is around them grows in, ring onto ring, black onto black."""
    a = np.asarray(area, dtype=float).copy()
    logo = Image.fromarray(((a[..., 2] - a[..., 0] > 10) * 255).astype(np.uint8))
    hole = np.asarray(logo.filter(ImageFilter.MaxFilter(3))) > 0
    a[hole] = 0
    known = ~hole
    while not known.all():
        total = np.zeros_like(a)
        count = np.zeros(known.shape)
        for dy, dx in ((-1, 0), (1, 0), (0, -1), (0, 1)):
            k = np.roll(known, (dy, dx), (0, 1))
            k[{-1: -1, 1: 0}[dy] if dy else slice(None), {-1: -1, 1: 0}[dx] if dx else slice(None)] = False
            total += np.roll(a, (dy, dx), (0, 1)) * k[..., None]
            count += k
        grow = ~known & (count > 0)
        a[grow] = total[grow] / count[grow][:, None]
        known |= grow
    return Image.fromarray(a.astype(np.uint8))


def main() -> None:
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    iso = pycdlib.PyCdlib()
    iso.open(sys.argv[1])
    try:
        files = resources(read_iso(iso, "/SetupENU.dll"))
        icon = read_iso(iso, "/Setup/halo1.ico")
    finally:
        iso.close()

    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "setup.ico").write_bytes(icon)
    for source, target in {**PICTURES, **SOUNDS}.items():
        (OUT / target).write_bytes(files[source])
    clean = Image.open(io.BytesIO(files["07_SCREEN_ADDREMOVE.PNG"])).convert("RGB")
    for source, target in WITH_LOGOS.items():
        screen = Image.open(io.BytesIO(files[source])).convert("RGB")
        screen.paste(clean.crop(LOGO_LEFT), LOGO_LEFT[:2])
        for box in (LOGO_MIDDLE, LOGO_RIGHT):
            screen.paste(without_blue(screen.crop(box)), box[:2])
        screen.save(OUT / target, optimize=True)
    for f in sorted(OUT.iterdir()):
        print(f"{f.name}: {f.stat().st_size:,} bytes")


if __name__ == "__main__":
    main()
