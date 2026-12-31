# MapGlobe in Python

There are two globes, and two ways to install:

| | `pip install mapglobe` | `pip install "mapglobe[qt]"` |
|---|---|---|
| The globe | `mapglobe.Globe` | that, and `mapglobe.qt.GlobeWidget` |
| Where it is shown | a window of its own, or a Jupyter notebook's cell | in your PySide6 application's own window, among its other widgets |
| What draws it | your browser (WebGL 2) | Qt: Direct3D, Vulkan, Metal or OpenGL |
| What is installed with it | NumPy | NumPy and PySide6-Essentials (about 80 MB to download) |
| For | scripts, notebooks, looking at data | desktop applications made with Qt |

**Why two?** Most programs only need to show a globe, and nearly every computer has a browser
that can draw one. So `Globe`, the standard one, uses that: it is small to install, and works
in scripts and in notebooks. A globe among the other widgets of a Qt application has to be a
Qt widget. That needs Qt, which is large, and in the version MapGlobe was built with: PySide6
6.12. So it is an extra, for those who need it. (Up to 0.4.0, `pip install mapglobe` installed
PySide6 too. A program that uses `mapglobe.qt` now asks for `mapglobe[qt]`.)

The objects are the same, and so are nearly all the calls. What differs:

| | `Globe` | `GlobeWidget` |
|---|---|---|
| Signals | call your function from a thread of the globe's own | Qt's signals, in the GUI thread |
| Buttons on the globe | a panel; `Globe(controls=False)` leaves it out | none: your application has its own |
| Maps | `load_basemaps(...)`, `set_basemap(name)` | `GlobeWidget(tiles_dir, name)`, `load_basemaps(tiles_dir)`, `set_layers(names)` |
| Downloaded tiles | kept by the browser, for as long as it likes | kept in the tiles folder |
| Terrain from height files of your own | no | yes |
| Pictures | `picture()`, `save_image(path, width, height)` | `render_image()`, `save_image(path)` |
| Frames with distances, off the screen | no | `OffscreenGlobe` |

The package has three parts:

- **`mapglobe`**: `Globe`, the objects (`ShapeItem`, `SphereItem`, `ConeItem`, `ImageItem`,
  `GridItem`, `ModelItem`, `Grid3DItem`, …), the ready-made outlines and the star catalogue.
- **`mapglobe.qt`**: `GlobeWidget`, a PySide6 `QWidget`, and `OffscreenGlobe`, with the
  objects again, so that one import is enough. Without PySide6, importing it says what to
  install.
- **`mapglobe.heights`**: the height layer: heights of an area or of points, with NumPy
  arrays in and out. No Qt.

The wheels are for Python 3.10 to 3.15 on Windows (x64), Linux (x86-64, glibc 2.34 or
newer) and macOS (Apple silicon, 14 or newer). Elsewhere, build it (below).

## The globe in a window or a notebook

```python
import mapglobe

globe = mapglobe.Globe()
globe.add_object(mapglobe.LabelItem(10.75, 59.91, "Oslo"), "oslo")
globe.fly_to(10.75, 59.91, 2_000_000)
globe.objectClicked.connect(print)
globe.show()
```

The globe can be changed before it is shown and while it is, from any thread. A page that is
loaded again shows it as it was, from where the user had turned it.

**In a script**, `show()` opens a window and waits until it is closed, since the globe ends with
the program. For a script that goes on itself:

```python
import time

globe.show(block=False)
for k in range(600):
    globe.set_object_pose("oslo", 10.75 + 0.001 * k, 59.91)
    time.sleep(1 / 30)
globe.wait()                         # until the window is closed
```

The window is Chrome's, Edge's, Brave's or Chromium's. With only another browser, such as
Firefox or Safari, the globe opens in a tab of it. It needs WebGL 2, which every browser of
recent years has. A browser may turn it off after a fault in its graphics, for every page. The
globe then says so: restart the browser, and see that graphics acceleration is on in its settings.

**In a notebook**, `show()` puts the globe in the cell, and the cells after it go on changing it.
Drag its lower right corner to make it higher. `show(window=True)` opens a window there too.
The notebook [examples/globe.ipynb](../examples/globe.ipynb) goes through most of this.

The page comes from a small server in the Python program, which answers only this computer, at
an address (`globe.url`) with a secret in it.

