"""Convert GeographicLib's EGM2008 5' geoid grid into the PNG file MapGlobe bundles.

Usage (from the project folder):
    py -3.14 -I tools/make_geoid.py path/to/egm2008-5.tar.bz2 data/egm2008-5.png
        [--points path/to/GeoidHeights.dat.gz tests/data/geoid_heights.csv]

The input is GeographicLib's egm2008-5 grid: egm2008-5.tar.bz2 (or .zip) from
https://sourceforge.net/projects/geographiclib/files/geoids-distrib/, or the .pgm file
in it. It holds the heights of NGA's EGM2008 geoid above the WGS84 ellipsoid every 5' of
latitude and longitude: 4320 x 2161 16-bit values, in rows from 90N to 90S, each from 0E
eastwards, with height = Offset + Scale x value (-108 m and 0.003 m).

The output holds the same values as one 16-bit greyscale PNG (about 8.9 MB), which the
C++ core reads (globe_geoid::Geoid::decode). Its tEXt chunks say what it holds: Title,
Description, Source, Offset and Scale. The reader takes Offset and Scale from them.

With --points, the tool also writes test points for the C++ tests. They are every 250th
of the 500,000 points in GeographicLib's GeoidHeights.dat.gz (from
https://sourceforge.net/projects/geographiclib/files/testdata/). For each point the file
has its EGM2008 height, computed by NGA's own programs from the full model, and the
height that bilinear interpolation in the grid gives. The tool prints how far bilinear
interpolation is from the full model over all 500,000 points.

Needs NumPy.
"""

import gzip
import math
import struct
import sys
import tarfile
import zipfile
import zlib

import numpy as np

TITLE = "EGM2008 geoid heights, 5' grid"
DESCRIPTION = (
    "Heights of the EGM2008 geoid above the WGS84 ellipsoid, in metres: Offset + Scale x "
    "value. One value every 5' of latitude and longitude, at the grid's points: rows from "
    "90N to 90S (both poles included), each row from 0E eastwards.")
SOURCE = (
    "GeographicLib's egm2008-5.pgm (Charles Karney, 2009), made from NGA's EGM2008 grid "
    "(https://earth-info.nga.mil/), converted unchanged by MapGlobe's tools/make_geoid.py.")
POINTS_STEP = 250


def read_input(path):
    """The bytes of the .pgm file, from the archive or the file itself."""
    if path.endswith((".tar.bz2", ".tbz2")):
        with tarfile.open(path, "r:bz2") as archive:
            member = next(m for m in archive.getmembers() if m.name.endswith(".pgm"))
            return archive.extractfile(member).read()
    if path.endswith(".zip"):
        with zipfile.ZipFile(path) as archive:
            name = next(n for n in archive.namelist() if n.endswith(".pgm"))
            return archive.read(name)
    with open(path, "rb") as f:
        return f.read()


def read_pgm(data):
    """The grid's 16-bit values (rows, columns) and the header's # keys."""
    pos = 0
    tokens = []
    keys = {}
    while len(tokens) < 4:
        end = data.index(b"\n", pos)
        line = data[pos:end].decode("ascii")
        pos = end + 1
        if line.startswith("#"):
            parts = line[1:].strip().split(None, 1)
            if len(parts) == 2:
                keys[parts[0]] = parts[1]
            continue
        tokens += line.split()
    if tokens[0] != "P5" or int(tokens[3]) != 65535:
        raise SystemExit("not a 16-bit PGM file")
    columns, rows = int(tokens[1]), int(tokens[2])
    values = np.frombuffer(data, dtype=">u2", count=columns * rows, offset=pos)
    return values.reshape(rows, columns), keys


