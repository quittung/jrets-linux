"""Looking at the game window: a screenshot, and a coarse guess at what it shows.

The guess uses only colour statistics of the picture, no reference images."""
from __future__ import annotations

import io
import subprocess

import numpy as np
from PIL import Image, ImageStat

_display = None


def capture(window: int) -> Image.Image | None:
    """The window's contents as an RGB image, or None."""
    global _display
    # Straight from the X server: about 0.04 s for 1920x1080.
    try:
        from Xlib import X, display
        if _display is None:
            _display = display.Display()
        win = _display.create_resource_object("window", window)
        geo = win.get_geometry()
        raw = win.get_image(0, 0, geo.width, geo.height, X.ZPixmap, 0xFFFFFFFF)
        return Image.frombytes("RGB", (geo.width, geo.height), raw.data, "raw", "BGRX")
    except Exception:
        _display = None
    # Fallback: ImageMagick. -depth 8, because Pillow needs seconds to read
    # the 16-bit picture it writes by default.
    try:
        proc = subprocess.run(["import", "-silent", "-window", hex(window), "-depth", "8", "ppm:-"], check=False,
                              stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=10)
        if proc.returncode == 0 and proc.stdout:
            return Image.open(io.BytesIO(proc.stdout)).convert("RGB")
    except Exception:
        pass
    return None


def classify(image: Image.Image) -> str:
    """"menu" (the main menu), "white", "black", "video" (anything with a
    picture: intro, line list, the mod's loading panel, a route) or "unknown"."""
    rgb = image.convert("RGB")
    width, height = rgb.size
    stat = ImageStat.Stat(rgb)
    mean = sum(stat.mean) / 3.0
    std = sum(stat.stddev) / 3.0
    arr = np.array(rgb).astype(int)

    def crop(x1, y1, x2, y2):
        return arr[int(height * y1):int(height * y2), int(width * x1):int(width * x2), :]

    def green(region) -> float:
        return float(((region[:, :, 1] > 90) & (region[:, :, 1] - region[:, :, 0] > 25)
                      & (region[:, :, 1] - region[:, :, 2] > 15)).mean())

    def yellow(region) -> float:
        return float(((region[:, :, 0] > 110) & (region[:, :, 1] > 90) & (region[:, :, 2] < 80)
                      & (abs(region[:, :, 0] - region[:, :, 1]) < 85)).mean())

    # The main menu has a large green button and a yellow one in fixed places,
    # and a green logo top left. Intro footage has none of them.
    menu = 0.55 * green(crop(0.54, 0.35, 0.73, 0.46)) + 0.35 * yellow(crop(0.73, 0.35, 0.91, 0.46)) \
        + 0.10 * green(crop(0.04, 0.04, 0.31, 0.21))
    if menu >= 0.45:
        return "menu"
    if mean > 240.0 and std < 18.0:
        return "white"
    if mean < 8.0 and std < 18.0:
        return "black"
    if std >= 25.0 and mean >= 15.0:
        return "video"
    return "unknown"
