"""The app's own look for videos: the Midnight UI theme, read from the app's palette.

`midnight()` parses src/simulations/UIPalette.h (the X-macro table's Midnight column), so a video takes the colours
the app draws with and follows them when they change. `theme.use("midnight")` applies it to every vidkit helper.

The rules of the look (the app in Midnight mode):
  * a black frame; panels are black at 88% opacity with a hairline border (Pal::popupBg / popupBorder);
  * text is white (Pal::textBright) or the UI's light grey (Pal::textPrimary); secondary text Pal::textDim;
  * icons are the app's white pixel icons (assets/icons/ui), never recoloured;
  * the HUD's red (Pal::btnAccent, and its brighter line form Pal::speedFwd) marks the one thing being pointed at;
    amber (Pal::reticule) is sunlight and selection; cyan (Pal::trkYou) is the observer;
  * one line of text per scene, in a HUD strip along the bottom. No headings, no sublines.
"""
from __future__ import annotations

import re
from functools import lru_cache
from pathlib import Path

from . import env

PALETTE_H = env.REPO / "src" / "simulations" / "UIPalette.h"
ICONS = env.REPO / "assets" / "icons" / "ui"

# The Midnight column as of 2026-11-30, used only when the header cannot be read.
_FALLBACK = {
    "panelBg": (0, 0, 0, 225), "popupBg": (1, 1, 2, 235), "popupBorder": (34, 34, 38, 255),
    "windowBorder": (255, 255, 255, 16), "divider": (26, 26, 27, 120), "cardBg": (3, 3, 4, 225),
    "cardBorder": (24, 24, 26, 255), "plotBg": (2, 2, 3, 255), "textPrimary": (205, 205, 210, 255),
    "textBright": (255, 255, 255, 255), "textDim": (130, 130, 135, 200), "textHint": (72, 72, 76, 160),
    "textSection": (155, 155, 165, 200), "textWarn": (230, 190, 120, 255), "textOk": (120, 220, 140, 255),
    "btnAccent": (150, 20, 20, 240), "speedFwd": (200, 55, 55, 220), "reticule": (255, 205, 60, 230),
    "trkYou": (90, 220, 255, 255), "trkWork": (64, 128, 230, 255), "trkLine": (240, 140, 40, 255),
    "trkMarkerUser": (235, 110, 255, 255),
}


@lru_cache(maxsize=1)
def midnight() -> dict[str, tuple[int, int, int, int]]:
    """Pal:: name -> (r, g, b, a) of the Midnight theme (the fourth UIC() of each X(...) row)."""
    pal = dict(_FALLBACK)
    try:
        src = PALETTE_H.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return pal
    uic = r"UIC\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\)"
    for m in re.finditer(r"X\(\s*(\w+)\s*,\s*" + r"\s*,\s*".join([uic] * 4) + r"\s*\)", src):
        g = m.groups()
        pal[g[0]] = tuple(int(v) for v in g[13:17])
    return pal


def hexc(name: str) -> str:
    r, g, b, _ = midnight()[name]
    return f"#{r:02x}{g:02x}{b:02x}"


def alpha(name: str) -> float:
    return midnight()[name][3] / 255.0


def icon(name: str) -> Path:
    """An app icon by its short name: icon("observer") -> assets/icons/ui/pixel--observer.png."""
    p = ICONS / f"pixel--{name}.png"
    if not p.exists():
        raise FileNotFoundError(p)
    return p
