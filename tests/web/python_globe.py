"""The Python side of tests/web/check_python.mjs.

    python python_globe.py picture <scene> <file.png> <folder>    Qt's globe draws the scene
    python python_globe.py serve <folder> [bare]                  mapglobe.Globe

serve prints the globe's address, and then runs each line it is given (JSON: a piece of
Python, with `globe`, `heard` and `show(scene)`), answering with the value of its last line as
JSON."""

import json
import math
import os
import struct
import sys
import zlib

import numpy as np

HERE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.environ.get("MAPGLOBE_PYTHON_PATH",
                                  os.path.join(HERE, "build", "msvc", "python")))
import mapglobe  # noqa: E402

TIME = 1781000000


def png(path, pixels):
    """An RGB or RGBA array as a PNG file."""
    height, width, channels = pixels.shape
    rows = b"".join(b"\0" + row.tobytes() for row in pixels)

    def chunk(name, body):
        return (struct.pack(">I", len(body)) + name + body
                + struct.pack(">I", zlib.crc32(name + body)))
    header = struct.pack(">IIBBBBB", width, height, 8, 6 if channels == 4 else 2, 0, 0, 0)
    with open(path, "wb") as file:
        file.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
                   + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def make_files(folder):
    """A picture, an icon, and a glTF model whose buffer and image are files beside it."""
    y, x = np.mgrid[0:64, 0:64]
    squares = ((x // 8 + y // 8) % 2).astype(np.uint8)
    png(os.path.join(folder, "picture.png"),
        np.dstack([200 * squares + 30, 90 + 0 * squares, 220 - 180 * squares]).astype(np.uint8))
    round_ = np.hypot(x - 31.5, y - 31.5) < 30
    png(os.path.join(folder, "icon.png"),
        np.dstack([0 * x + 20, 0 * x + 120, 0 * x + 60, 255 * round_]).astype(np.uint8))
    s = 1000.0  # a pyramid
    corners = [(-s, 0, -s), (s, 0, -s), (s, 0, s), (-s, 0, s), (0, 2 * s, 0)]
    faces = [(0, 1, 4), (1, 2, 4), (2, 3, 4), (3, 0, 4), (0, 2, 1), (0, 3, 2)]
    # Each face from both sides
    points = [corners[k] for f in faces for k in f + f[::-1]]
    uvs = [uv for _ in faces for uv in ((0, 1), (1, 1), (0.5, 0), (0.5, 0), (1, 1), (0, 1))]
    body = struct.pack("<%df" % (3 * len(points)), *[v for p in points for v in p])
    size = len(body)
    body += struct.pack("<%df" % (2 * len(uvs)), *[float(v) for uv in uvs for v in uv])
    with open(os.path.join(folder, "the buffer.bin"), "wb") as file:
        file.write(body)
    model = {
        "asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0}],
        "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "TEXCOORD_0": 1},
                                    "material": 0}]}],
        "materials": [{"pbrMetallicRoughness": {"baseColorTexture": {"index": 0},
                                                "metallicFactor": 0}}],
        "textures": [{"source": 0}], "images": [{"uri": "picture.png"}],
        "buffers": [{"uri": "the%20buffer.bin", "byteLength": len(body)}],
        "bufferViews": [{"buffer": 0, "byteLength": size},
                        {"buffer": 0, "byteOffset": size, "byteLength": len(body) - size}],
        "accessors": [{"bufferView": 0, "componentType": 5126, "count": len(points), "type": "VEC3",
                       "min": [-s, 0, -s], "max": [s, 2 * s, s]},
                      {"bufferView": 1, "componentType": 5126, "count": len(uvs), "type": "VEC2"}]}
    with open(os.path.join(folder, "model.gltf"), "w", encoding="utf-8") as file:
        json.dump(model, file)


