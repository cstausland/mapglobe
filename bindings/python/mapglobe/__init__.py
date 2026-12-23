"""MapGlobe: a 3D globe for Qt, C++ and Python.

This package needs no Qt: the globe, which a web browser draws (Globe), the object items it
shows, the outlines a 2D map draws for them (map_outline), ready-made outlines (circle,
ellipse, sector, annulus, corridor) and the star catalogue.

- mapglobe.qt: the globe as a Qt widget, GlobeWidget (PySide6), with the same items.
- mapglobe.heights: the height layer, without Qt.

    import mapglobe

    ring = mapglobe.circle(10.75, 59.91, 5000.0)          # 5 km round Oslo
    zone = mapglobe.ShapeItem([ring], closed=True, colour="#c03050",
                              fill_colour="#40c03050")      # #AARRGGBB: a quarter opaque
"""

import functools
import importlib.util
import os
import sys

if sys.platform == "win32":
    # The modules need Microsoft's C++ runtime (msvcp140.dll), which Python does not have
    # and PySide6, a requirement, does: its folder is searched, and nothing of Qt is loaded
    _pyside = importlib.util.find_spec("PySide6")
    if _pyside is not None and _pyside.submodule_search_locations:
        os.add_dll_directory(list(_pyside.submodule_search_locations)[0])
else:
    # Before the module: built against the SQLite library Python's sqlite3 uses
    # (MAPGLOBE_SQLITE=python), the module needs that library loaded
    import sqlite3  # noqa: F401

from mapglobe import _core  # noqa: E402
from mapglobe._core import (MOD_ALT, MOD_CTRL, MOD_SHIFT, ConeItem,  # noqa: F401,E402
                            CornerFrame, Grid3DItem, GridItem, ImageItem, LabelItem,
                            LocalFrame, LonLatFrame, MeshItem, ModelItem, NodeMove,
                            PointSetItem, PolarFrame, ShapeItem, SphereItem, Star,
                            StarCatalogue, annulus, circle, corridor, ellipse, map_outline,
                            read_star_catalogue, sector)
from mapglobe._globe import Globe, Signal  # noqa: E402

if sys.platform != "win32":
    from mapglobe._sqlite_library import check_module  # noqa: E402
    check_module(_core)

__version__ = _core.__version__

__all__ = [
    "MOD_ALT", "MOD_CTRL", "MOD_SHIFT", "ConeItem", "CornerFrame", "Globe", "Grid3DItem",
    "GridItem", "ImageItem", "LabelItem", "LocalFrame", "LonLatFrame", "MeshItem", "ModelItem",
    "NodeMove", "PointSetItem", "PolarFrame", "ShapeItem", "Signal", "SphereItem", "Star",
    "StarCatalogue", "annulus", "circle", "corridor", "ellipse", "map_outline",
    "read_star_catalogue", "sector", "star_catalogue",
]

DATA = os.path.join(os.path.dirname(os.path.abspath(__file__)), "data")


@functools.lru_cache(maxsize=None)
def _bundled_star_catalogue():
    with open(os.path.join(DATA, "bsc5_stars.csv"), encoding="utf-8") as file:
        return read_star_catalogue(file.read())


def star_catalogue(text=None):
    """The bundled star catalogue: the Yale Bright Star Catalogue, 5th revised edition
    (Hoffleit and Warren 1991; CDS catalogue V/50), 9,096 stars to magnitude 6.5. Or, with
    text, a star file in its format (tools/make_stars.py); RuntimeError when it is not
    one."""
    if text is None:
        return _bundled_star_catalogue()
    return read_star_catalogue(text)
