# The globe, part by part

The names here are those of `mapglobe::qt::GlobeView` in C++ (`globe_view.hpp`); the
Python globes, `Globe` and `GlobeWidget`, have the same methods, but for a few
([python.md](python.md)). The headers in
`include/mapglobe` describe every part in full. Most of these calls need no Qt: they are
those of `mapglobe::globe_view::GlobeView`, which the Qt view derives from (*Another
platform's view*, at the end).

## Tile sets and layers

The bundled Natural Earth base layer is always there, at the bottom. Other tile sets are
entries in a `basemaps.json`, in a tiles folder:

```json
{
  "osm": {
    "title": "OpenStreetMap",
    "projection": "EPSG:3857",
    "top_left": [-20037508.342789244, 20037508.342789244],
    "resolution_z0": 156543.03392804097,
    "matrix_size_z0": [1, 1],
    "tile_size": 256,
    "min_zoom": 0,
    "max_zoom": 19,
    "extension": "png",
    "url_template": "https://tile.openstreetmap.org/{z}/{x}/{y}.png",
    "attribution": "© OpenStreetMap contributors",
    "cache_days": 30
  }
}
```

`GlobeWidget(tiles_dir, "osm")` shows it on top, and `load_basemaps(tiles_dir)` and
`set_layers(names)` change what is shown (Python's `Globe` has `load_basemaps(folder)` and
`set_basemap("osm")`); each layer has `set_layer_visible`,
`set_layer_opacity` and `set_layer_shading`. The URL takes `{z}`, `{x}` and `{y}` (row 0
the top), `{-y}` (row 0 the bottom, as TMS), `{quadkey}` or `{q}` (below), `{s}` (one of the
`subdomains`) and `{apikey}` (an application gives the key, `TileSet::api_key`). Downloads go into the tile
set's cache, `<folder>.gpkg`, and offline packages listed in `"packages"` are read first
([tile-store.md](tile-store.md)). Follow each tile server's terms: OpenStreetMap's ask for
a User-Agent that names the application (`set_user_agent`).

Some servers name a tile by its quadkey, one text in place of `{z}`, `{x}` and `{y}`, as Bing
Maps does. The entry is the same but for the address, and for the lowest level, since level 0
has an empty quadkey, which such servers seldom have a tile for:

```json
    "min_zoom": 1,
    "url_template": "https://tiles.example.org/{quadkey}.png",
```

This is for addresses only, of maps and of heights: folders of tiles and GeoPackages keep their
layout. The tile set must be one tile at level 0 (`"matrix_size_z0": [1, 1]`), as Web Mercator's
is.

`set_coastlines` and `set_graticule` draw the bundled coastlines and a graticule on top.

## Objects

`add_object(item, id)` adds an object; the id is what picking, hovering and clicks report,
and `remove_object_id`, `set_object_visible`, `set_object_z` and `set_object_highlighted`
take it, as do the calls that move objects ([below](#things-that-move)). The items
(`globe_objects.hpp`; in Python, `mapglobe`):

- `ShapeItem`: a line, a wall down to the ground, a fill (with holes), a prism, or a
  corridor (`corridor_width`, `corners`); a line with `measures` is a track, drawn between
  two of them;
- `PointSetItem` and `add_points`: symbols, icons and labels at points, in pixels, up to
  millions of them;
- `LabelItem`, `MeshItem`, `SphereItem` (spheres and ellipsoids, whole or in parts),
  `ConeItem` (beams, with their footprint on the ground), `ImageItem` (a picture on the
  ground, on four corners or on a box), `GridItem` (coloured cells in a `LonLatFrame`,
  `LocalFrame`, `PolarFrame` or `CornerFrame`) and `ModelItem` (glTF 2.0, with moving
  parts and a minimum size in pixels);
- `Grid3DItem`: a 3D grid of values seen through as a cloud ([below](#3d-grids)).

A `SphereItem` with an `image` has that picture over it in place of its fill colour: a body
such as the Moon. The picture is an equirectangular map round the sphere's up axis, with
longitude 0 at its front, 90 east at its left (as on the Earth seen from outside) and
latitude 90 at its top. Pitch -90 turns the front down to the Earth and the top to the
north. It is drawn as a model is: opaque, lit by the sun, or unlit with `lit` false (the
Sun as a place). It casts and receives shadows and is picked with the index -1.

`circle`, `ellipse`, `sector`, `annulus` and `corridor` give ready-made outlines, and
`map_outline(item)` what a 2D map draws for an item. An item's `altitude_mode` says what
its heights count from: `auto` (on the ground when all are 0, else above sea level),
`ground`, `relative` (above the ground), `msl` (above the geoid) or `ellipsoid`.

For editing, `set_handles` puts drag handles on the ground (the application decides
where a dragged handle goes: `handleDragged`, `move_handle`), `set_handle_guides` draws
lines between them, and `set_ruler_enabled` turns on the ruler.

## 3D grids

A `Grid3DItem` (`globe_grids3d.hpp`) draws a 3D grid of values as a cloud seen through: a
radar's volume scan, a weather model's field, an ash or smoke forecast. A grid's frame
places its cells, with a vertical axis:

- in a `LonLatFrame` or a `LocalFrame`, layer k is centred at `heights[k]` metres
  (increasing, at least two);
- in a `PolarFrame`, a radar's volume scan, the columns are gates by slant range along the
  beam, which bends with the 4/3 Earth, the rows are rays, and layer k is the sweep at
  `elevations[k]` degrees above the horizon (increasing, at least one), `beam_width`
  degrees wide, from the antenna at `alt` metres.

The `levels` are layers × rows × cols, layer by layer and row by row (in Python a 3D
array); NaN is no value. Heights count from sea level (`altitude_mode` `auto` or `msl`) or
from the ellipsoid (`ellipsoid`). A level of 0 to 1 takes `colours[floor(level × n)]` of
the n colours, the last above 1; one below 0 takes `below_colour` ("" for none). A
colour's alpha is the opacity of `opacity_distance` metres of it: a thin layer is faint
and a deep one dense. The vertical exaggeration draws a cloud taller, not denser. `smooth`
(the default) blends the levels between the cells' centres; without it each cell has one
colour.

Each pixel's ray is marched through the grid's box in steps of about half a cell (at most
512, or 64 on a device that draws on the CPU), and stops at the ground and the objects in
it. 3D grids are drawn after everything else, far to near. Their colours are their own in
both looks; in the lit look they are seen through the haze. They cast no shadows. A grid
has at most 2048 cells along an axis and 2^25 in all.

A pick hits a 3D grid where the ray has gathered half its opacity. The index
(`object_at`, `pointHovered`, `pointClicked`) is that cell's in the levels,
`(layer × rows + row) × cols + col`. On a 2D map (`map_outline`) a 3D grid is its
footprint: its frame's outer edge, or for a radar the ground under its beams (a circle, a
ring or a sector).

The demo's *Tests* menu shows a radar's volume scan and an ash cloud
(`tools/demo_volume.hpp`; the snapshot tool takes `--volumes`), and a larger made-up storm
in each frame (`--volume-trial`, `--volume-frame lonlat|local|polar`).

## Things that move

MapGlobe keeps no clock: the time is the application's. At each tick of its own timer (or
as a slider moves) the application says where things are then, and the next frame draws
them there. The calls are cheap enough for that: they change what the objects' draws are
given, and build nothing again.

**Poses.** `set_object_pose(id, pose)` moves a `ModelItem`, a `SphereItem`, a `ConeItem` or
a `LabelItem` and turns it: lon, lat and alt (counted as its `altitude_mode` says),
heading, pitch and roll in degrees. A cone takes them as its azimuth, elevation and roll; a
cone aimed at a `target` or along a `direction` keeps its aim and takes only the roll; a
label only moves. `set_object_poses(ids, poses)` moves many in one call (in Python, arrays
of lons, lats, alts, headings, pitches and rolls); all are checked first, and none moves if
one is refused. A pose costs a few microseconds: a thousand objects move in a few
milliseconds a tick, and the frame after is as fast as one with nothing moving. What depends
on the place is made again: a cone's footprint, and a label on the terrain is placed on it
again. The item keeps its pose, so it is where it was moved when it is made again.

**Tracks.** A `ShapeItem` that is an open line (not a corridor) can carry `measures`: a
value at each point, rising along each line, such as the time each point was passed or the
distance flown. `shown` (from, to; either may be infinite) draws only the part between those
values, cut between points too, so that a trail ends at its aircraft. Its wall, when it is
extruded, is cut the same way, and its dashes stay where they are along the line as the
range moves. `set_object_range(id, from, to)` and `set_object_ranges(ids, froms, tos)`
change the range without building the line again (well under a microsecond a track). A
2D map gets the same part from `map_outline(item)`, cut where the globe cuts it, for the
item's own `shown`: the scene's range is the scene's, so set it on the item too. A
track's hidden parts are not picked. A track that grows from live data, its points not
known ahead, is added again with its new points.

**Meshes and lines moved as a whole.** A `ShapeItem` or a `MeshItem` can carry a
`transform`: a rotation and a shift in ECEF (the Earth-centred, Earth-fixed frame, in
metres), from where its points are as given to where they are drawn. A point p is drawn at
rotation × p + translation, the lines between the points as they would be without it.
`set_object_transform(id, transform)` changes it without building anything again (no
transform: back where the points are), and `set_object_transforms(ids, transforms)` changes
many in one call; all are checked first, and none moves if one is refused. An orbit drawn
in an inertial frame is the same points turned about the Earth's axis at each tick: give
its points as they are in that frame at one time, and at each tick the turn from then to
now. A hundred orbits of 720 points are turned in well under a tenth of a millisecond a
tick, and the frame after is as fast as one with nothing moving.

Only an item wholly in the air moves this way: its heights (and a prism's top) count from
sea level or the ellipsoid, not from the ground, and it has no wall down to the ground. What
is on the ground or counts from it cannot move as a whole. The rotation must be one (within
1e-6). Picking, culling and shadows follow the object where it is drawn, and a 2D map gets
the moved outline from `map_outline(item)`. The item keeps its transform, so it stays where
it was moved when it is made again. A shape with a transform has its lines in few pieces,
which are quick to move: give it its transform when it is added (the identity, if it is
not moved yet), or it is built again the first time it gets one.

**Segments.** `set_segments(id, starts, ends, colours, width)` adds or replaces an object of
straight segments: the lines of sight from a ground station to a satellite, or the links of
a chain. Each end is lon, lat and a height above the ellipsoid, and `colours` is one colour
for all or one for each segment. It is meant to be given again at each tick with the ends
where they are then, at a microsecond or two a segment. The object is a `ShapeItem` with a
ring for each segment ("straight", "ellipsoid", and `line_colours`, a colour for each
ring's line), so it is picked, hidden and removed as other objects are. A `ShapeItem` of
open lines can carry `line_colours` itself.

**Point sets.** `set_object_points(id, lons, lats, alts)` gives a `PointSetItem` new points,
as many as wanted, the rest of the item as it was: 10,000 points in about a millisecond and
a half.

**Grid values.** `set_grid_values(id, levels)` gives a `GridItem` new levels (rows × cols,
row by row; NaN for none), the rest of the item as it was: a coverage that changes with
time. Only the levels in the grid's texture are replaced. Its mesh, its frame's raster and
its colours are not built again. A million cells take under 4 ms, against 12 ms to add a
grid in a lon/lat frame on the ground again; a grid in the air, or in another frame, also
has its mesh or raster built when it is added. Picking takes the new levels at once, and
the item keeps them.

**Following.** `follow_object(id, range_m, heading, tilt, turn, duration)` has the camera
follow a model, a sphere, a cone or a label: at each frame it looks at the object's origin
from `range_m` metres, with `heading` and `tilt` (degrees; tilt 0 looks straight down),
from where the object is then, with no lag. Values left out are as the camera sees the
object now. With `turn` the heading counts from the object's own (a cone's azimuth), so the
view turns as the object does, as from a chase plane; without it, from north. `duration`
is the time of the way there, as `fly_to`'s (below 0 chooses one; 0 jumps), and the camera
lands where the object is by then. While it follows, orbiting (the middle button, shift
with the left button, the arrows or the wheel) and zooming (the wheel, the right button,
plus and minus) go round the object; panning, looking around, the arrows alone, a fly-to (a
double click, the N, U and R keys), `apply_view_state`, Escape and removing the object end
it. `followed_object()` gives the id followed ("" for none), and `stop_following()` leaves
the camera where it is.

The demo's *Tests* menu flies six aircraft on loops, each with its trail, a sensor cone
looking down ahead with its footprint, and a label (`tools/demo_moving.hpp`). The window
keeps the time: a bar at the bottom plays and pauses, has a slider and a speed, and
*Follow*; a right click on an aircraft follows it too. The snapshot tool takes `--moving
SECONDS` and `--follow`.

## The field of view

The camera sees 40° from the top of the view to its bottom. How much it sees across
follows from the view's shape: about 52° in a 4:3 window, 66° in a 16:9 one.
`set_field_of_view(degrees)` changes the angle, from 0.01° to 120°, and `field_of_view()`
gives it.

**What it changes.** The camera stays where it is. A smaller angle magnifies, as a long
lens does, and a larger one shows more round the same middle. On its own the angle changes
how much of the picture is seen, not its perspective, which comes from where the camera is.
The look an angle is known for comes with the distance that goes with it. At a narrow angle
the camera is farther off to show the same area, so mountains and depth flatten, as in a
photograph taken with a long lens. At a wide angle it is nearer, and the ground close by
looms large against the distance, as seen from a cockpit. The user gets there by zooming,
as always.

**Why the vertical angle.** A window made wider shows more at the sides and keeps what it
shows from top to bottom, as the globe always has. With a horizontal angle, a window made
wider would zoom in.

**A setting, not part of the view.** `view_state()` has no angle, and `apply_view_state()`
leaves it alone: a view saved at one angle shows more or less round the same middle at
another, from the same place. Ranges stay distances: `fly_to`'s and `follow_object`'s are
metres from the point looked at, whatever the angle, so at a narrow angle they show a
smaller area. `zoom_to_bbox` fits its box at the angle in use. A new angle does not move
the camera to keep the same area in view: that would show the change of perspective at
once, but it would also make a setting move the camera, which surprises people.

**What follows it.** What is measured in pixels stays in pixels: lines, symbols and labels
keep their widths, and models their minimum size; picking takes the same few pixels round
the pointer. The tiles' detail follows what a pixel shows: at a quarter of the angle a pixel
shows a quarter as much, and tiles two levels finer are loaded for the same place. The
graticule's spacing follows the area in view. Looking around turns the view by the angle
for a drag across its height, and an arrow key moves it a tenth of the view, so both feel
the same at any angle. The wheel, the right button and plus and minus zoom by moving the
camera, as before.

**Offering it in an application.** The angle is meant as an application's setting: a field
in its settings window, saved with its other settings. It is not meant for a key or the
wheel: zooming moves the camera, as people expect of a globe, and a second kind of zoom on
a key would be taken for it. Keep 40° as the default, so that nothing changes for users who
leave it alone. A choice of about 15° to 90° covers what a user would want for a look:
flatter at the low end, wide at the high end. Label it with its direction, for example
"Field of view (vertical)", in degrees. Below about 10° the view is a telescope, and at
0.01° a strong one: from the Moon's distance it shows 67 km from top to bottom. Seen from
far off, it needs tiles many levels down, which take longer to come.

**What it is not.** A view through a sensor's cone, or binoculars that narrow the view for
a moment, would set the angle from the cone or on a key and put it back afterwards. They can
be built on the same call, in the application.

The demo's *View, Field of view* tries a few angles, and the snapshot tool takes
`--field-of-view DEGREES`.

## The camera placed by the application

The camera is the user's to move with the mouse, the wheel and the keys. An application
that knows where a camera is, on a spacecraft, an aircraft or a sensor, places it itself.

**A pose.** `set_camera_pose(eye, forward, up)` puts the camera at `eye` (ECEF metres, x, y
and z from the Earth's centre) looking along `forward`, with `up` the picture's up. Up is
made square to forward, so it need only not lie along it, and neither needs a length of 1.
The camera may roll (the picture turned about the line of sight), look anywhere and stand
anywhere: far beyond where the user may zoom out, or under the ground. It jumps there, and
a flight, the drift after a drag and following end. `camera_pose()` gives the eye, forward
and up back, the two directions of length 1. Values that are not numbers, a forward of no
length, or an up along forward are refused, and the camera stays where it was.

**Kept as given.** With terrain on, the camera is lifted to stay above the ground as finer
heights come in. A pose is not: it stays where it was put until the user or a call moves
the camera. The first such move levels it: the roll goes, and the camera looks where it
looked. A drag then takes hold of the ground under the pointer in the level view. A click
leaves the camera as it is.

**The roll in the view.** `view_state()` has `roll` (degrees, the right side lowered) when
the camera has one; in Python the key is there only then. `apply_view_state` takes it, and
a view without a roll is level.

**The input off.** `set_camera_input(false)` leaves the camera to the application: the
mouse, the wheel and the keys no longer move it, and a press does not stop a flight the
application started. Clicks, double clicks, hovering and the context menu still come, and
so do the keys that are not the camera's (L for the lighting). An application that places
the camera at each tick, as from a satellite, turns it off. `camera_input()` gives the
setting.

**Far out.** The user may zoom out to 8 Earth radii, about 51,000 km from the Earth's
centre. `set_max_distance(metres)` allows from 2 Earth radii to 1e10 m (ten million
kilometres, 26 times the Moon's distance), and `max_distance()` gives it. A camera beyond a
new limit stays where it is: zooming out leaves it there, and zooming in brings it nearer.
A pose is not held to the limit.

**Near and far at once.** A camera a few metres from a spacecraft, with the Earth far
beyond it, sees from a few metres to hundreds of millions. The frame is then drawn in more
depth slices, up to eight, so that each keeps the depth precision it needs. There is nothing
to set.

**The stars' rotation.** MapGlobe places the stars for the time with the precession of
the equinoxes and the sidereal time. It leaves out nutation (up to 17″), aberration (20″),
UT1 − UTC (up to 13″) and the stars' proper motions: less than a pixel at the usual angles,
but many pixels at a degree or less. An application with its own Earth frame gives
`set_star_rotation(matrix)`: the 3 × 3 rotation from J2000 directions to ECEF, as rows.
`None` in Python, `std::nullopt` in C++, goes back to MapGlobe's own. A matrix that is not
a rotation is refused. Aberration is not a rotation: for arcsecond work, give the stars'
apparent places with `set_star_catalogue`.

The snapshot tool takes `--roll DEGREES`, and keeps a `--height` beyond 8 Earth radii.

## Frames drawn off the screen

An application that needs pictures rather than a window, such as a sensor's images or the
frames of a film, draws the globe off the screen. `OffscreenGlobe(width, height,
pixel_ratio)` (`offscreen_globe.hpp`) is a globe without a widget. It has a GPU device of
its own: Direct3D 11 on Windows, Metal on macOS, and OpenGL elsewhere, where it needs a
`QGuiApplication`. It draws frames `width` × `height` pixels large from its own camera.
`view()` is its `GlobeView`, with everything a widget has: layers, objects, the camera (a
pose, a view state), the look.

```cpp
mapglobe::qt::OffscreenGlobe sensor(1024, 768);
sensor.view().set_camera_pose(eye, forward, up);
sensor.settle();                        // the tiles in
const mapglobe::qt::OffscreenFrame frame = sensor.render();
// frame.rgba: 1024 x 768 x 4 bytes, frame.ranges: 1024 x 768 floats, frame.image(): a QImage
```

**Waiting for the tiles.** Frames are drawn when the application asks for one, not when
the globe would want one. Tiles, heights and images come through Qt's event loop.
`settle(timeout_ms)` draws frames and runs the loop until nothing is on its way, and says
whether it got there in time.

**A frame.** `render()` draws a frame, waits for the GPU, and gives its pixels, the top row
first. The colour is 8-bit RGBA, the same pixels a widget at that size and pixel ratio
shows. With it comes each pixel's distance from the eye in metres (float32), to the ground
or to the opaque mesh or model drawn there. Its error is that of the depth buffer: about a
part in ten million of the distance at the near end of a depth slice, growing to about a
part in a thousand at the far end. Where nothing is (space, the sky, and what only lines,
points and labels cover) the distance is infinite. `render(false)` leaves the distances
out, and is quicker.

The ground is the mesh that is drawn, not the ellipsoid itself. Each tile's mesh is flat
between its vertices, 32 steps to a side, and so lies a little inside the ellipsoid. Where the
tiles are large, as with the bundled map alone, a distance can be some 100 m longer than to
the ellipsoid. Finer tiles bring it closer.

**The size.** `set_size(width, height, pixel_ratio)` changes it. `pixel_ratio` is the
device pixels in a logical one: lines, points and labels are as wide as a widget's at that
ratio, and 1 suits a sensor's images. A side under 1 pixel or over the device's largest
texture is refused.

**Labels on Windows without a screen.** With Qt's `offscreen` platform
(`QT_QPA_PLATFORM=offscreen`) on Windows, Qt finds no fonts, and labels come out as boxes. Set
`QT_QPA_FONTDIR` to the folder of the fonts, `C:\Windows\Fonts`, before the application is
made. Qt's default font is then an arbitrary one of them, often a narrow one, so choose the
application's too: `QGuiApplication::setFont(QFont("Segoe UI"))`. With Windows' own platform,
the default, neither is needed.

**The colours are the screen's.** They are sRGB, 8 bits a channel, as the tiles are: no
stage before them has more. An application that models a detector turns them into linear
values and adds its own exposure and noise.

**A satellite's camera.** The demo's *Tests* menu has a made-up satellite passing over
northern Norway 700 km up (`tools/demo_sensor.hpp`). Its camera looks down, swung up to 25
degrees to either side of the track, with the top of its frame ahead along the track. At
each tick the demo:

- places an `OffscreenGlobe`'s camera at the satellite with `set_camera_pose(eye, forward,
  up)`: the satellite's position, the camera's centre line, and the track as up;
- draws a frame with `render(false)`, and shows it in a corner of the window with
  `set_overlay`;
- moves the satellite's model and a `ConeItem` with a rectangle of the camera's angles,
  whose footprint is the frame on the ground;
- gives the ground seen so far, a `GridItem` coloured by the time it was first seen, its
  new values (`set_grid_values`).

The snapshot tool takes `--sensor SECONDS`.

## Several globes in one program

A program can show several globes: widgets in one window or in several, and
`OffscreenGlobe`s. They share what can be shared:

- a tile that several views want is downloaded, saved and decoded once;
- each store file has one writer, and one connection for each reading thread, for all of
  them;
- views with the same height sources share one height layer;
- a model file is read and parsed once.

What each one shows is its own: its layers, objects, camera and look, and its textures and
buffers on the GPU (separate windows cannot share those).

## The stars

The stars are the Yale Bright Star Catalogue, bundled, drawn behind the globe where the sky
is dark. They are off by default: `set_stars(on, brightness)` turns them on (the demo's
*View, Stars*), and `set_time(unix seconds)` places them and the sun for a time (nothing,
or `None`, follows the clock). The catalogue's own values are data too:
`bundled_star_catalogue()` in C++, `mapglobe.star_catalogue()` in Python. The snapshot
tool takes `--stars`, `--star-brightness 1`, `--time 2026-12-09T23:36:00Z` and `--no-sky`.

## The lit look

The flat look, exact colours as on a 2D map, is the default. Lit (`set_lighting(true)`,
the demo's *View, Lighting*), the ground and lit meshes take the sun's light and the
sky's, in linear colour: day, a soft twilight and a dimmed night (`set_night_brightness`,
0.35 by default), the hills shaded by the terrain's normals as strongly as each layer's
`set_layer_shading` says (0 for maps with relief painted in). Walls, spheres and cones are
lit on the side in view, and ground fills as the ground. At night the sky dims and the
stars come out. Lines, points and labels keep their colours.
`set_sun_follows_camera(true)` puts the sun behind the viewer, so the side in view is lit
whatever the time. The snapshot tool takes `--lit`, `--sun-follows-camera`, `--night 0.35`
and `--shading 1`.

The atmosphere comes from tables of the air (`globe_atmosphere`, Hillaire's method): what
is left of light that crosses it, the light it scatters more than once, and the sky's
light on the ground. They depend on the air alone, are computed once, on the Host's
worker, the first time the lit look is drawn, and are bound for every pipeline as one
16-bit float texture. Once they are there, the lit look draws the sky through the air
(`shaders/atmosphere.glsl`): a march along each pixel's ray gives the blue sky, the
sunset's colours and the Earth's rim seen from space, with the sun's disc; the stars fade
under a bright sky; the sun's light on the ground and on objects takes the air's colour,
and the sky's light comes from the table; the ground and the lit objects are seen through
the air in front of them (haze), so far ground fades into the sky's colours. `set_sky`'s
height scale makes that air taller.

In the lit look the sun casts shadows (`set_shadows`, on by default; the demo's *View,
Shadows*): the terrain and the opaque meshes in view shade the ground and the lit meshes,
out to the shadow distance, where they fade out (`set_shadow_distance`; 0, the default,
makes it 40 times the height above the ground, from 5 km to 200 km). They come from
shadow maps (`globe_shadows`): the sun's view of the near part of the view, in up to four
cascades in one depth texture, drawn again only when what they hold changes. The snapshot
tool takes `--no-shadows` and `--shadow-distance 0`.

## The geoid

The geoid is the height of mean sea level above the WGS84 ellipsoid, from EGM2008 on a
5' grid (`globe_geoid::Geoid`; `height(lon, lat)`, and `heights()` for arrays). On the
desktop the grid is bundled: `bundled_geoid()` decodes it the first time it is asked for
(about 0.3 s) and keeps it. The browser build leaves it out: `GlobeView` fetches the file
(`egm2008-5.png`, 8.9 MB) from beside the page the first time terrain is turned on, and
the terrain shows once it has come (`set_geoid_url` names another place, which must then
allow the page to fetch it).

## Height sources and the height layer

The height sources are entries like basemaps, in `heights.json` (`globe_heights`): AWS's
Terrarium tiles are bundled as the first, and packages of GeoPackage's elevation
extension, made with GDAL, are read through the tile store. The tiles are decoded in the
core.

Heights are asked for in two steps (`globe_heights::Heights`): `prepare` reads the tiles
of an area or of points at the detail asked for, and `sample` gives heights from what it
read, at once, from any thread. A program without a globe uses the file-only Host
(`globe_file_host::FileHost`), which reads packages and caches and downloads nothing:

```cpp
mapglobe::globe_file_host::FileHost host;
mapglobe::globe_heights::Heights heights(host, sources, "C:/maps/heights", geoid);
mapglobe::globe_heights::Request request;
request.area = std::array{4.0, 57.0, 32.0, 72.0}; // west, south, east, north
request.detail_m = 30.0;                          // or request.level
request.network = mapglobe::globe_heights::Network::offline;
const auto handle = heights.prepare_and_wait(request);
const std::vector<double> lon = {10.75, 7.5}, lat = {59.91, 61.5};
std::vector<double> out(lon.size());
if (heights.report(handle).ok) {
    heights.sample(handle, lon, lat, out); // above the ellipsoid unless asked otherwise
}
heights.release(handle);
```

`need(request)` says what a request would need first (its tiles and their memory), and
`report(handle)` what made the answer: the sources, their levels and attributions, the
tiles used, with no data and missing. Python has the same in `mapglobe.heights`
([python.md](python.md)).

## Terrain

In a view, the height sources are those of `heights.json` in the tiles folder, or the
bundled one; their packages and caches are in the folder's `heights/` (without a tiles
folder, downloads are not kept). `set_terrain(true)` turns terrain on: the height store
(`globe_terrain::HeightStore`) prepares the heights of the surface tiles drawn,
downloading what is missing, and the camera's limit and its near and far planes follow
the ground. The surface's meshes are made at those heights, with normals from them (the
lit look shades the hills) and bounds that hold them. Tiles split until their meshes are
as fine as the heights. Lines and fills on the ground are draped on the meshes drawn (cut
at their triangles, `globe_drape`), points on the ground stand on them, and walls and
drop lines reach down below the ground in view. Without terrain, `msl` and `relative`
heights are above the ellipsoid. Objects above the ground move when better heights
arrive. The camera stays above the ground and zooms towards the point under the cursor on
it; the cursor's position and height, clicks, picking and handles are on the terrain, and
what the terrain hides is not picked.

`heights()` is the view's layer for a program's own prepares: `prepare` with a callback
on the GUI thread, or `prepare_and_wait` on another thread, since the Qt Host answers on
the GUI thread. The demo has *View, Terrain*, and the snapshot tool takes `--terrain`,
and `--heights folder` for a folder's `heights.json` (else the bundled one), with the
downloads kept in its `heights/`.

`set_vertical_exaggeration(factor)` (1, the natural height, by default) draws heights
`factor` times as far above or below sea level: the terrain's meshes, objects with
heights (in each `altitude_mode`; items on the ground stay on it) and point and line sets
with heights. The height layer, the cursor's height and `heights()` stay true. The demo
has *View, Vertical exaggeration*, and the snapshot tool takes `--exaggeration 1`.

Sources in Web Mercator end at 85.05 degrees. Past that, where the height layer has no
data, the ground drawn goes on each meridian from the height at the limit to the pole's
(`SOUTH_POLE_HEIGHT`, 2835 m above sea level; the sea in the north), so Antarctica's ice
does not end in a cliff. The layer itself still has no data there.

## Another platform's view

`mapglobe::globe_view::GlobeView` (`mapglobe/core/globe_view.hpp`, in `mapglobe::core`) is
the globe view without Qt: the scene, tile sets and layers, terrain, objects, the camera and
the status text. Code that only draws on a globe can take this class, and works with every
platform's view. `mapglobe::qt::GlobeView` derives from it and adds the frames on QRhi, the
tiles folders, the bundled data and `QImage` overlays.

`mapglobe::web::GlobeView` (below) is the one for a web page, without Qt.

Another platform derives from it in the same way. It gives the constructor a `Host`, hands
the Host's answers to `scene()`, and draws `scene().render(device)` with its own
`RenderDevice`. The protected functions say what else it may supply, such as the image of
the attribution's text.

Such a view has no bundled data. `set_data_url("https://example.org/globe/")` says where the
coastlines, the stars and the geoid's grid are, under their names in `data/`. Each file is
fetched when it is first shown. The globe does not wait for it, and `data_error()` says what
could not be had. `set_data(file, bytes)` gives the coastlines or the stars as bytes instead.

## In a web page

`mapglobe::web::GlobeView` (`mapglobe/web/globe_web_view.hpp`, built with Emscripten) is the
globe on a canvas, drawn with WebGL 2, without Qt:

```cpp
#include <mapglobe/web/globe_web_view.hpp>

int main() {
    static mapglobe::web::GlobeView globe("#globe"); // the canvas, as CSS selects it
    globe.set_data_url("data/");
    globe.set_coastlines(true);
    globe.fly_to(16.0, 64.0, 6.0e6);
}
```

The page's style gives the canvas its size. The view takes the mouse, the wheel and, while
the canvas has the focus, the keys. It draws only when something has changed. Everything
else is as in `mapglobe::globe_view::GlobeView`.

- **Touch.** One finger turns the globe, and two zoom and turn it, or tilt it when they move
  up or down together. A tap is a click, and two taps zoom in. For a globe in the middle of
  a text, `set_one_finger_for_page(true)` leaves one finger to the page, which scrolls.
- **Speed.** A screen with more than two pixels to a CSS pixel, as many telephones have, is
  drawn with two. `set_max_pixel_ratio(1.5)` is quicker and less sharp; 0 uses every pixel.
  Lighting costs the most, by the pixel, and more with terrain.
- **Several globes.** Each has its canvas and its own data. A browser keeps the graphics of
  about sixteen canvases, some telephones' fewer. A globe out of sight draws nothing.
- **Lost graphics.** A browser may take a page's graphics away, as telephones do in the
  background. When it gives them back the globe goes on as it was; `is_context_lost()` is
  true meanwhile.

- **The data.** The base layer's coarsest level is in the program, so there is a globe at
  once. `set_data_url` says where a copy of the `data/` folder is, for the base layer's
  finer levels, the coastlines, the stars and the geoid's grid.
- **Terrain.** `set_terrain(true)` is enough: the built-in height source (Terrain Tiles on
  AWS) is set from the start. `set_height_sources` takes others.
- **Tile sets.** `load_basemap_entries` takes the application's own. Their servers must
  allow the page to fetch from them (CORS). Only the browser's own cache keeps tiles.
- **Images and models.** `web_host().set_file(path, bytes)` gives the globe a file, such as
  an icon or a glTF model, under a path. A path that is an http or https address is fetched.
- **Labels.** They are drawn with the page's fonts; `web_host().set_font(family)` chooses.
