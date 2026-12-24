# Shared test cases

The files here hold test cases as data: inputs and the outputs expected for them. They
were recorded with the first version of MapGlobe, written in Python; the C++ code runs
the same files, which is how the port showed that it behaves the same. Change them only on purpose, with the reason: they are what the
code is measured against. `tests/case_runner.*` runs them; this file says what each
kind of case means: how to run it, and how outputs are compared.

Three older files have formats of their own, described in their `description` and read by
their own tests: `depth_slices.json`, `polygons.json` and `web_mercator.json`.

## Common rules

A file is an object:
- `description`: text;
- `kind`: `calls`, `camera`, `gestures` or `scene`;
- `tolerance`: `{"rel": r, "abs": a}`;
- `cases`: a list.

A case may have its own `tolerance`. A case holds its inputs, and its outputs under
`result` (`calls`, `camera`) or `outputs` (`gestures`, `scene`: one per event or step).

Values:
- Lists are arrays and tuples; `null` is "none".
- NaN and the infinities are the strings `"nan"`, `"inf"` and `"-inf"`.
- Results computed in float64 are stored to 12 significant digits; float32 data
  (uniforms, buffers) to 9. Nine digits are exact as float32, but not as the double the
  comparison uses, so a case of float32 values needs a relative tolerance of at least
  about 1e-8 (one float32 step is about 1.2e-7).
- float32 data made from float64 positions (instances, vertices) can move by one float32
  step from platform to platform: the maths libraries' sin and cos differ in their last
  bit. Cases of such data allow a relative 1e-6.

Comparison:
- Two numbers agree when `|a - b| <= abs + rel * max(|a|, |b|)`.
- Integers, booleans, strings and `null` must be equal.
- Lists must have the same length, and objects the same keys.
- Headings wrap at 360 degrees: the key `heading`, and index 3 of the lists under
  `camera` and `look_at`.
- A `columns` list holds statistics per column `[min, max, mean, rms]`. Each value
  agrees within the tolerance of the column's scale, `max(|min|, |max|)`.

## calls

`{"function": "Module.function", "args": [...], "result": ...}`: one function of the
core, as named in the Python code. Wrappers in the case runner adapt a few:
- `GlobeCamera.pose_from_look_at` and `interpolate_look_at` take and give a LookAt as
  `[lon, lat, height, heading, tilt, range]`;
- `GlobeTiles.build_tile_mesh` gives `{centre, count, columns}`;
- `GlobeTiles.build_indices` gives `{count, sum, first, last}`;
- `GlobeLines.read_lines_file` takes a path from the project folder and gives counts and
  statistics.
- `GlobeAtlas.pack` places images of the given `[width, height]` in one new atlas, in
  order, and gives `[page, x, y]` for each, or `null` when there is no room;
- `GlobePoints.PointSet` takes `lons, lats, heights, anchor, offset, [width, height],
  ratio` and gives the set's heights, per chunk its sphere, horizon point, point numbers
  and statistics of its instances and positions, and `quad(ratio)` for a ready image of
  that size.
- `GlobeMeshes.vertex_normals` and `wall_mesh` take and give points as `[x, y, z]` lists
  and triangles as `[i, j, k]` lists;
- `GlobeMeshes.MeshPart` takes `points, triangles, colours, heights, ground, lit` and
  gives the part's heights and flags, and per chunk its sphere, horizon point, index
  statistics `[count, min, max, sum]`, and the statistics of its vertices (as in frame
  summaries) and positions.
- `GlobePolygons.polygon_mesh` takes `rings, path, step, top` (rings closed with
  `GlobeObjects.ring_arrays`) and gives the mesh's counts and statistics of its points,
  top points, triangles, heights, densified rings and ring points, and its area.
