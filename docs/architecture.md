# How the code fits together

For somebody who wants to read, change or build on MapGlobe's code. To use the globe, see the
[guide](guide.md) and [Python](python.md); to build and test it, and for what each folder
holds, [building and testing](building.md). The comment at the top of each header says what
that part does and why it is so. This file says how the parts work together.

## The parts

```
 your program        C++ with Qt          Python with Qt      Python, notebooks     a web page
                          |                     |                     |                 |
 shells              GlobeWidget           mapglobe.qt          mapglobe.Globe          |
                     OffscreenGlobe        (_qt)                (_core)  ~~~calls~~~> the page
                          |                     |                     |                 |
 platforms           mapglobe::qt  <------------+                     |           mapglobe::web
                     QRhi, Qt's network                               |           fetch, 2D canvas
                          |                                           |                 |
                          |                                           |           mapglobe::gles
                          |                                           |           WebGL 2
                          v                                           v                 v
 core                mapglobe::core: no Qt, no GPU, no window
                     GlobeView > GlobeScene > camera, surface, objects, heights
```

Dependencies go downwards only. The core compiles alone, and is the same code everywhere: on
the desktop, in a browser, and in Python, where the globe that a browser draws has a core at
both ends.

- **`GlobeScene`** (`globe_scene.hpp`) is the globe: it owns the camera and its input, the
  surface, the sets that draw the objects, the light and the heights, and makes each frame.
- **`GlobeView`** (`globe_view.hpp`) is the scene with the calls an application uses: tile
  sets by name, objects by id, `fly_to`, the status text. Each platform's view derives from
  it, so code written for the core's `GlobeView` works with all of them.
- **A shell** turns a toolkit's events into calls on the view, and what the view reports
  (`GlobeViewListener`) into signals. It makes no decisions about the globe.

## The two seams

The core reaches the outside through two classes in `globe_device.hpp`. Only numbers, texts,
flat arrays and bytes cross them.

**`RenderDevice`** makes buffers and textures, known by integer handles, while the core makes a
`Frame`. The platform then has the device draw that frame, with a fixed list of pipelines
(`PIPELINE_...`). A device knows nothing of longitudes, tiles or objects. There are three: on Qt's QRhi (`globe_rhi`), on OpenGL ES 3.0 and WebGL 2
(`globe_gles`), and `RecordingDevice`, which only writes down what it is told, for the tests.
The first two use the same shaders, in `shaders`.

**`Host`** reads and downloads files, decodes images, draws labels and symbols, tells the time
and asks for redraws. Nothing in it blocks. Answers come later, on the Host's own thread and
between frames, through `HostListener`, which `GlobeScene` implements, or through a callback.

| Host | Threads | Used by |
|---|---|---|
| `QtHost` | the GUI thread, and workers for reading, decoding and writing | the Qt globes |
| `WebHost` | the page's only | the globe in a web page |
| `FileHost` | none: work waits until the program calls `pump()`; no downloads | the height layer in scripts, and tests |

A Host only reports what happened. What to ask for, where to look next and when to try again
is decided in the core, so all platforms behave alike.

## A frame

Nothing is drawn while nothing changes. A call or an answer that changes the picture asks the
Host for a redraw. The platform then calls `GlobeScene::render(device)`, which returns a
`Frame`, plain data, and the device draws it. `render` works in this order:

1. **The camera.** Move it on: a flight, inertia, the object it follows. Keep it above the
   ground.
2. **What is in view.** Choose each object set's level of detail and leave out what is outside
   the view or behind the Earth. The near and far planes, and from them the depth slices, come
   from what is left.
3. **The surface.** Choose the tiles, ask the height store for their heights, upload some of
   the images that have arrived, make the draws, and ask the Host for what is missing.
4. **The draws, in a fixed order.** Sky, stars, the surface with the images and grids on the
   ground, fills and lines on the ground, opaque meshes and models, lines in the air, images
   and grids in the air, translucent meshes and models, volumes, points and labels, overlays.
5. **The passes.** The screen's pass is last. Before it come those it or the application needs:
   the sun's shadow map (left out while nothing in it has changed), the depth of the opaque
   things (for volumes and the range image), and the range image.

If something is unfinished, such as a flight or images waiting to be uploaded, `render` asks
for another frame itself.

## Positions and depth

- **Positions** are float64 metres from the Earth's centre (ECEF, WGS84) on the CPU. A float32
  is too coarse for that on the GPU, so each is split into a high and a low part, and the
  shaders subtract the eye's from both before adding them. Anything new that is placed on the
  globe must do the same, or it trembles when seen close.
- **Depth.** One depth buffer cannot hold both a house nearby and the horizon. When far / near
  is too large, the frame is drawn as several slices, the farthest first, each with its own
  projection (`globe_depth.hpp`). The slices overlap a little, and each fragment shader keeps
  only its own slice's part.

## The surface and its tiles

The surface (`globe_tiles`) is a quadtree of tiles in longitude and latitude, two at the top. A
tile is split while its imagery or its shape would look too coarse on the screen. This tree is
separate from the imagery's: a layer in Web Mercator or in a polar projection has tiles of its
own, and each surface tile draws those that cover it, the bottom layer first. Where a tile's
image has not come, a coarser one stands in.

