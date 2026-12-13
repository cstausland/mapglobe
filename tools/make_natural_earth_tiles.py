"""Cut a Natural Earth raster into an EPSG:4326 tile pyramid for the globe trial.

Usage (from the project folder):
    py -3.14 -I tools/make_natural_earth_tiles.py data/natural_earth_src/NE1_50M_SR_W.zip tiles
    py -3.14 -I tools/make_natural_earth_tiles.py ... tiles --web-mercator

Writes tiles/<name>/<z>/<y>/<x>.jpg and adds the tile set to tiles/basemaps.json. With
--web-mercator it makes a Web Mercator pyramid from the same image: a test layer that
must look the same on the globe as the EPSG:4326 one (up to 85.05 degrees).

Pyramid: two 256-pixel tiles at zoom 0 (west and east hemisphere), each zoom level
doubles both ways. Zoom z is 512 * 2^z pixels wide. The 1:50m raster is 10800 pixels
wide, so zoom 5 (16384) is a mild upsampling and nothing finer is made.

Tool script (PYTHON-ONLY): uses Pillow, not part of the widget.
"""

import argparse
import io
import json
import math
import os
import zipfile

import numpy as np
from PIL import Image

TILE_SIZE = 256
MERCATOR_HALF = 20037508.342789244


def read_raster(zip_path):
    archive = zipfile.ZipFile(zip_path)
    tif_name = ""
    tfw_name = ""
    for name in archive.namelist():
        lower = name.lower()
        if lower.endswith(".tif"):
            tif_name = name
        elif lower.endswith(".tfw"):
            tfw_name = name
    if not tif_name:
        raise SystemExit("no .tif in " + zip_path)
    image = Image.open(io.BytesIO(archive.read(tif_name)))
    image.load()
    image = image.convert("RGB")
    if tfw_name:
        values = archive.read(tfw_name).decode("ascii").split()
        pixel_x = float(values[0])
        pixel_y = float(values[3])
        left = float(values[4]) - 0.5 * pixel_x
        top = float(values[5]) - 0.5 * pixel_y
        right = left + pixel_x * image.size[0]
        bottom = top + pixel_y * image.size[1]
        extent = (left, bottom, right, top)
        print("raster extent (west, south, east, north):", extent)
        if abs(left + 180.0) > 0.01 or abs(right - 180.0) > 0.01 or abs(top - 90.0) > 0.01 \
                or abs(bottom + 90.0) > 0.01:
            raise SystemExit("the raster does not cover the whole globe")
    return image


def write_geographic(source, folder, max_zoom):
    """EPSG:4326: two 256-pixel tiles at zoom 0, each level doubling both ways."""
    width, height = source.size
    count = 0
    for z in range(max_zoom + 1):
        columns = 2 << z
        rows = 1 << z
        step_x = width / columns
        step_y = height / rows
        for y in range(rows):
            row_folder = os.path.join(folder, str(z), str(y))
            os.makedirs(row_folder, exist_ok=True)
            for x in range(columns):
                box = (x * step_x, y * step_y, (x + 1) * step_x, (y + 1) * step_y)
                tile = source.resize((TILE_SIZE, TILE_SIZE), Image.Resampling.LANCZOS,
                                     box=box, reducing_gap=3.0)
                tile.save(os.path.join(row_folder, str(x) + ".jpg"), quality=88)
                count += 1
        print("zoom", z, "done,", count, "tiles so far")
    return count


def bilinear(pixels, sx, sy):
    """NUMPY: sample an (h, w, 3) image at fractional pixel positions (grids of the same
    shape), wrapping in x and clamping in y."""
    height, width = pixels.shape[0], pixels.shape[1]
    x0 = np.floor(sx).astype(np.int64)
    y0 = np.floor(sy).astype(np.int64)
    fx = (sx - x0)[..., None]
    fy = (sy - y0)[..., None]
    x1 = (x0 + 1) % width
    x0 = x0 % width
    y1 = np.clip(y0 + 1, 0, height - 1)
    y0 = np.clip(y0, 0, height - 1)
    top = pixels[y0, x0] * (1.0 - fx) + pixels[y0, x1] * fx
    bottom = pixels[y1, x0] * (1.0 - fx) + pixels[y1, x1] * fx
    return top * (1.0 - fy) + bottom * fy