def filtered_rows(values):
    """The PNG filter byte and filtered bytes of each row (16-bit greyscale: 2 bytes a
    pixel). Each row takes the filter with the smallest sum of its bytes read as signed,
    the usual choice (the PNG specification, section 12.8)."""
    rows = values.shape[0]
    b = values.astype(">u2").view(np.uint8).reshape(rows, -1).astype(np.int16)
    left = np.zeros_like(b)
    left[:, 2:] = b[:, :-2]
    up = np.zeros_like(b)
    up[1:, :] = b[:-1, :]
    up_left = np.zeros_like(b)
    up_left[1:, 2:] = b[:-1, :-2]
    p = left + up - up_left
    pa = np.abs(p - left)
    pb = np.abs(p - up)
    pc = np.abs(p - up_left)
    paeth = np.where((pa <= pb) & (pa <= pc), left, np.where(pb <= pc, up, up_left))
    candidates = np.stack([b, b - left, b - up, b - (left + up) // 2, b - paeth]) % 256
    candidates = candidates.astype(np.uint8)
    scores = np.abs(candidates.astype(np.int8).astype(np.int32)).sum(axis=2)
    choice = scores.argmin(axis=0)
    chosen = candidates[choice, np.arange(rows)]
    return np.concatenate([choice.astype(np.uint8)[:, None], chosen], axis=1).tobytes()


def chunk(kind, data):
    return (struct.pack(">I", len(data)) + kind + data
            + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF))


def write_png(path, values, texts):
    rows, columns = values.shape
    compressed = zlib.compress(filtered_rows(values), 9)
    parts = [b"\x89PNG\r\n\x1a\n",
             chunk(b"IHDR", struct.pack(">IIBBBBB", columns, rows, 16, 0, 0, 0, 0))]
    for key, text in texts:
        parts.append(chunk(b"tEXt", key.encode("latin-1") + b"\0" + text.encode("latin-1")))
    for start in range(0, len(compressed), 1 << 20):
        parts.append(chunk(b"IDAT", compressed[start:start + (1 << 20)]))
    parts.append(chunk(b"IEND", b""))
    with open(path, "wb") as f:
        f.write(b"".join(parts))
    return sum(len(p) for p in parts)


def bilinear(values, offset, scale, lon, lat):
    """Heights interpolated bilinearly, the way GeographicLib's Geoid class does it without
    its cubic fit, and the way globe_geoid::Geoid::height does it."""
    rows, columns = values.shape
    lon = np.array([math.remainder(x, 360.0) for x in lon])
    fx = lon * (columns / 360.0)
    fy = -lat * ((rows - 1) / 180.0)
    ix = np.floor(fx).astype(np.int64)
    iy = np.minimum((rows - 1) // 2 - 1, np.floor(fy).astype(np.int64))
    fx = fx - ix
    fy = fy - iy
    iy = iy + (rows - 1) // 2
    ix = np.where(ix < 0, ix + columns, np.where(ix >= columns, ix - columns, ix))
    ix1 = np.where(ix + 1 == columns, 0, ix + 1)
    v = values.astype(np.float64)
    a = (1 - fx) * v[iy, ix] + fx * v[iy, ix1]
    b = (1 - fx) * v[iy + 1, ix] + fx * v[iy + 1, ix1]
    return offset + scale * ((1 - fy) * a + fy * b)


def write_points(source, path, values, offset, scale):
    with gzip.open(source, "rt", encoding="ascii") as f:
        lines = [line.split() for line in f if line.strip()]
    lat = np.array([float(p[0]) for p in lines])
    lon = np.array([float(p[1]) for p in lines])
    full = np.array([float(p[4]) for p in lines])
    interpolated = bilinear(values, offset, scale, lon, lat)
    error = np.abs(interpolated - full)
    print(f"bilinear in the 5' grid against the full EGM2008, {len(lines)} points: "
          f"max {error.max():.3f} m, RMS {np.sqrt((error ** 2).mean()) * 1000:.1f} mm")
    with open(path, "w", encoding="ascii", newline="\n") as f:
        f.write("# Test points for globe_geoid (tools/make_geoid.py): every "
                f"{POINTS_STEP}th point of GeographicLib's GeoidHeights.dat.\n")
        f.write("# egm2008: the height of the geoid above the WGS84 ellipsoid in metres, "
                "from NGA's programs and the full model, as in that file.\n")
        f.write("# bilinear: the height that bilinear interpolation in egm2008-5.png "
                "gives, computed by the tool.\n")
        f.write("lat,lon,egm2008,bilinear\n")
        for i in range(0, len(lines), POINTS_STEP):
            f.write(f"{lines[i][0]},{lines[i][1]},{lines[i][4]},{interpolated[i]:.9f}\n")
    print(f"{path}: {len(range(0, len(lines), POINTS_STEP))} points")


def main():
    args = sys.argv[1:]
    points = None
    if "--points" in args:
        at = args.index("--points")
        points = args[at + 1:at + 3]
        del args[at:at + 3]
    if len(args) != 2 or (points is not None and len(points) != 2):
        raise SystemExit(__doc__)
    values, keys = read_pgm(read_input(args[0]))
    offset, scale = float(keys["Offset"]), float(keys["Scale"])
    if values.shape != (2161, 4320) or keys.get("Origin") != "90N 0E":
        raise SystemExit(f"not the 5' grid: {values.shape}, origin {keys.get('Origin')}")
    size = write_png(args[1], values, [
        ("Title", TITLE),
        ("Description", DESCRIPTION),
        ("Source", SOURCE),
        ("Offset", keys["Offset"]),
        ("Scale", keys["Scale"]),
    ])
    heights = offset + scale * values.astype(np.float64)
    print(f"{args[1]}: {values.shape[1]} x {values.shape[0]}, {size / 1048576:.2f} MB; "
          f"heights {heights.min():.3f} m to {heights.max():.3f} m")
    if points:
        write_points(points[0], points[1], values, offset, scale)


if __name__ == "__main__":
    main()
