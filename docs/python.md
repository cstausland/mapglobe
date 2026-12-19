# MapGlobe in Python

One package, `mapglobe`, in three parts:

- **`mapglobe`**: the objects (`ShapeItem`, `SphereItem`, `ConeItem`, `ImageItem`,
  `GridItem`, `ModelItem`, `Grid3DItem`, …), the ready-made outlines and the star
  catalogue. No Qt.
- **`mapglobe.qt`**: `GlobeWidget`, a PySide6 `QWidget` with the globe in it, and the
  objects again, so that one import is enough.
- **`mapglobe.heights`**: the height layer: heights of an area or of points, with NumPy
  arrays in and out. No Qt.

`mapglobe.qt` is built against Qt 6.12 and uses the Qt libraries that PySide6 has, so
PySide6 must have the same minor version: the package asks for PySide6-Essentials 6.12.

## Installing it

```
pip install mapglobe
```

The wheels are for Python 3.10 to 3.15 on Windows (x64), Linux (x86-64, glibc 2.34 or
newer) and macOS (Apple silicon, 14 or newer). Elsewhere, build it (below).

## The widget

```python
from PySide6.QtWidgets import QApplication
import mapglobe.qt as mg

app = QApplication([])
globe = mg.GlobeWidget()                 # or GlobeWidget(tiles_dir, tile_set_name)
globe.objectClicked.connect(print)
globe.add_object(mg.ConeItem(15.0, 68.0, 20.0, range=30000.0, elevation=10.0,
                             footprint=True), "radar")
globe.add_object(mg.GridItem(mg.LonLatFrame(15.0, 68.5, 0.1, -0.1),
                             [[0.2, 0.5], [0.8, None]], ["#2040ff", "#ffff00"]), "grid")
globe.add_object(mg.ModelItem("launcher.glb", 15.0, 68.0, heading=30.0,
                              minimum_pixel_size=48.0,
                              nodes={"turret": {"heading": 40.0}}), "launcher")
globe.add_object(mg.ShapeItem(mg.annulus(15.0, 68.0, 20000.0, 10000.0), closed=True,
                              fill_colour="#40ff0000"), "zone")
globe.fly_to(15.0, 68.0, 80000.0, tilt=50.0)
globe.show()
app.exec()
```

The items take their fields as keywords; `help(mg.ShapeItem)` lists them. `map_outline(item)`
gives what a 2D map draws for an item, and `circle`, `ellipse`, `sector`, `annulus` and
`corridor` the ready-made outlines.