def write_web_mercator(source, folder, max_zoom):
    """Web Mercator (EPSG:3857): one tile at zoom 0. Each tile is resampled from the
    equirectangular source, scaled first to about twice the level's width."""
    width, height = source.size
    count = 0
    for z in range(max_zoom + 1):
        tiles = 1 << z
        full = TILE_SIZE * tiles
        level_width = min(width, 2 * full)
        if level_width < width:
            level = source.resize((level_width, level_width // 2), Image.Resampling.LANCZOS)
        else:
            level = source
        pixels = np.asarray(level, dtype=np.float32)
        level_height, level_width = pixels.shape[0], pixels.shape[1]
        centres = np.arange(TILE_SIZE) + 0.5
        for y in range(tiles):
            row_folder = os.path.join(folder, str(z), str(y))
            os.makedirs(row_folder, exist_ok=True)
            merc = math.pi * (1.0 - 2.0 * (y * TILE_SIZE + centres) / full)
            lat = np.degrees(np.arctan(np.sinh(merc)))
            sy = (90.0 - lat) / 180.0 * level_height - 0.5
            for x in range(tiles):
                lon = (x * TILE_SIZE + centres) / full * 360.0 - 180.0
                sx = (lon + 180.0) / 360.0 * level_width - 0.5
                grid_x, grid_y = np.meshgrid(sx, sy)
                tile = bilinear(pixels, grid_x, grid_y)
                image = Image.fromarray(np.clip(tile + 0.5, 0, 255).astype(np.uint8), "RGB")
                image.save(os.path.join(row_folder, str(x) + ".jpg"), quality=88)
                count += 1
        print("zoom", z, "done,", count, "tiles so far")
    return count


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("zip_path")
    parser.add_argument("out_root")
    parser.add_argument("--max-zoom", type=int, default=5)
    parser.add_argument("--web-mercator", action="store_true",
                        help="make a Web Mercator pyramid (a test layer) instead of EPSG:4326")
    parser.add_argument("--name", default="")
    args = parser.parse_args()
    name = args.name
    if not name:
        name = "natural_earth_3857" if args.web_mercator else "natural_earth_50m"

    source = read_raster(args.zip_path)
    width, height = source.size
    print("source", width, "x", height)
    folder = os.path.join(args.out_root, name)
    if args.web_mercator:
        count = write_web_mercator(source, folder, args.max_zoom)
    else:
        count = write_geographic(source, folder, args.max_zoom)

    # The sea colour of this raster, used where no tile is loaded yet.
    sea = source.getpixel((int(width * 0.43), int(height * 0.62)))   # South Atlantic
    background = "#%02x%02x%02x" % (sea[0], sea[1], sea[2])

    basemaps_path = os.path.join(args.out_root, "basemaps.json")
    basemaps = {}
    if os.path.exists(basemaps_path):
        with open(basemaps_path, "r", encoding="utf-8") as f:
            basemaps = json.load(f)
    if args.web_mercator:
        entry = {
            "title": "Natural Earth I, 1:50m, as Web Mercator (test layer)",
            "projection": "EPSG:3857",
            "top_left": [-MERCATOR_HALF, MERCATOR_HALF],
            "resolution_z0": 2.0 * MERCATOR_HALF / TILE_SIZE,
            "matrix_size_z0": [1, 1],
        }
    else:
        entry = {
            "title": "Natural Earth I, 1:50m, shaded relief and water",
            "projection": "EPSG:4326",
            "top_left": [-180.0, 90.0],
            "resolution_z0": 180.0 / TILE_SIZE,
            "matrix_size_z0": [2, 1],
        }
    entry["tile_size"] = TILE_SIZE
    entry["min_zoom"] = 0
    entry["max_zoom"] = args.max_zoom
    entry["folder"] = name
    entry["extension"] = "jpg"
    entry["background_color"] = background
    entry["attribution"] = "Made with Natural Earth"
    basemaps[name] = entry
    with open(basemaps_path, "w", encoding="utf-8") as f:
        json.dump(basemaps, f, indent=2)
    print("wrote", count, "tiles and", basemaps_path, "background", background)


if __name__ == "__main__":
    main()
