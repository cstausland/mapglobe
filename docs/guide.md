# The globe, part by part

The names here are those of `mapglobe::qt::GlobeView` in C++ (`globe_view.hpp`); the
Python `GlobeWidget` has the same methods ([python.md](python.md)). The headers in
`include/mapglobe` describe every part in full.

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
`set_layers(names)` change what is shown; each layer has `set_layer_visible`,
`set_layer_opacity` and `set_layer_shading`. The URL takes `{z}`, `{x}` and `{y}` (row 0
the top), `{-y}` (row 0 the bottom, as TMS), `{s}` (one of the `subdomains`) and
`{apikey}` (an application gives the key, `TileSet::api_key`). Downloads go into the tile
set's cache, `<folder>.gpkg`, and offline packages listed in `"packages"` are read first
([tile-store.md](tile-store.md)). Follow each tile server's terms: OpenStreetMap's ask for
a User-Agent that names the application (`set_user_agent`).

`set_coastlines` and `set_graticule` draw the bundled coastlines and a graticule on top.

## Objects

`add_object(item, id)` adds an object; the id is what picking, hovering and clicks report,
and `remove_object_id`, `set_object_visible`, `set_object_z` and `set_object_highlighted`
take it. The items (`globe_objects.hpp`; in Python, `mapglobe`):

- `ShapeItem`: a line, a wall down to the ground, a fill (with holes), a prism, or a
  corridor (`corridor_width`, `corners`);
- `PointSetItem` and `add_points`: symbols, icons and labels at points, in pixels, up to
  millions of them;
- `LabelItem`, `MeshItem`, `SphereItem` (spheres and ellipsoids, whole or in parts),
  `ConeItem` (beams, with their footprint on the ground), `ImageItem` (a picture on the
  ground, on four corners or on a box), `GridItem` (coloured cells in a `LonLatFrame`,
  `LocalFrame`, `PolarFrame` or `CornerFrame`) and `ModelItem` (glTF 2.0, with moving
  parts and a minimum size in pixels);
- `Grid3DItem`: a 3D grid of values seen through as a cloud ([below](#3d-grids)).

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
