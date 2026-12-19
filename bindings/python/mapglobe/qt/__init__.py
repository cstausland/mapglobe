"""mapglobe.qt: MapGlobe's globe widget for PySide6.

GlobeWidget is a QWidget with the globe in it. The object items it draws are mapglobe's,
and are here too, so that one import is enough:

    from PySide6.QtWidgets import QApplication
    from mapglobe.qt import GlobeWidget, ShapeItem, circle

    app = QApplication([])
    globe = GlobeWidget()
    globe.add_object(ShapeItem([circle(10.75, 59.91, 5000.0)], closed=True,
                               colour="#c03050", fill_colour="#40c03050"), "zone")
    globe.show()
    app.exec()

OffscreenGlobe draws the globe off the screen, at a size in pixels, and hands back each
frame's colour and each pixel's distance from the eye.

The module is built against Qt 6.12 and uses the Qt libraries PySide6 has, so PySide6
must have the same minor version.
"""

import os
import sys

# PySide6 first: the module links the same Qt (6.12) and uses the libraries PySide6 has,
# Qt Network included. On Windows, PySide6's folder is where those libraries are found.
import PySide6
from PySide6 import QtCore, QtGui, QtNetwork, QtWidgets  # noqa: F401

if sys.platform == "win32":
    os.add_dll_directory(os.path.dirname(os.path.abspath(PySide6.__file__)))

from mapglobe import *  # noqa: F401,F403,E402
from mapglobe import __all__ as _items  # noqa: E402
from mapglobe.qt import _qt  # noqa: E402

if sys.platform != "win32":
    from mapglobe._sqlite_library import check_module  # noqa: E402
    check_module(_qt)
from mapglobe.qt.widget import GlobeWidget  # noqa: E402
from mapglobe.qt.offscreen import OffscreenGlobe  # noqa: E402

__all__ = ["GlobeWidget", "OffscreenGlobe"] + _items