A `Grid3DItem` ([the guide](guide.md#3d-grids)) takes its levels as a 3D array, layers ×
rows × cols; for a radar that is sweeps × rays × gates:

```python
import numpy as np

levels = np.full((3, 360, 100), np.nan, dtype=np.float32)   # NaN: no echo
levels[:, 40:80, 20:50] = 0.6
globe.add_object(mg.Grid3DItem(mg.PolarFrame(15.0, 68.0, range0=125.0, drange=250.0),
                               levels, ["#3020a0ff", "#6020ff40", "#a0ffff00", "#d0ff2000"],
                               elevations=[0.5, 1.5, 3.0], alt=100.0), "radar volume")
```

Its `levels` property gives them back as an array. A pick reports the cell's index,
`(layer × rows + row) × cols + col`.

Things that move ([the guide](guide.md#things-that-move)) are moved by the application,
which keeps the time: at each tick of its own timer it sets their poses, the part of each
track shown, and the time of the sun and the stars if it likes (`set_time`). Here a
sensor's cone flies a track drawn for its last 90 seconds, the camera following it:

```python
import numpy as np
from PySide6.QtCore import QElapsedTimer, QTimer

t = np.arange(0.0, 601.0)                        # a place a second for ten minutes
lons = 16.0 + 0.3 * np.sin(t / 95.0)
lats = 69.2 + 0.1 * np.sin(t / 47.5)
headings = np.degrees(np.arctan2(np.gradient(lons) * np.cos(np.radians(lats)),
                                 np.gradient(lats))) % 360.0
track = np.column_stack([lons, lats, np.full_like(t, 3000.0)])
globe.add_object(mg.ShapeItem([track], measures=t, colour="#ff3b30", extrude=True,
                              wall_colour="#30ff3b30", altitude_mode="msl"), "trail")
globe.add_object(mg.ConeItem(lons[0], lats[0], 3000.0, range=8000.0, elevation=-40.0,
                             footprint=True, altitude_mode="msl"), "sensor")
globe.follow_object("sensor", 6000.0, tilt=65.0, turn=True)

clock = QElapsedTimer()
clock.start()

def tick():
    now = clock.elapsed() / 1000.0 * 10.0 % 600.0  # the application's time, 10 times as fast
    k = int(now)
    globe.set_object_pose("sensor", np.interp(now, t, lons), np.interp(now, t, lats), 3000.0,
                          heading=headings[k], pitch=-40.0)
    globe.set_object_range("trail", now - 90.0, now)   # the last 90 seconds

timer = QTimer()
timer.timeout.connect(tick)
timer.start(16)
```

For many objects, `set_object_poses(ids, lons, lats, alts, headings, pitches, rolls)` and
`set_object_ranges(ids, starts, ends)` take arrays, one value for each object, in one call.

A `ShapeItem` or a `MeshItem` in the air moves as a whole with its `transform=(rotation,
translation)`: a 3 × 3 rotation (nested lists or an array) and three numbers, in ECEF
metres. `set_object_transform(id, rotation, translation)` changes it (with neither, the
object is back where its points are), and `set_object_transforms(ids, rotations,
translations)` takes an (n, 3, 3) and an (n, 3) array. An orbit whose points are given in
an inertial frame turns with the Earth. Here `points` are its (lon, lat, height above the
ellipsoid) in that frame at one time, as if it were the Earth's, from the application's own
orbit code:

```python
orbit = mg.ShapeItem([points], closed=True, interpolation="straight",
                     altitude_mode="ellipsoid", transform=(np.eye(3), (0.0, 0.0, 0.0)))
globe.add_object(orbit, "orbit")

def turn(seconds):                                 # since the time the points are for
    angle = np.radians(-0.0041780746 * seconds)    # the Earth's turn, degrees a second
    c, s = np.cos(angle), np.sin(angle)
    globe.set_object_transform("orbit", [[c, -s, 0.0], [s, c, 0.0], [0.0, 0.0, 1.0]])
```

`set_segments(id, starts, ends, colours, width)` takes (n, 3) arrays of lon, lat and height
above the ellipsoid, and a colour for each segment or one for all; `set_object_points(id,
lons, lats, alts)` takes arrays, and `set_grid_values(id, levels)` a grid's new levels as a
2D array, rows × cols (NaN or `None` for none).

A `SphereItem` with `image=` has a picture over it (an equirectangular map, longitude 0
at its front): the Moon, turned to face the Earth below it with `pitch=-90`:

```python
moon = mg.SphereItem(lon, lat, 376_000_000.0, radius=1_737_400.0, pitch=-90.0,
                     image="moon.jpg", colour="")
```

`GlobeWidget`'s signals are named as a 2D map widget's often are: `statusChanged`,
`viewChanged`, `objectClicked`, `objectHovered`, `emptyClicked`, `doubleClicked`,
`contextMenuRequested`, `pointClicked`, `pointHovered`, `handleDragged`,
`handleReleased`, `handleClicked`, `rulerChanged` and more. Its methods are those of
[the guide](guide.md): layers, objects and moving them, handles and the ruler, the camera
(`fly_to`, `zoom_to_bbox`, `view_state`, `follow_object`, `set_field_of_view`, and
`set_camera_pose`, `set_camera_input`, `set_max_distance` and `set_star_rotation` for a
camera the application places), the lit look, the stars, terrain, and `save_image`.
`set_camera_pose(eye, forward, up)` takes three (x, y, z) sequences in ECEF metres, and
`camera_pose()` gives a dict of them; `set_star_rotation` takes a 3 × 3 nested list or
array, or `None`.

The terrain: `set_terrain(True)` takes the heights from the bundled `heights.json` (AWS's
Terrarium tiles, downloaded as needed), or from the sources given to
`set_height_sources` (`mapglobe.heights` sources, or paths of GeoPackages of heights);
`set_vertical_exaggeration(2.0)` draws the heights twice as high.

## Off the screen

`OffscreenGlobe(width, height, pixel_ratio=1.0)` draws the globe without a window, at a
size in pixels, from its own camera ([the guide](guide.md#frames-drawn-off-the-screen)). It
has `GlobeWidget`'s methods. Make a `QApplication` (or `QGuiApplication`) first: tiles come
through Qt's event loop, which `settle()` runs until they are in.

```python
from mapglobe.qt import OffscreenGlobe

sensor = OffscreenGlobe(1024, 768)
sensor.set_camera_pose(eye, forward, up)
sensor.settle()
rgba, ranges = sensor.render()       # (768, 1024, 4) uint8 and (768, 1024) float32 arrays
```

`ranges` are the distances from the eye in metres, `inf` where nothing is; `render(False)`
gives `None` for them. `render_image()` and `save_image(path)` give the colour as a
`QImage` and save it.

A camera on a satellite, looking 15 degrees to the right of its track, with the top of its
frame ahead along the track. `eye`, `vertical` (the local up) and `track` (level, along the
track) are the application's own, as NumPy vectors in ECEF:

```python
look = np.radians(15.0)
right = np.cross(track, vertical)                   # level, to the right of the track
forward = -np.cos(look) * vertical + np.sin(look) * right
sensor.set_field_of_view(4.0)                       # from the top of the frame to its bottom
sensor.set_camera_pose(eye, forward, track)         # the top of the frame ahead
```

## The height layer

`mapglobe.heights` needs neither Qt nor PySide6. It has the height sources, `prepare`
and `sample`, with NumPy arrays in and out; `sample`, `grid` and `prepare` let other Python
threads run while they work. It reads packages and caches, and downloads nothing:

```python
import mapglobe.heights as mh

layer = mh.Heights(root="C:/maps/heights")  # the bundled heights.json and geoid
# or a package made with GDAL: mh.Heights([mh.package_source("C:/maps/dem.gpkg")])
with layer.prepare(area=(4.0, 57.0, 32.0, 72.0), detail_m=30.0, network="offline") as p:
    heights = p.sample(lon, lat)     # arrays of one shape, or two numbers
    grid = p.grid((10.0, 59.0, 11.0, 60.0), 512, 256)  # float32, rows x columns
    print(p.report.as_dict())        # the sources, levels and tiles that made the answer
```

A prepare that cannot give what was asked raises `PrepareError`, with the report;
`missing="coarser"` takes the best there is instead. A point outside what was prepared
raises `OutsideError`. `mh.geoid_height(lon, lat)` gives the bundled geoid's heights.

## Building it

From a clone, with Qt 6.12 for your compiler and a Python that has PySide6 6.12 and
NumPy ([building.md](building.md)):

```
pip wheel . -C cmake.define.MAPGLOBE_QT_DIR=C:/Qt/6.12.1/msvc2022_64
```

or with CMake, which puts the package in `build/msvc/python/mapglobe`:

```
cmake --preset msvc -DMAPGLOBE_BUILD_PYTHON=ON -DPython_EXECUTABLE=<that python>
cmake --build --preset msvc
```

On Linux and macOS the package has its own SQLite as a library, `libmapglobe_sqlite3`,
which both modules use. A program that opens MapGlobe's tile files with Python's
`sqlite3` too should build MapGlobe with `-DMAPGLOBE_SQLITE=python`
([tile-store.md](tile-store.md), section 5).
