"""OffscreenGlobe: a globe drawn off the screen, without a widget.

It draws frames of a stated size in pixels from its own camera, with a GPU device of its
own, and hands back each frame's colour and each pixel's distance from the eye as numpy
arrays. Its other calls are GlobeWidget's (QtGlobeCalls): layers, objects, the camera, the
look.
"""

from PySide6.QtGui import QImage

from mapglobe.qt import _qt as core
from mapglobe.qt.widget import QtGlobeCalls


class OffscreenGlobe(QtGlobeCalls):
    """A globe drawn width x height pixels large, off the screen, from its own camera
    (set_camera_pose, apply_view_state, ...).

    pixel_ratio: device pixels a logical pixel (lines, points and labels as wide as a
    widget's at that ratio; 1 for a sensor's image). tiles_dir and tile_set_name are
    GlobeWidget's. It draws with Direct3D 11 on Windows, Metal on macOS and OpenGL
    elsewhere, which needs a QGuiApplication (or a QApplication). Tiles, heights and images
    come through Qt's event loop: settle() runs it while it waits for them. ValueError as
    set_size."""

    def __init__(self, width, height, pixel_ratio=1.0, tiles_dir="", tile_set_name=""):
        self.offscreen = core.OffscreenGlobe(width, height, pixel_ratio, tiles_dir or "",
                                             tile_set_name or "")
        self.globe = self.offscreen.view
        self.attribution_overlay = False

    def is_valid(self):
        """False when no GPU device could be made (error() says why): render() then gives
        empty frames."""
        return self.offscreen.is_valid()

    def error(self):
        return self.offscreen.error()

    def set_size(self, width, height, pixel_ratio=1.0):
        """The frames' size in pixels. ValueError for a side under 1 pixel or over the
        device's largest texture, or a pixel ratio that is not above 0."""
        self.offscreen.set_size(width, height, pixel_ratio)

    def size(self):
        """(width, height) in pixels."""
        return self.offscreen.width(), self.offscreen.height()

    def pixel_ratio(self):
        return self.offscreen.pixel_ratio()

    def settle(self, timeout_ms=30000):
        """Draw frames, running Qt's event loop between them, until nothing is on its way
        (is_busy) or timeout_ms has passed. True when nothing is."""
        return self.offscreen.settle(timeout_ms)

    def render(self, ranges=True):
        """Draw a frame and read it back: (rgba, ranges).

        rgba: a height x width x 4 uint8 array, the top row first, as a widget shows it.
        ranges: a height x width float32 array, each pixel's distance from the eye in
        metres, to the ground or the opaque mesh or model drawn there, within the depth
        buffer's precision; inf where there is none (space, the sky, and what only lines,
        points and labels cover). None when not asked for, or the device cannot draw it.
        Without a GPU device both are empty."""
        return self.offscreen.render(ranges)

    def render_image(self):
        """A frame as a QImage (Format_RGBA8888)."""
        rgba, _ = self.offscreen.render(False)
        height, width = rgba.shape[:2]
        return QImage(rgba.tobytes(), width, height, width * 4,
                      QImage.Format.Format_RGBA8888).copy()

    def save_image(self, path):
        return self.render_image().save(path)
