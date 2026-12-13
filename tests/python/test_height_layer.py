"""Tests of mapglobe.heights, the height layer for Python without Qt. The package is
looked for in build/msvc/python (the C++ build), in MAPGLOBE_PYTHON_PATH, or where it is
installed; without it the tests are skipped.

A made-up package of heights as GDAL makes one (GeoPackage's elevation extension) gives
known heights; the bundled geoid is checked against the points the C++ tests use.
Run: py -3.14 -m unittest discover -s tests/python"""

import csv
import gc
import json
import math
import os
import sqlite3
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import zlib

import numpy as np

HERE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PACKAGE_PATH = os.environ.get("MAPGLOBE_PYTHON_PATH",
                              os.path.join(HERE, "build", "msvc", "python"))
GEOID_POINTS = os.path.join(HERE, "tests", "data", "geoid_heights.csv")

try:
    sys.path.insert(0, PACKAGE_PATH)
    import mapglobe.heights as mh
except ImportError:
    mh = None

M = 20037508.342789244  # Web Mercator's half width (metres)


def png_grey16(size, values):
    """A 16-bit greyscale PNG of size x size values, row by row."""
    raw = b"".join(b"\x00" + struct.pack(">%dH" % size, *values[row * size:(row + 1) * size])
                   for row in range(size))

    def chunk(kind, data):
        return (struct.pack(">I", len(data)) + kind + data
                + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF))

    return (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 16, 0, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def tile_values(first):
    """A tile's values: first, first + 1, ... with 65535 (no data) last."""
    return png_grey16(4, [first + i for i in range(15)] + [65535])


def make_coverage_gpkg(path):
    """A GeoPackage of heights as GDAL makes one: Web Mercator, 4-pixel tiles at zoom 0 and
    1, in the table "dem"; a value v gives v x 0.5 - 100 metres, and 65535 is no data. Zoom
    0's one tile has 300.. (50 m, 50.5 m, ...); zoom 1 has only tile 1/0 (the north-east),
    with 400.. (100 m, 100.5 m, ...)."""
    db = sqlite3.connect(path)
    db.executescript("""
        PRAGMA application_id = 1196444487; PRAGMA user_version = 10200;
        CREATE TABLE gpkg_spatial_ref_sys (srs_name TEXT NOT NULL, srs_id INTEGER NOT NULL
            PRIMARY KEY, organization TEXT NOT NULL, organization_coordsys_id INTEGER NOT NULL,
            definition TEXT NOT NULL, description TEXT);
        CREATE TABLE gpkg_contents (table_name TEXT NOT NULL PRIMARY KEY, data_type TEXT NOT
            NULL, identifier TEXT UNIQUE, description TEXT DEFAULT '', last_change DATETIME,
            min_x DOUBLE, min_y DOUBLE, max_x DOUBLE, max_y DOUBLE, srs_id INTEGER);
        CREATE TABLE gpkg_tile_matrix_set (table_name TEXT NOT NULL PRIMARY KEY, srs_id
            INTEGER NOT NULL, min_x DOUBLE NOT NULL, min_y DOUBLE NOT NULL, max_x DOUBLE NOT
            NULL, max_y DOUBLE NOT NULL);
        CREATE TABLE gpkg_tile_matrix (table_name TEXT NOT NULL, zoom_level INTEGER NOT NULL,
            matrix_width INTEGER NOT NULL, matrix_height INTEGER NOT NULL, tile_width INTEGER
            NOT NULL, tile_height INTEGER NOT NULL, pixel_x_size DOUBLE NOT NULL, pixel_y_size
            DOUBLE NOT NULL, PRIMARY KEY (table_name, zoom_level));
        CREATE TABLE gpkg_2d_gridded_coverage_ancillary (id INTEGER PRIMARY KEY AUTOINCREMENT
            NOT NULL, tile_matrix_set_name TEXT NOT NULL UNIQUE, datatype TEXT NOT NULL
            DEFAULT 'integer', scale REAL NOT NULL DEFAULT 1.0, offset REAL NOT NULL DEFAULT
            0.0, precision REAL DEFAULT 1.0, data_null REAL, grid_cell_encoding TEXT DEFAULT
            'grid-value-is-center', uom TEXT, field_name TEXT DEFAULT 'Height',
            quantity_definition TEXT DEFAULT 'Height');
        CREATE TABLE gpkg_2d_gridded_tile_ancillary (id INTEGER PRIMARY KEY AUTOINCREMENT NOT
            NULL, tpudt_name TEXT NOT NULL, tpudt_id INTEGER NOT NULL, scale REAL NOT NULL
            DEFAULT 1.0, offset REAL NOT NULL DEFAULT 0.0, min REAL DEFAULT NULL, max REAL
            DEFAULT NULL, mean REAL DEFAULT NULL, std_dev REAL DEFAULT NULL, UNIQUE
            (tpudt_name, tpudt_id));
        CREATE TABLE gpkg_extensions (table_name TEXT, column_name TEXT, extension_name TEXT
            NOT NULL, definition TEXT NOT NULL, scope TEXT NOT NULL);
        INSERT INTO gpkg_spatial_ref_sys VALUES ('WGS 84 / Pseudo-Mercator', 3857, 'EPSG',
            3857, 'PROJCS[...]', NULL);
        CREATE TABLE dem (id INTEGER PRIMARY KEY AUTOINCREMENT, zoom_level INTEGER NOT NULL,
            tile_column INTEGER NOT NULL, tile_row INTEGER NOT NULL, tile_data BLOB NOT NULL,
            UNIQUE (zoom_level, tile_column, tile_row));
        INSERT INTO gpkg_2d_gridded_coverage_ancillary (tile_matrix_set_name, datatype, scale,
            offset, data_null, grid_cell_encoding, uom) VALUES ('dem', 'integer', 0.5, -100,
            65535, 'grid-value-is-area', 'm');
        INSERT INTO gpkg_extensions VALUES ('gpkg_2d_gridded_coverage_ancillary', NULL,
            'gpkg_2d_gridded_coverage',
            'http://docs.opengeospatial.org/is/17-066r1/17-066r1.html', 'read-write');
        INSERT INTO gpkg_extensions VALUES ('gpkg_2d_gridded_tile_ancillary', NULL,
            'gpkg_2d_gridded_coverage',
            'http://docs.opengeospatial.org/is/17-066r1/17-066r1.html', 'read-write');
        INSERT INTO gpkg_extensions VALUES ('dem', 'tile_data', 'gpkg_2d_gridded_coverage',
            'http://docs.opengeospatial.org/is/17-066r1/17-066r1.html', 'read-write');
    """)
    db.execute("INSERT INTO gpkg_contents VALUES ('dem', '2d-gridded-coverage', "
               "'Made-up heights', '', '2026-01-01T00:00:00.000Z', ?, ?, ?, ?, 3857)",
               (-M, -M, M, M))
    db.execute("INSERT INTO gpkg_tile_matrix_set VALUES ('dem', 3857, ?, ?, ?, ?)",
               (-M, -M, M, M))
    db.execute("INSERT INTO gpkg_tile_matrix VALUES ('dem', 0, 1, 1, 4, 4, 10018754.171394622, "
               "10018754.171394622)")
    db.execute("INSERT INTO gpkg_tile_matrix VALUES ('dem', 1, 2, 2, 4, 4, 5009377.085697311, "
               "5009377.085697311)")
    db.execute("INSERT INTO dem (zoom_level, tile_column, tile_row, tile_data) VALUES "
               "(0, 0, 0, ?)", (tile_values(300),))
    db.execute("INSERT INTO dem (zoom_level, tile_column, tile_row, tile_data) VALUES "
               "(1, 1, 0, ?)", (tile_values(400),))
    db.commit()
    db.close()


def centre(level, column, row):
    """A Web Mercator pixel's centre (lon, lat), with 4 pixels a tile."""
    pixels = 4 << level
    lon = (column + 0.5) / pixels * 360.0 - 180.0
    lat = math.degrees(math.atan(math.sinh(math.pi * (1.0 - 2.0 * (row + 0.5) / pixels))))
    return lon, lat


def zoom0(column, row):
    """Zoom 0's height at its pixel (column, row) (not the last one, which has no data)."""
    return 50.0 + (row * 4 + column) / 2.0


WORLD = (-180.0, -80.0, 180.0, 80.0)


@unittest.skipIf(mh is None, "the package mapglobe.heights is not built (%s)" % PACKAGE_PATH)
class HeightLayerTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        cls.package = os.path.join(cls.dir.name, "dem.gpkg")
        make_coverage_gpkg(cls.package)
        cls.dem = mh.package_source(cls.package)

    @classmethod
    def tearDownClass(cls):
        gc.collect()  # the layers, which hold the package open
        cls.dir.cleanup()

    def layer(self, geoid=None):
        return mh.Heights([self.dem], root=os.path.join(self.dir.name, "root"), geoid=geoid)

    def test_a_package_is_a_source(self):
        dem = self.dem
        self.assertEqual(dem.name, "dem")
        self.assertEqual(dem.encoding, "gpkg_coverage")
        self.assertEqual(dem.packages, [self.package])
        self.assertEqual(dem.folder, "")
        self.assertEqual(dem.height_reference, "msl")
        self.assertEqual((dem.min_zoom, dem.max_zoom, dem.tile_size), (0, 1, 4))
        self.assertIn("dem", repr(dem))
        with self.assertRaises(RuntimeError):
            mh.package_source(os.path.join(self.dir.name, "none.gpkg"))

    def test_samples(self):
        layer = self.layer()
        self.assertEqual(layer.need(area=WORLD, level=0, reference="msl").tiles, 1)
        with layer.prepare(area=WORLD, level=0, reference="msl") as p:
            self.assertTrue(p.ok)
            # At pixel centres, and between them (along a row, and down a column in
            # Mercator's y)
            lon = [centre(0, 0, 0)[0], centre(0, 2, 1)[0], -90.0, -135.0]
            lat = [centre(0, 0, 0)[1], centre(0, 2, 1)[1], centre(0, 0, 0)[1],
                   math.degrees(math.atan(math.sinh(math.pi / 2.0)))]
            heights = p.sample(lon, lat)
            self.assertEqual(heights.dtype, np.float64)
            self.assertEqual(heights.shape, (4,))
            expected = [zoom0(0, 0), zoom0(2, 1), (zoom0(0, 0) + zoom0(1, 0)) / 2.0,
                        (zoom0(0, 0) + zoom0(0, 1)) / 2.0]
            np.testing.assert_allclose(heights, expected, rtol=0, atol=1e-9)
            # The pixel with no data, and no other source
            self.assertTrue(math.isnan(p.sample(*centre(0, 3, 3))))
            # Two numbers give a float; arrays keep their shape
            one = p.sample(*centre(0, 1, 2))
            self.assertIsInstance(one, float)
            self.assertAlmostEqual(one, zoom0(1, 2), places=9)
            lons = np.array([[centre(0, c, 1)[0] for c in range(3)]] * 2)
            lats = np.full((2, 3), centre(0, 0, 1)[1])
            grid = p.sample(lons, lats)
            self.assertEqual(grid.shape, (2, 3))
            np.testing.assert_allclose(grid[1], [zoom0(c, 1) for c in range(3)], atol=1e-9)
            # Other dtypes are taken (as float64)
            np.testing.assert_allclose(p.sample(np.float32(-135.0), np.int32(0)),
                                       p.sample(-135.0, 0.0))
        self.assertTrue(p.released)
        with self.assertRaisesRegex(ValueError, "has been released"):
            p.sample(0.0, 0.0)

    def test_a_finer_level(self):
        layer = self.layer()
        # Zoom 1's tile 1/0: the north-east quarter
        area = (10.0, 10.0, 170.0, 80.0)
        with layer.prepare(area=area, level=1, reference="msl") as p:
            lon, lat = centre(1, 5, 2)
            self.assertAlmostEqual(p.sample(lon, lat), 100.0 + (2 * 4 + 1) / 2.0, places=9)
            report = p.report
            self.assertEqual(report.sources[0].level, 1)
            self.assertEqual(report.sources[0].tiles_used, 1)
        # By detail: zoom 1's pixels are about 5000 km at the equator, so 6000 km is zoom 1
        need = layer.need(area=area, detail_m=6.0e6, reference="msl")
        self.assertEqual(need.sources[0].level, 1)
        self.assertEqual(layer.need(area=area, detail_m=2.0e7, reference="msl").sources[0].level, 0)

    def test_points(self):
        layer = self.layer()
        lon = np.array([centre(0, 1, 1)[0], centre(0, 2, 2)[0]])
        lat = np.array([centre(0, 1, 1)[1], centre(0, 2, 2)[1]])
        with layer.prepare(lon=lon, lat=lat, level=0, reference="msl") as p:
            np.testing.assert_allclose(p.sample(lon, lat), [zoom0(1, 1), zoom0(2, 2)],
                                       atol=1e-9)

    def test_grid_and_bounds(self):
        layer = self.layer()
        with layer.prepare(area=WORLD, level=0, reference="msl") as p:
            # The corners are the area's corners: here pixel centres
            west, north = centre(0, 0, 0)
            east, south = centre(0, 1, 1)
            grid = p.grid((west, south, east, north), 2, 2)
            self.assertEqual(grid.dtype, np.float32)
            self.assertEqual(grid.shape, (2, 2))
            np.testing.assert_allclose(grid, [[zoom0(0, 0), zoom0(1, 0)],
                                              [zoom0(0, 1), zoom0(1, 1)]], atol=1e-4)
            # Columns and rows: a wider grid than it is high
            self.assertEqual(p.grid(WORLD, 5, 3).shape, (3, 5))
            lowest, highest = p.lowest_highest(WORLD)
            self.assertLessEqual(lowest, zoom0(0, 0))
            self.assertGreaterEqual(highest, zoom0(2, 3))
            samples = p.grid(WORLD, 50, 40)
            self.assertLessEqual(lowest, np.nanmin(samples) + 1e-4)
            self.assertGreaterEqual(highest, np.nanmax(samples) - 1e-4)

    def test_report(self):
        layer = self.layer()
        with layer.prepare(area=WORLD, level=0, reference="msl") as p:
            report = p.report.as_dict()
        json.dumps(report)  # plain values
        self.assertTrue(report["ok"])
        self.assertEqual(report["need"]["tiles"], 1)
        source = report["sources"][0]
        self.assertEqual(source["name"], "dem")
        self.assertEqual(source["stores"], [self.package])
        self.assertEqual(source["tiles_used"], 1)
        self.assertFalse(source["downloaded"])
        self.assertEqual(report["geoid"], "")  # none was used

    def test_errors(self):
        layer = self.layer()
        with layer.prepare(area=(-100.0, 0.0, -10.0, 60.0), level=0, reference="msl") as p:
            self.assertTrue(issubclass(mh.OutsideError, ValueError))
            with self.assertRaises(mh.OutsideError):
                p.sample(50.0, 10.0)
            with self.assertRaises(mh.OutsideError):
                p.grid((0.0, 0.0, 10.0, 10.0), 2, 2)
            with self.assertRaisesRegex(ValueError, "same shape"):
                p.sample([0.0, 1.0], [0.0])
        # Over its budget: a PrepareError, whose report says why
        with self.assertRaises(mh.PrepareError) as caught:
            layer.prepare(area=WORLD, level=0, reference="msl", budget_bytes=1)
        self.assertIn("budget", str(caught.exception))
        self.assertFalse(caught.exception.report.ok)
        self.assertEqual(caught.exception.report.need.tiles, 1)
        # Requests that are not ones
        bad = [dict(area=WORLD), dict(area=WORLD, level=0, missing="x"),
               dict(area=(1.0, 2.0, 3.0), level=0), dict(lon=[0.0], level=0),
               dict(area=WORLD, lon=[0.0], lat=[0.0], level=0),
               dict(area=WORLD, level=0, sources=["none"]),
               dict(lon=[float("nan")], lat=[0.0], level=0, reference="msl")]
        for request in bad:
            with self.subTest(request=request), self.assertRaises(ValueError):
                layer.need(**request)
        # Above the ellipsoid, the heights need the geoid, which this layer was not given
        with self.assertRaisesRegex(ValueError, "geoid"):
            layer.need(area=WORLD, level=0)
        with self.assertRaisesRegex(ValueError, "geoid"):
            layer.geoid_height(0.0, 0.0)

    def test_with_the_geoid(self):
        layer = self.layer(geoid="bundled")
        lon, lat = centre(0, 1, 1)
        with layer.prepare(area=WORLD, level=0) as p:
            self.assertAlmostEqual(p.sample(lon, lat), zoom0(1, 1) + mh.geoid_height(lon, lat),
                                   places=6)
            self.assertEqual(p.report.geoid, mh.bundled_geoid().title)
        self.assertEqual(layer.geoid_height(lon, lat), mh.geoid_height(lon, lat))

    def test_a_prepare_outlives_its_layer(self):
        p = self.layer().prepare(area=WORLD, level=0, reference="msl")
        gc.collect()
        self.assertAlmostEqual(p.sample(*centre(0, 1, 1)), zoom0(1, 1), places=9)
        p.release()
        p.release()  # twice is fine

    def test_sample_releases_the_gil(self):
        layer = self.layer()
        rng = np.random.default_rng(1)
        count = 2_000_000
        lon = rng.uniform(-179.0, 179.0, count)
        lat = rng.uniform(-79.0, 79.0, count)
        with layer.prepare(area=WORLD, level=0, reference="msl") as p:
            took = []

            def work():
                start = time.perf_counter()
                p.sample(lon, lat)
                took.append(time.perf_counter() - start)

            worker = threading.Thread(target=work)
            # The longest this thread waits between two of its steps while the other samples
            gap = 0.0
            last = time.perf_counter()
            worker.start()
            while worker.is_alive():
                now = time.perf_counter()
                gap = max(gap, now - last)
                last = now
            worker.join()
        if took[0] < 0.05:
            self.skipTest("sampling took %.3f s: too quick to tell" % took[0])
        self.assertLess(gap, took[0] / 2.0, "this thread waited %.3f s of the %.3f s sampling "
                                            "took" % (gap, took[0]))


@unittest.skipIf(mh is None, "the package mapglobe.heights is not built (%s)" % PACKAGE_PATH)
class BundledTest(unittest.TestCase):
    def test_the_geoid(self):
        lat, lon, bilinear = [], [], []
        with open(GEOID_POINTS, encoding="utf-8") as file:
            for row in csv.reader(line for line in file if not line.startswith("#")):
                if row[0] == "lat":
                    continue
                lat.append(float(row[0]))
                lon.append(float(row[1]))
                bilinear.append(float(row[3]))
        self.assertGreater(len(lat), 1000)
        heights = mh.geoid_height(np.array(lon), np.array(lat))
        np.testing.assert_allclose(heights, bilinear, rtol=0, atol=1e-8)
        geoid = mh.bundled_geoid()
        self.assertIs(geoid, mh.bundled_geoid())
        self.assertEqual((geoid.columns, geoid.rows), (4320, 2161))
        low, high = geoid.range((4.0, 57.0, 32.0, 72.0))
        self.assertLess(low, high)

    def test_the_bundled_sources(self):
        sources = mh.bundled_sources()
        self.assertEqual([s.name for s in sources], ["aws_terrarium"])
        self.assertEqual(sources[0].encoding, "terrarium")
        self.assertIn("{z}", sources[0].url_template)
        with tempfile.TemporaryDirectory() as root:
            layer = mh.Heights(root=root)
            self.assertEqual([s.name for s in layer.sources], ["aws_terrarium"])
            # Offline, and nothing in the cache: missing tiles
            with self.assertRaises(mh.PrepareError) as caught:
                layer.prepare(area=(10.0, 59.0, 11.0, 60.0), detail_m=100.0, network="offline")
            report = caught.exception.report
            self.assertGreater(report.sources[0].tiles_missing, 0)
            self.assertIn("missing", report.error)
            del layer
            gc.collect()

    def test_no_qt(self):
        code = "\n".join([
            "import sys",
            "sys.path.insert(0, %r)" % PACKAGE_PATH,
            "import mapglobe.heights as mh",
            "mh.geoid_height(0.0, 0.0)",
            "layer = mh.Heights(root=%r)" % tempfile.gettempdir(),
            "loaded = sorted(m for m in sys.modules if m.startswith(('PySide6', 'shiboken6')))",
            "qt = False",
            "if sys.platform == 'win32':",
            "    import ctypes",
            "    get = ctypes.windll.kernel32.GetModuleHandleW",
            "    get.restype = ctypes.c_void_p",
            "    qt = bool(get('Qt6Core.dll'))",
            "print(loaded, qt)",
        ])
        out = subprocess.run([sys.executable, "-B", "-c", code], capture_output=True,
                             text=True, check=True)
        self.assertEqual(out.stdout.strip(), "[] False")


if __name__ == "__main__":
    unittest.main()