def objects(globe, folder):
    """Most kinds of object, some of them changed after they were added."""
    file = lambda name: os.path.join(folder, name)  # noqa: E731
    ring = mapglobe.circle(10.0, 60.0, 6000.0)
    globe.add_object(mapglobe.ShapeItem([ring], closed=True, colour="#c03050", width=3.0,
                                        fill_colour="#60c03050"), "ring")
    globe.add_object(mapglobe.ImageItem(file("picture.png"), box=(9.72, 59.96, 9.84, 60.02),
                                        opacity=0.8), "picture")
    rows, cols = np.mgrid[0:40, 0:40]
    levels = np.clip(np.hypot(rows - 20, cols - 20) / 28.0, 0.0, 1.0)
    levels[0:8, 0:8] = np.nan
    globe.add_object(mapglobe.GridItem(mapglobe.LonLatFrame(10.2, 60.05, 0.004, -0.002),
                                       np.zeros((40, 40)),
                                       ["#d02020", "#ffa000", "#ffff00", "#00a000", "#0040ff"]),
                     "grid")
    globe.set_grid_values("grid", levels)
    globe.add_object(mapglobe.PointSetItem([(9.95, 60.03), (10.05, 60.03), (10.0, 60.06)],
                                           size=14.0, symbol="square"), "points")
    globe.add_object(mapglobe.PointSetItem([(9.9, 59.95, 2000.0)], icon=file("icon.png"),
                                           drop_lines=True), "icon")
    globe.add_object(mapglobe.SphereItem(0.0, 0.0, 0.0, radius=1500.0), "ball")
    globe.set_object_pose("ball", 10.08, 59.97, 4000.0)
    globe.add_object(mapglobe.ModelItem(file("model.gltf"), 9.95, 59.98, 1500.0), "model")
    globe.set_object_poses(["model"], [9.96], [59.985], [1800.0], headings=[30.0])
    globe.set_segments("links", [(9.9, 59.95, 2000.0)], [(10.08, 59.97, 4000.0)], ["#ffffff"], 2.0)
    lons = np.linspace(9.7, 10.4, 50)
    globe.add_lines("wave", lons, 60.09 + 0.01 * np.sin(40 * lons), colour="#202080", width=3.0)
    globe.add_points("dots", lons[::5], np.full(10, 59.92), colour="#208020", size=8.0)
    globe.add_object(mapglobe.ShapeItem([ring], colour="#000000"), "gone")
    globe.remove_object_id("gone")
    globe.add_object(mapglobe.ShapeItem([mapglobe.circle(10.0, 60.0, 9000.0)], colour="#000000"),
                     "hidden")
    globe.set_object_visible("hidden", False)
    globe.set_handles([("a", 10.15, 59.98, "square"), ("b", 10.18, 60.0, "square")])
    globe.set_selected_handle("a")
    globe.fly_to(10.02, 60.0, 32000.0, heading=15.0, tilt=45.0, duration=0.0)


def night(globe, _folder):
    """The look: light, stars, the graticule, the coastlines, from far away."""
    globe.set_time(TIME + 40000)
    globe.set_lighting(True)
    globe.set_night_brightness(0.5)
    globe.set_stars(True, 2.0)
    globe.set_graticule(True)
    globe.set_coastlines(True, "#ffff00", 1.5)
    globe.fly_to(40.0, 20.0, 12e6, heading=20.0, duration=0.0)


MERCATOR = {"projection": "EPSG:3857", "top_left": [-20037508.342789244, 20037508.342789244],
            "resolution_z0": 156543.03392804097, "matrix_size_z0": [1, 1], "tile_size": 256,
            "min_zoom": 0, "max_zoom": 2}
POLAR = {"projection": "EPSG:3413", "top_left": [-4194304.0, 4194304.0], "resolution_z0": 32768.0,
         "matrix_size_z0": [1, 1], "tile_size": 256}


def tile(path, colour, zoom):
    """A tile of one colour, lighter by its zoom, in a darker frame."""
    pixels = np.zeros((256, 256, 3), np.uint8)
    pixels[:, :] = np.minimum(np.array(colour) + 25 * zoom, 255)
    pixels[8:-8, 8:-8] = np.minimum(pixels[8:-8, 8:-8].astype(int) + 30, 255)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    png(path, pixels)


def make_maps(folder, address=""):
    """A folder of tiles: "red" whole, "part" its western half (the address has the rest), and
    "ice", at the north pole."""
    there = os.path.join(folder, "maps")
    for z in range(3):
        for y in range(1 << z):
            for x in range(1 << z):
                place = "%d/%d/%d.png" % (z, y, x)
                tile(os.path.join(there, "red", place), (180, 30, 30), z)
                if z == 0 or x < 1 << (z - 1):
                    tile(os.path.join(there, "part", place), (30, 30, 180), z)
    tile(os.path.join(there, "ice", "0/0/0.png"), (200, 220, 225), 0)
    entries = {"red": dict(MERCATOR, title="The red map", attribution="Red & Co"),
               "part": dict(MERCATOR, title="Half a map with a title that is much too long for it"),
               "ice": dict(POLAR, title="Ice")}
    if address:
        entries["part"]["url_template"] = address + "/{z}/{x}/{y}.png"
    with open(os.path.join(there, "basemaps.json"), "w", encoding="utf-8") as file:
        json.dump(entries, file)
    return there


def maps(globe, folder):
    """Tiles from this computer."""
    globe.load_basemaps(make_maps(folder))
    globe.set_attribution_overlay(False)  # its font is the platform's
    globe.set_layers(["natural_earth", "red", "part", "ice"])
    globe.set_layer_opacity("part", 0.7)
    globe.fly_to(10.0, 60.0, 9e6, duration=0.0)


SCENES = {"objects": objects, "night": night, "maps": maps}


def picture(scene, path, folder):
    os.environ["QT_QPA_PLATFORM"] = "offscreen"
    from PySide6.QtGui import QGuiApplication
    from mapglobe.qt import OffscreenGlobe
    app = QGuiApplication([])
    globe = OffscreenGlobe(1000, 700)
    make_files(folder)
    SCENES[scene](globe, folder)
    assert globe.settle(), "Qt's globe did not settle"
    rgba, _ = globe.render(False)
    png(path, rgba[:, :, :3])
    globe.shutdown()
    del globe, app


