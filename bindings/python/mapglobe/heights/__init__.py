"""mapglobe.heights: MapGlobe's height layer, without Qt.

Heights where they are asked for, at the detail asked for, from height sources in an
order (heights.json), with NumPy arrays in and out. It loads neither Qt nor PySide6. It
reads packages and caches, and downloads nothing.

    import mapglobe.heights as mh

    layer = mh.Heights(root="C:/maps/heights")        # the bundled heights.json and geoid
    with layer.prepare(area=(4.0, 57.0, 32.0, 72.0), detail_m=30.0, network="offline") as p:
        heights = p.sample(lon, lat)                   # above the ellipsoid, as asked
        print(p.report.as_dict())                      # what made the answer

A prepare that cannot give what was asked raises PrepareError, whose report says why
(missing="coarser" takes the best there is instead). Sampling outside what was prepared
raises OutsideError.
"""

import functools
import os

from mapglobe import _core

_heights = _core.heights
DEFAULT_BUDGET = _heights.DEFAULT_BUDGET
Geoid = _heights.Geoid
HeightSource = _heights.HeightSource
Need = _heights.Need
OutsideError = _heights.OutsideError
Prepared = _heights.Prepared
Report = _heights.Report
SourceNeed = _heights.SourceNeed
SourceReport = _heights.SourceReport
package_source = _heights.package_source
parse_source = _heights.parse_source
parse_sources = _heights.parse_sources

__all__ = [
    "DEFAULT_BUDGET", "Geoid", "HeightSource", "Heights", "Need", "OutsideError",
    "PrepareError", "Prepared", "Report", "SourceNeed", "SourceReport", "bundled_geoid",
    "bundled_sources", "geoid_height", "package_source", "parse_source", "parse_sources",
    "read_sources",
]

DATA = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "data")


class PrepareError(RuntimeError):
    """A prepare that failed: a tile missing at the level asked for (missing="fail"), or a
    request over its budget. `report` says what was asked and what was missing."""

    def __init__(self, report):
        super().__init__(report.error)
        self.report = report


def read_sources(path):
    """A heights.json file's sources, in the file's order."""
    with open(path, encoding="utf-8") as file:
        return parse_sources(file.read())


def bundled_sources():
    """The bundled heights.json's sources: AWS's Terrarium tiles."""
    return read_sources(os.path.join(DATA, "heights.json"))


@functools.lru_cache(maxsize=None)
def bundled_geoid():
    """The bundled geoid, EGM2008 on a 5' grid; decoded the first time (about 0.3 s)."""
    return Geoid.read(os.path.join(DATA, "egm2008-5.png"))


def geoid_height(lon, lat):
    """The bundled geoid's height above the ellipsoid (metres) at the points (degrees)."""
    return bundled_geoid().height(lon, lat)


class Heights(_heights.Heights):
    """The height layer, reading files only.

    sources: HeightSources in their order, the most detailed first (default: the bundled
    heights.json). root: the folder of their store files, which their packages are
    relative to and their caches are in. geoid: "bundled", a Geoid, or None (then only
    requests that need no conversion can be made).

    need() and prepare() take the same keyword arguments:
      area=(west, south, east, north) in degrees (an east below the west crosses 180), or
      lon=..., lat=... (arrays of one shape);
      detail_m (metres on the ground per sample) or level;
      sources (names; default: the layer's order for the surface asked for),
      surface="terrain" | "surface", missing="fail" | "coarser",
      network="download" | "offline" | "packages", reference="ellipsoid" | "msl",
      sea="surface" | "floor", budget_bytes (default DEFAULT_BUDGET, 512 MB).
    """

    def __init__(self, sources=None, root="", geoid="bundled"):
        if sources is None:
            sources = bundled_sources()
        if isinstance(geoid, str):
            if geoid != "bundled":
                raise ValueError("geoid must be \"bundled\", a Geoid or None, not %r" % geoid)
            geoid = bundled_geoid()
        super().__init__(list(sources), os.fspath(root), geoid)

    def prepare(self, **request):
        """Read what the request needs and wait until it is ready: a Prepared. Raises
        PrepareError when it cannot be had, ValueError for a request that is not one."""
        prepared = super().prepare(**request)
        report = prepared.report
        if not report.ok:
            prepared.release()
            raise PrepareError(report)
        return prepared