An image is looked for in the layer's packages, its cache, its folder, and then at its URL. A
download goes into the cache. The core's `globe_tile_store` has the rules for the store files
([tile-store.md](tile-store.md)), and the Host does the reading and writing. A web page has no
store files, only the browser's own cache. For `mapglobe.Globe`, Python finds the tiles on the
computer (`_tiles.py`) and hands them to the page.

There are limits on requests at a time, uploads per frame, and textures and meshes kept: the
constants at the top of `globe_tiles.hpp`.

On Qt, all globes of a program share one loader (`QtLoader`). A tile that several want is
fetched and decoded once, and each cache file has one writer.

## Heights and terrain

Two parts, easily mistaken for each other:

- **The height layer** (`globe_heights`) answers "how high is the ground here, at this
  detail?". It knows nothing of a view, and works without a globe: in Python it is
  `mapglobe.heights`. Its heights are the true ones.
- **The height store** (`globe_terrain`) is the view's. It asks the layer for the tiles on the
  screen, and everything in the view that touches the ground asks the store: the camera's
  limit, picking, heights above the ground. Vertical exaggeration is added here, so its
  heights are those drawn.

What lies on the ground is cut along the triangles of the terrain drawn (`globe_drape`). That
is why a line follows the ground exactly, and why it is cut again when a tile's mesh changes.

## Objects

An application gives the globe an **item** (`globe_objects.hpp`): plain data, such as a shape,
a label or a model. The scene turns it into **parts**, and gives them to the **sets** that draw
lines, points, meshes, images, models and volumes. One item may become several parts: a prism
is a mesh and its outline.

Line, point and mesh parts are grouped in **chunks** by cells of 10 degrees (`globe_chunks`). A
chunk is one draw, and is left out as a whole when it is not in view. That is what makes many
objects affordable.

Something that moves should not be added again each time. Poses, transforms and ranges
(`set_object_pose`, `set_object_transform`, `set_object_range`) change an object without
building it again.

The core draws no text. It asks the Host for each label and symbol as an image, and packs the
images into shared textures (`globe_atlas`).

**Picking** (`globe_picking`) is done on the CPU, from what the last frame drew: points and
labels first, then lines, then meshes, images and models. Nothing is read back from the GPU.

## The globe that Python steers

`mapglobe.Globe` has no window. A browser draws, and Python steers it:

```
 Python                                                    the browser
 Globe > RemoteGlobe  --- calls, as bytes ------------->   apply() > web::GlobeView > WebGL 2
                      <-- clicks, camera, pictures -----   globe_page.js
```

`RemoteGlobe` (`globe_remote.hpp`) is a `GlobeView` that never draws. Each call is made on it
first, so a wrong one fails at once in Python, with the same message as anywhere else. Then the
call is sent. As `RemoteGlobe` knows all that has been set, it can also send the whole globe
again to a page that is opened late or loaded anew (`state()`).

The bytes have no version number. The page and the Python module must be built from the same
source.

They travel in one of two ways, and `Globe.show()` chooses:

- **`_server.py`**: a small web server that answers only this computer, at an address with a
  secret in it. For a window, and for a notebook on the same computer.
- **`_channel.py`** and `notebook_cell.js`: the notebook's own connection, for a notebook whose
  Python is elsewhere, as in Google Colab. It may lose messages, so they are numbered and sent
  again.

`mapglobe.qt` has none of this. There the C++ globe is in the Python process, and draws in the
widget.

## Where to make a change

| To add | Change |
|---|---|
| a call on the globe | `GlobeView`. For Python also `view_calls.hpp` and `_calls.py`, and for the globe in a browser the list `Calls` and, when it sets something that lasts, `state()` (`globe_remote`) |
| a kind of object | the item and its place in `Item` (`globe_objects.hpp`), its parts, its fields in `globe_wire.hpp`, and its Python class (`objects.cpp`) |
| a pipeline or a shader | `globe_device.hpp`, `shaders`, and both devices, `globe_rhi` and `globe_gles` |
| a projection or a kind of tile address | `globe_tiles` |
| another platform | a `Host`, a `RenderDevice` unless one of the two fits, and a view derived from `GlobeView` ([guide.md](guide.md), *Another platform's view*) |

## Rules the code relies on

- The core includes nothing of Qt, a graphics API or a browser.
- In C++, a globe's calls, its frames and its Host's answers are all on one thread. Work done
  elsewhere comes back through `Host::post` or `Host::work`. The height layer is the exception:
  it can be asked from any thread.
- An answer from the Host never arrives in the middle of a frame.
- A device must not free a destroyed buffer or texture while an upload to it may still be
  waiting.
- A mistake in a call is refused at once, with `std::invalid_argument` (`ValueError` in
  Python). A file or tile that cannot be had never stops the globe.
- The flat look, the one without lighting, stays the same to the pixel.

## Being right

As a frame is plain data, most of the globe is tested without a GPU: the tests call `render`
with a `RecordingDevice` and look at the draws. The shared cases in `tests/cases` hold the
geometry, the camera, the gestures and whole scenes against stored numbers. The flat look is
compared with stored pictures. The web globe's pictures are compared with the Qt globe's, and
those of the globe steered from Python too, so the two devices cannot drift apart unseen.
[building.md](building.md) says how to run them all.