CELL = b"""<!doctype html><body style="margin: 20px"><div id="cell"></div><p>below</p>
<script type="module">
import widget from "/widget.js";
const listening = new Set();
let sending = Promise.resolve(); // one after the other
window.model = {
  get: (name) => ({width: 0, height: 400})[name],
  on: (name, f) => { if (name === "msg:custom") { listening.add(f); } },
  off: (_, f) => listening.delete(f),
  send: (message, _, buffers = []) => {
    const head = new TextEncoder().encode(JSON.stringify(message));
    const body = new Blob([new Uint32Array([head.length]), head, ...buffers]);
    sending = sending.then(() => fetch("/said", {method: "POST", body}));
  },
};
(async () => {
  for (;;) {
    const answer = await (await fetch("/next")).arrayBuffer();
    if (answer.byteLength > 0) {
      const size = new DataView(answer).getUint32(0, true);
      const message = JSON.parse(new TextDecoder().decode(new Uint8Array(answer, 4, size)));
      const body = new DataView(answer, 4 + size);
      [...listening].forEach((f) => f(message, body.byteLength ? [body] : []));
    }
  }
})();
window.end = await widget.render({model, el: document.getElementById("cell")});
</script>"""


class Notebook:
    """A notebook on another computer, without Jupyter: url is a page with a cell that shows
    the globe over a channel which loses messages. lost: how many of 100 are, to the page and
    from it. While a cell runs (with notebook.busy:) Python hears nothing."""

    def __init__(self, globe, lost=(0, 0), seed=1):
        import queue
        import random
        import threading
        from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
        from mapglobe._channel import Channel
        self.lost = lost
        self.sent = 0
        self.missed = [0, 0]
        self.busy = threading.Lock()
        to_page, to_python = queue.Queue(), queue.Queue()
        chance = random.Random(seed)
        script = globe._files()["notebook_cell.js"]
        globe._begin()

        def is_lost(way):
            gone = chance.random() * 100 < self.lost[way]
            self.missed[way] += gone
            return gone

        def send(content, buffers):
            self.sent += 1
            if not is_lost(0):
                head = json.dumps(content).encode()
                to_page.put(struct.pack("<I", len(head)) + head + b"".join(buffers or []))
        self.channel = Channel(globe, globe._files(), send)
        globe._channels.append(self.channel)

        def hear():
            while True:
                said = to_python.get()
                with self.busy:
                    self.channel.hear(*said)
        threading.Thread(target=hear, daemon=True).start()

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *_):
                pass

            def give(self, body, kind="text/html"):
                self.send_response(200)
                self.send_header("Content-Type", kind)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_GET(self):
                if self.path == "/widget.js":
                    with open(script, "rb") as file:
                        self.give(file.read(), "text/javascript")
                elif self.path == "/next":
                    try:
                        body = to_page.get(timeout=1.0)
                    except queue.Empty:
                        body = b""
                    self.give(body, "application/octet-stream")
                else:
                    self.give(CELL)

            def do_POST(self):
                body = self.rfile.read(int(self.headers["Content-Length"]))
                end = 4 + int.from_bytes(body[:4], "little")
                if not is_lost(1):
                    to_python.put((json.loads(body[4:end]), [body[end:]] if body[end:] else []))
                self.give(b"")

        class Server(ThreadingHTTPServer):
            daemon_threads = True

            def handle_error(self, *_):
                pass  # the page went away

        server = Server(("127.0.0.1", 0), Handler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        self.url = "http://127.0.0.1:%d/" % server.server_address[1]


def serve(folder, bare=""):
    make_files(folder)
    globe = mapglobe.Globe(controls=not bare)
    heard = []
    for name in ("objectClicked", "emptyClicked", "doubleClicked", "objectHovered",
                 "contextMenuRequested", "pointClicked", "handleDragged", "handleReleased",
                 "rulerChanged", "rulerEnabledChanged"):
        getattr(globe, name).connect(lambda *said, name=name: heard.append([name, *said]))
    names = {"globe": globe, "heard": heard, "np": np, "math": math, "mapglobe": mapglobe,
             "folder": folder, "make_maps": make_maps, "tile": tile,
             "png": png, "Notebook": Notebook,
             "show": lambda scene: SCENES[scene](globe, folder)}
    print(json.dumps(globe.url), flush=True)
    for line in sys.stdin:
        *before, last = json.loads(line).split("\n")
        try:
            exec("\n".join(before), names)
            answer = {"value": eval(last, names)}
        except Exception as e:
            answer = {"error": "%s: %s" % (type(e).__name__, e)}
        print(json.dumps(answer), flush=True)
    globe.close()


if __name__ == "__main__":
    if sys.argv[1] == "picture":
        picture(*sys.argv[2:])
    else:
        serve(*sys.argv[2:])
