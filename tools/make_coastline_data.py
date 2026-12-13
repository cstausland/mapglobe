"""Convert a Natural Earth coastline shapefile into the compact file MapGlobe bundles.

Usage (from the project folder):
    py -3.14 -I tools/make_coastline_data.py data/natural_earth_src/ne_50m_coastline.zip data/ne_50m_coastline.bin

The output is a lines file (globe_lines::read_lines_file): lon and lat (float32, degrees,
all points of all lines) and starts (int32, the index of each line's first point), in a
plain little-endian layout. Tool script (PYTHON-ONLY): it
uses geopandas to read the shapefile.
"""

import os
import sys

import geopandas
import numpy as np

LINES_MAGIC = b"MGLINES1"


def write_lines_file(lons, lats, starts):
    """(lons, lats, starts) -> the bytes of a lines file (positions as float32)."""
    starts = np.asarray(starts, dtype="<i4")
    lons = np.asarray(lons, dtype="<f4")
    lats = np.asarray(lats, dtype="<f4")
    if len(lons) != len(lats):
        raise ValueError("lons and lats differ in length")
    counts = np.array([len(starts), len(lons)], dtype="<u4")
    return (LINES_MAGIC + counts.tobytes() + starts.tobytes() + lons.tobytes()
            + lats.tobytes())


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    frame = geopandas.read_file("zip://" + sys.argv[1])
    lons = []
    lats = []
    starts = []
    total = 0
    for geometry in frame.geometry:
        if geometry is None:
            continue
        lines = [geometry] if geometry.geom_type == "LineString" else list(geometry.geoms)
        for line in lines:
            coords = np.asarray(line.coords)
            if len(coords) < 2:
                continue
            starts.append(total)
            lons.append(coords[:, 0])
            lats.append(coords[:, 1])
            total += len(coords)
    data = write_lines_file(np.concatenate(lons), np.concatenate(lats), starts)
    with open(sys.argv[2], "wb") as f:
        f.write(data)
    print("wrote", sys.argv[2], ":", len(starts), "lines,", total, "points")


if __name__ == "__main__":
    main()