- `GlobeObjects.build_parts` takes an item spec (as the scene's `object` step) and an
  object id, and gives per part its kind, role, chunk count, heights and ground, then
  for lines the segments, path and point statistics; for points the count, image key,
  anchor and offset; for meshes the triangles, translucent, lit and vertex statistics.
- `GlobeEditing.build` takes `handles` (`[id, lon, lat, symbol]`), the selected handle,
  `guides` (`[lons, lats]`) and the ruler (`null` or `[step, lon1, lat1, lon2, lat2]`), and
  gives per set its kind, role (`handles` for the handles), z above `ON_TOP`, and the
  same summary as `build_parts`.

## camera

Inputs:
- `viewport` `[width, height, pixel ratio]`;
- `state` `{lon, lat, height, heading, tilt}`, applied with `apply_state`;
- `pixels`: logical pixels, `[x, y]` from the top left;
- `points`: `[lon, lat, height]`;
- optionally `ground_height` and `max_height` for `near_far`.

`result`:
- `state` after applying it (normalised);
- `eye`;
- `axes` (`forward`, `up`, `right`);
- `view_rotation` (rows: right, up, back);
- `near_far`;
- `projection_gl` for those planes (row-major);
- `cos_half_diagonal`;
- per pixel: the ray's direction, and the ground under it (`[lon, lat, height]` or
  `null`);
- per point: `[x, y, in_front]`;
- `centre_ground`;
- `look_at`: the controller's `current_look_at()`.

## gestures

Inputs:
- `viewport` and `state` as above;
- `options` (`keep_north`, `double_click_zoom`, `inertia`);
- `events`, each with the time in seconds last:
  - `["press", x, y, button, modifiers, t]`;
  - `["move", x, y, t]`;
  - `["release", x, y, button, t]`;
  - `["double_click", x, y, button, t]`;
  - `["wheel", x, y, delta, modifiers, t]` (120 per notch);
  - `["key", name, modifiers, t]`;
  - `["tick", t]`;
  - `["run", t, seconds]`: ticks at 60 Hz from `t` until nothing animates or the
    seconds are up. Its result is the number of ticks.

Buttons: left 1, right 2, middle 4. Modifiers: Shift 1, Ctrl 2, Alt 4.

Each output:
- `camera` `[lon, lat, height, heading, tilt]`;
- `result`: what the call returned, or `null`;
- `changed`: how often `camera_changed` was called;
- `events`: the listener's other calls, `[name, args...]`;
- `animating`.

## scene

A file of this kind also has `tile_sets`: the text of a `basemaps.json`. Each case is a
script, `steps`, run on a `GlobeScene` with:
- **a recording host:**
  - `now()` is the time set by `time` steps;
  - `wall_time()` is 1.7e9;
  - requests are recorded, and wait for `answer`.
- **a recording device:** it keeps the buffers' bytes, and gives handles 1, 2, ... in
  the order resources are made.

Each output has:
- `events`: the listener's calls during the step, `[name, args...]`;
- `requests`: what the step asked of the host:
  - `["read", path, max_size]`, with `/` in paths;
  - `["fetch", url, user_agent, save_path]`;
  - `["symbol", name, size, fill, outline, outline_width]`;
  - `["label", text, font_size, colour, background, padding]`;
  - `["cancel"]`.
- what the step gives, listed below.

Steps (`op`, then its fields):
- **The clock:** `time` `t` sets the host's clock (seconds).
- **Layers:**
  - `layers` `names` (optional `root`, default `tiles`) sets the layers, bottom first;
  - `layer_visible` `id`, `on`;
  - `layer_opacity` `id`, `opacity`;
  - `feather` `degrees`;
  - `user_agent` `text`;
  - `download` `on`.
- **The view:**
  - `resize` `width`, `height`, `ratio`;
  - `view` `state` (`apply_view_state`);
  - `state` gives `state` (`view_state()`);
  - `sky` `on`, `zenith`, `horizon`, `height_scale` (each may be missing);
  - `depth` `mode`, `ratio` (`set_depth_slicing`);
  - `fly_to` `lon`, `lat`, `range`, `heading`, `tilt`, `duration`;
  - `zoom_to_bbox` `west`, `south`, `east`, `north`.