**A notebook whose Python runs on another computer** than the browser, as in Google Colab or on
a JupyterHub, cannot reach that server. There the globe comes over the notebook's own
connection, which needs `pip install "mapglobe[notebook]"` (it adds anywidget) before the
notebook's page is opened, or reload the page after it. `show()` finds out by itself in Colab,
on a JupyterHub, in GitHub's Codespaces and where Python was started over SSH; elsewhere say
`show(remote=True)`. The one difference: while a cell runs, Python does not hear of clicks until
the cell has ended, or waits in `settle()`, `picture()` or `wait()`.
[An example to open in Colab](https://colab.research.google.com/github/cstausland/mapglobe/blob/main/examples/colab.ipynb)
is in [examples/colab.ipynb](../examples/colab.ipynb).

**Signals** tell what the user does: `objectClicked`, `emptyClicked`, `objectHovered`,
`viewChanged`, `handleDragged` and the others of `GlobeWidget` (below). `connect(function)` has
the function called, from a thread of the globe's own, one call at a time. It may call the
globe, but not `wait()` or `settle()`. A program with its own GUI passes the news on to its own
thread.

**Maps.** The bundled Natural Earth map is always there. `load_basemaps` adds others:

```python
globe.load_basemaps("C:/maps")             # a folder with a basemaps.json or GeoPackages
globe.load_basemaps("C:/maps/city.gpkg")   # or one GeoPackage of tiles
globe.load_basemaps({"osm": {...}})        # or entries as in a basemaps.json
globe.set_basemap("osm")
```

[The guide](guide.md#tile-sets-and-layers) shows an entry. The user can choose among the maps in
the panel. Tiles on this computer are looked for first; the browser fetches the others from the
entry's address, whose site must let pages have them (CORS), as most do. Each call takes the
place of the one before.

**Pictures.** `globe.picture(width, height)` is the globe as it is now, as a PNG: a notebook
shows it, `.save(path)` writes it, and `.png` has its bytes. `globe.save_image("oslo.png", 1600,
900)` does it in one go. A browser out of sight draws it (Chrome, Edge, Brave or Chromium), so
the globe need not be shown. It takes a few seconds. Where Python has no browser, as in Colab,
the page of a notebook that shows the globe draws it: `show()` the globe first.

`settle()` waits until a page shows everything asked for so far, and `close()` ends the globe;
`with mapglobe.Globe() as globe:` closes it at the end.

## The widget for Qt

This needs `pip install "mapglobe[qt]"`. `mapglobe.qt` uses the Qt libraries that PySide6
has, so PySide6 must have the same minor version as the Qt it was built against: 6.12.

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

## Objects

These are the same for both globes. The examples were written with `import mapglobe.qt as mg`;
for `Globe`, use `import mapglobe as mg`.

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
sensor's cone flies a track drawn for its last 90 seconds, the camera following it, in a Qt
application (with `Globe`, a loop with `time.sleep` in place of the timer):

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

## Signals and calls

The signals of both globes are named as a 2D map widget's often are: `statusChanged`,
`viewChanged`, `objectClicked`, `objectHovered`, `emptyClicked`, `doubleClicked`,
`contextMenuRequested`, `pointClicked`, `pointHovered`, `handleDragged`,
`handleReleased`, `handleClicked`, `rulerChanged` and more. Their methods are those of
[the guide](guide.md): layers, objects and moving them, handles and the ruler, the camera
(`fly_to`, `zoom_to_bbox`, `view_state`, `follow_object`, `set_field_of_view`, and
`set_camera_pose`, `set_camera_input`, `set_max_distance` and `set_star_rotation` for a
camera the application places), the lit look, the stars, terrain, and `save_image`.
`set_camera_pose(eye, forward, up)` takes three (x, y, z) sequences in ECEF metres, and
`camera_pose()` gives a dict of them; `set_star_rotation` takes a 3 × 3 nested list or
array, or `None`.

The terrain: `set_terrain(True)` takes the heights from the bundled `heights.json` (AWS's
Terrarium tiles, downloaded as needed), or, in the Qt version, from the sources given to
`set_height_sources` (`mapglobe.heights` sources, or paths of GeoPackages of heights);
`set_vertical_exaggeration(2.0)` draws the heights twice as high.

## Off the screen

This is in the Qt version only.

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

With `QT_QPA_PLATFORM=offscreen` on Windows, labels need two more lines
([why](guide.md#frames-drawn-off-the-screen)):

```python
os.environ["QT_QPA_FONTDIR"] = r"C:\Windows\Fonts"   # before the application is made
app = QApplication([])
app.setFont(QFont("Segoe UI"))
```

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

`mapglobe.heights` comes with both ways to install, and needs no Qt. It has the height sources, `prepare`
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
NumPy ([building.md](building.md), which also says how to build `Globe`'s page, and what is
built without Qt):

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