- **Frames:**
  - `select` adds one to the scene's frame number, and gives `tiles`, `[z, x, y]` in
    order: `SurfaceTiles.select` with the camera's far plane (`near_far(0, 0)`) and
    `GlobeDepth.MIN_NEAR`.
  - `render`, with optional `full`, gives:
    - `frame` (below);
    - `stats`: `[tiles, draws, slices, max level, textures, loading]`;
    - `loading` (`is_loading()`).
  - `answer` answers all pending requests in the order they were made, and gives
    `answered`, the count. Images come at the requested size: tiles 256 x 256 grey
    (128), symbols and labels white (255). Sizes:
    - a symbol is `ceil(size + 2 * outline_width) + 2` square;
    - a label is `ceil(0.6 * font_size * longest line + 2 * padding)` wide and
      `ceil(1.3 * font_size * lines + 2 * padding)` high.

    A request whose path, URL, symbol name or text contains a string in `missing`
    fails as missing. One containing a string in `busy` fails with `retry_after`.
  - `delayed_frames` gives `delays`: the seconds of each frame asked for with
    `request_redraw_after` since the last `delayed_frames` (a download to try again).
  - `missed` gives `missed`: the last frame's `SurfaceTiles.missed`, the imagery tiles
    it drew an ancestor (or nothing) in place of, as `[layer, z, x, y, state]`, sorted.
- **Lines and points:**
  - `lines` `id`, `lons`, `lats`, `starts`, `colour`, `width`, optional `dash`, `gap`,
    `height`, `densify`;
  - `lines_visible`;
  - `remove_lines`;
  - `graticule` `on`;
  - `points` `id`, `lons`, `lats`, optional `heights`, then `colour`, `size`,
    optional `outline` and `outline_width`.
- **Objects:**
  - `object` `id`, `item`: `{"type": "shape" | "points" | "label" | "mesh", ...}` with
    the keyword arguments of `ShapeItem`, `PointSetItem`, `LabelItem` or `MeshItem`;
  - `object_visible`;
  - `highlight`;
  - `object_z` `id`, `z`;
  - `remove_object`;
  - `overlay` `name`, `width`, `height`, optional `corner` and `margin` (pixels of 200).
- **Pointer, keys and picking.** A pointer step takes `x`, `y`, or `lon`, `lat`
  (optional `height`), projected with the camera at that step, plus optional `dx`, `dy`:
  - `press` `button`, optional `modifiers` gives `result`;
  - `move`;
  - `release`;
  - `double_click`;
  - `leave`;
  - `wheel` `delta`;
  - `key` `name` gives `result`;
  - `pick` gives `object`, `[id, index]`;
  - `screen` `lon`, `lat` gives `screen`, `[x, y, in_front]`;
  - `cursor` gives `cursor`, `[inside, on_ground, lon, lat]`.
- **Editing:**
  - `handles` `handles`, `[[id, lon, lat, symbol], ...]`;
  - `selected_handle` `id`;
  - `fixed_handles` `ids`;
  - `guides` `lines`, `[[lons, lats], ...]`;
  - `ruler_enabled` `on`;
  - `set_ruler` `lon1`, `lat1`, `lon2`, `lat2`, optional `measuring`;
  - `ruler` gives `ruler` (`null` or `[lon1, lat1, lon2, lat2, metres, azimuth]`) and
    `measuring`.

### Frame summaries

`frame` is `{"passes": [...]}`. Each pass has:
- `clear`: the clear colour;
- `slices`, far first. Each slice has `near`, `far`, `cut` `[near, far]`,
  `depth_range`, `clear_depth`, and `draws`.

A draw is `[pipeline, vertex buffer, index buffer, index count, texture, instance buffer,
instance count]`. Pipelines are numbered as in `GlobeDevice`: surface 1, line 2,
billboard 3, sky 4, mesh 5, translucent mesh 6, overlay 7. Buffers and textures are
numbered 1, 2, ... in the order the frame first uses them, and 0 is none. So the numbers
don't depend on the order the resources were made in.

With `full`, a summary also has:
- each slice's `projection` (with the device's clip-space correction; row-major) and
  `uniforms` (one row of 64 floats per draw);
- each pass's `frame_uniforms`;
- `buffers`, in that numbering. Each buffer is `{kind, bytes}` plus:
  - `indices` `[count, min, max, sum]` for index buffers;
  - or `columns` for vertex and instance data, laid out by pipeline:
    - surface vertices: 9 floats;
    - line and billboard corners: 2;
    - line instances: 14;
    - point instances: 6;
    - mesh vertices: 9 floats, then the 4 colour bytes.

    Line instances and mesh vertices have grown since the cases were recorded (by the
    measures of a measured line and its wall). A summary leaves out what they have
    beyond the layouts above, and its `bytes` counts them in those layouts. Nor does it
    have the rows of a line in the air that are there for a join only, not drawn.
- `textures`: `[width, height]` each.
