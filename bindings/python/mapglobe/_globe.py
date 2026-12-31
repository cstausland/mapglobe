"""Globe: the standard globe, drawn by a web browser and steered from Python, without Qt."""

import json
import math
import os
import queue
import secrets
import sys
import threading
import time
import traceback
import urllib.parse
import warnings
import weakref

from mapglobe import _core, _window
from mapglobe._calls import GlobeCalls
from mapglobe._window import (HiddenBrowser, in_notebook, is_elsewhere, is_interactive,
                              notebook_html, open_window)

_FOLDER = os.path.dirname(os.path.abspath(__file__))
_DATA = os.path.join(_FOLDER, "data")


class Signal:
    """Something that happens, and who is called when it does: globe.objectClicked.connect(f)."""

    def __init__(self):
        self._called = []

    def connect(self, function):
        """Call function each time. Returns it, so that this can be a decorator."""
        self._called = self._called + [function]
        return function

    def disconnect(self, function=None):
        """No longer call function, or anyone. ValueError for one that is not connected."""
        if function is None:
            self._called = []
            return
        called = list(self._called)
        called.remove(function)
        self._called = called

    def emit(self, *said):
        for function in self._called:
            try:
                function(*said)
            except Exception:  # one that fails does not stop the others, or the globe
                traceback.print_exc()


class Picture:
    """A picture of a globe (Globe.picture): png, the bytes of a PNG file, and its width and
    height. A notebook shows it."""

    def __init__(self, png, width, height):
        self.png = png
        self.width = width
        self.height = height

    def save(self, path):
        """Write it to a PNG file."""
        if os.path.splitext(os.fspath(path))[1].lower() != ".png":
            raise ValueError("pictures are saved as PNG files, .png: %s" % path)
        with open(path, "wb") as file:
            file.write(self.png)

    def _repr_png_(self):
        return self.png

    def __repr__(self):
        return "<a picture of a globe, %d x %d>" % (self.width, self.height)


class _Wanted:
    """A picture that a page out of sight is to draw. calls: what brings its globe to this
    state."""

    def __init__(self, calls, width, height, time_ms):
        self.calls = calls
        self.width = width
        self.height = height
        self.time_ms = time_ms
        self.body = b""
        self.asked = False  # whether a page has begun with it
        self.parts = {}  # of the body, when it comes in parts
        self.whole = False
        self.came = threading.Event()

    def about(self):
        return json.dumps({"width": self.width, "height": self.height, "time": self.time_ms})

    def take(self, body, whole):
        self.body = body
        self.whole = whole
        self.came.set()


def _page_folder():
    """The folder of the page's program."""
    folder = os.environ.get("MAPGLOBE_WEB_DIR") or os.path.join(_FOLDER, "page")
    if not os.path.isfile(os.path.join(folder, "index.html")):
        raise RuntimeError("the page's program is not in %s: this mapglobe was built without it"
                           % folder)
    return folder


def _data_text(name):
    with open(os.path.join(_DATA, name), encoding="utf-8") as file:
        return file.read()


def _number(value):
    return math.nan if value is None else float(value)


def _is_file(path):
    """Whether an item's path is a file here, and not an address."""
    return bool(path) and "://" not in path and not path.startswith("data:")


def _files_of_model(path, body):
    """The other files a glTF model has: its buffers and its images."""
    if body[:4] == b"glTF":
        body = body[20:20 + int.from_bytes(body[12:16], "little")]
    try:
        model = json.loads(body)
        uris = [part.get("uri") for kind in ("buffers", "images") for part in model.get(kind, [])]
    except (ValueError, AttributeError, TypeError):
        return []  # not a model: the globe says so
    folder = path[:max(path.rfind("/"), path.rfind("\\")) + 1]
    return [folder + urllib.parse.unquote(uri) for uri in uris if uri and _is_file(uri)]


def _run_events(events):
    while True:
        job = events.get()
        if job is None:
            return
        signal, said = job
        signal.emit(*said)
        del job, signal, said


class Globe(GlobeCalls):
    """A 3D globe that a web browser draws, in a window of its own or in a notebook's cell:

        globe = mapglobe.Globe()
        globe.add_object(mapglobe.LabelItem(10.75, 59.91, "Oslo"), "oslo")
        globe.objectClicked.connect(print)
        globe.show()

    Everything can be called before the page is open, and a page that is loaded again shows
    the globe as it was. The calls and the signals are those of mapglobe.qt's GlobeWidget,
    except for heights in files on this computer. The signals tell what the user does; what
    is connected is called from a thread of the globe's own, one call at a time.

    controls: a small panel on the globe, with buttons to zoom, turn north up and fill the
    screen, a choice of the maps there are (load_basemaps), and switches for the lighting,
    the terrain, the stars and the coastlines."""

    def __init__(self, controls=True):
        self._controls = bool(controls)
        self._coastline_look = ("#c0304050", 1.0)  # set_coastlines()'s colour and width
        self.globe = _core.RemoteGlobe(_data_text("basemaps.json"), _data_text("heights.json"))
        self.attribution_overlay = False
        self._attribution_asked = False
        self._tile_keys = {}  # what a tile set's files are -> their number
        self._tiles = {}  # number -> LocalTiles, which the server hands out
        self.viewChanged = Signal()  # ()
        self.statusChanged = Signal()  # (text)
        self.doubleClicked = Signal()  # (object_id, lon, lat, modifiers: MOD_SHIFT ...)
        self.contextMenuRequested = Signal()  # (object_id, lon, lat, (x, y) in the page)
        self.objectHovered = Signal()  # (object_id)
        self.objectClicked = Signal()  # (object_id)
        self.emptyClicked = Signal()  # (lon, lat)
        self.pointHovered = Signal()  # (object_id, index)
        self.pointClicked = Signal()  # (object_id, index, lon, lat)
        self.handleDragged = Signal()  # (handle_id, lon, lat)
        self.handleReleased = Signal()  # (handle_id, lon, lat)
        self.handleClicked = Signal()  # (handle_id)
        self.handleDragRefused = Signal()  # (handle_id)
        self.rulerChanged = Signal()  # ()
        self.rulerEnabledChanged = Signal()  # (on)
        self._changed = threading.Condition()
        self._pages = {}  # number -> its GlobePage
        self._reports = {}  # number -> its last report
        self._last_page = 0
        self._sent_files = {}  # path -> (time, size) when it was sent
        self._server = None
        self._channels = []  # of the notebook cells that show it without an address
        self._events = None
        self._closed = False

    # ------------------------------------------------------------- the page

    def show(self, width=None, height=None, window=None, block=None, remote=None):
        """Show the globe: in a notebook in the cell, which can be dragged taller, and
        elsewhere in a window of its own (Chrome's, Edge's, Brave's or Chromium's, or else a
        tab of the user's browser). It can be shown in several places.

        width, height: in pixels; None: 1000 x 700, and in a notebook as wide as the cell and
        500 high. window: True for a window from a notebook too.

        remote: whether a notebook's Python runs on another computer than the browser that
        shows it. The globe then comes over the notebook's own connection, which needs
        anywidget (pip install "mapglobe[notebook]"). None: so in Google Colab, on a
        JupyterHub, in GitHub's Codespaces and where Python was started over SSH.

        block: wait until the window is closed. None: when a script runs, which would end
        otherwise, and the globe with it; not in a notebook or where someone types.
        False for a script that goes on itself (wait() waits later). RuntimeError when no
        browser shows the globe within a minute."""
        if remote and (window or not in_notebook()):
            raise RuntimeError("only a notebook can show a globe from another computer")
        if in_notebook() and not window:
            from IPython.display import display
            if remote or (remote is None and is_elsewhere()):
                display(self._cell(width, height or 500))
                return
            display({"text/html": notebook_html(self.url, width, height or 500),
                     "text/plain": repr(self)}, raw=True)
            return
        self.url  # the server
        before = self._last_page
        open_window(self._server.ticket(), width or 1000, height or 700)
        if block or (block is None and not is_interactive()):
            self._wait(before)

    def _repr_html_(self):
        """A globe that is a notebook cell's value is shown."""
        if not in_notebook() or is_elsewhere():
            return None
        return notebook_html(self.url, None, 500)

    def _repr_mimebundle_(self, include=None, exclude=None):
        """The same where Python runs on another computer than the browser."""
        if not in_notebook() or not is_elsewhere():
            return {}
        return self._cell(None, 500)._repr_mimebundle_()

    def _cell(self, width, height):
        """A widget with the globe, for a notebook on another computer."""
        try:
            from mapglobe._cell import cell_of
        except ImportError as e:
            raise RuntimeError(
                "a notebook whose Python runs on another computer than the browser needs "
                "anywidget to show the globe: pip install \"mapglobe[notebook]\", then reload "
                "the notebook's page. If they are on the same computer: show(remote=False)"
            ) from e
        return cell_of(self, width, height)

    def _pause(self, seconds):
        """Wait so long for news from the pages, or a little less."""
        if self._channels:
            from mapglobe._kernel import hear
            if hear(seconds):
                return
        with self._changed:
            self._changed.wait(seconds)

    def wait(self):
        """Wait until no page shows the globe any longer: its windows are closed. RuntimeError
        when none has come within a minute. Not from what a signal calls."""
        self._wait(0)

    def _wait(self, before):
        """wait(), for the pages after this number."""
        start = seen = time.monotonic()
        while not self._closed:
            self._pause(0.1)  # short waits: Ctrl+C is heard between them
            with self._changed:
                count, came = len(self._pages), self._last_page > before
            now = time.monotonic()
            if count:
                seen = now
            elif came and now - seen > 1.5:  # longer than a page takes to load again
                return
            elif not came and now - start > 60.0:
                raise RuntimeError("no browser has shown the globe: open its url in one")

    @property
    def url(self):
        """The address of the globe's page, on this computer only. Whoever has it can see
        and turn the globe."""
        with self._changed:
            if self._closed:
                raise RuntimeError("the globe is closed")
            if self._server is None:
                self._start()
            return self._server.url

    @staticmethod
    def _files():
        """Address -> path for the files a page asks for."""
        from mapglobe._server import files_under
        files = files_under(_page_folder())
        files.update(files_under(_DATA, "data/"))
        return files

    def _begin(self):
        """Be ready for what the pages say."""
        with self._changed:
            if self._closed:
                raise RuntimeError("the globe is closed")
            if self._events is None:
                self._events = queue.SimpleQueue()
                threading.Thread(target=_run_events, args=(self._events,),
                                 name="mapglobe signals", daemon=True).start()

    def _start(self):
        from mapglobe._server import GlobeServer
        files = self._files()
        # The server's threads do not keep the globe alive
        me = weakref.ref(self)

        def open_page():
            globe = me()
            if globe is None:
                raise ConnectionError("the globe is gone")
            return globe._open_page()

        def page_gone(number):
            globe = me()
            if globe is not None:
                globe._page_gone(number)

        def take_report(number, report):
            globe = me()
            if globe is not None:
                globe._take_report(number, report)

        self._begin()
        self._server = GlobeServer(files, self._controls, self._tiles,
                                   open_page, page_gone, take_report)

    def picture(self, width=1000, height=700, timeout_ms=30000):
        """The globe as it is now, from where the user or the program has turned it, as a
        Picture, width x height pixels: a notebook shows it, and save() writes it to a file.

        A browser without a window draws it (Chrome, Edge, Brave or Chromium), so the globe
        need not be shown, and the panel is not in it. Where Python has none, as in Google
        Colab, the notebook's page that shows the globe (show()) draws it, out of sight;
        RuntimeError without either. After
        timeout_ms it is taken as it is, with a warning that tiles were still on their way."""
        width, height = int(width), int(height)
        if not (1 <= width <= 8192 and 1 <= height <= 8192):
            raise ValueError("a picture is 1 to 8192 pixels wide and high")
        here = _window.app_browser(shown=False) is not None or not self._channels
        if here:
            self.url  # the server
        page = self.globe.open_page()  # for its first message: the whole state
        calls = page.take(0.0)
        page.close()
        wanted = _Wanted(calls, width, height, timeout_ms)
        if here:
            self._draw_here(wanted)
        else:
            self._draw_in_notebook(wanted)
        if not wanted.body.startswith(b"\x89PNG"):
            raise RuntimeError("the picture " + wanted.body.decode("utf-8", "replace"))
        if not wanted.whole:
            warnings.warn("the picture was taken before all its tiles were there", stacklevel=2)
        return Picture(wanted.body, width, height)

    def _draw_here(self, wanted):
        server, number = self._server, secrets.token_urlsafe(16)
        server.pictures[number] = wanted
        try:
            with HiddenBrowser(server.ticket("?picture=" + number), wanted.width,
                               wanted.height) as browser:
                end = time.monotonic() + wanted.time_ms / 1000.0 + 60.0  # to start, and to draw
                while not wanted.came.wait(0.1):  # short waits: Ctrl+C is heard between them
                    if self._closed:
                        raise RuntimeError("the globe is closed")
                    if browser.has_ended() or time.monotonic() > end:
                        raise RuntimeError("the hidden browser drew no picture")
        finally:
            server.pictures.pop(number, None)

    def _draw_in_notebook(self, wanted):
        number, times = secrets.token_urlsafe(16), 0
        start = asked = time.monotonic()
        for channel in self._channels:
            channel.pictures[number] = wanted
        try:
            while not wanted.came.is_set():
                now = time.monotonic()
                if self._closed:
                    raise RuntimeError("the globe is closed")
                if not wanted.asked and now - start > 30.0:
                    raise RuntimeError(
                        "a picture needs Chrome, Edge, Brave or Chromium where Python runs, or "
                        "a notebook's cell that shows the globe, and none answered: show() it "
                        "in a cell of its own first")
                if now - start > wanted.time_ms / 1000.0 + 90.0:
                    raise RuntimeError("the notebook's page drew no picture")
                if not wanted.asked and now >= asked:
                    if any([c.ask_for_picture(number, times) for c in self._channels]):
                        asked, times = now + 2.0, times + 1
                self._pause(0.05)
        finally:
            for channel in self._channels:
                channel.pictures.pop(number, None)

    def save_image(self, path, width=1000, height=700):
        """Write picture() to a PNG file."""
        if os.path.splitext(os.fspath(path))[1].lower() != ".png":
            raise ValueError("pictures are saved as PNG files, .png: %s" % path)
        self.picture(width, height).save(path)

    def page_count(self):
        """How many pages show the globe now."""
        with self._changed:
            return len(self._pages)

    def settle(self, timeout_ms=30000):
        """Wait until a page shows the globe with every call so far, and nothing is on its
        way there (tiles, images, heights, a flight of the camera), or timeout_ms has passed.
        True when a page does. Not from what a signal calls."""
        def settled():
            return any(report["applied"] >= self._pages[number].sent()
                       and not report["view"]["busy"]
                       for number, report in self._reports.items())
        end = time.monotonic() + timeout_ms / 1000.0
        while True:
            with self._changed:
                if not self._channels:
                    return self._changed.wait_for(settled, timeout_ms / 1000.0)
                if settled():
                    return True
            left = end - time.monotonic()
            if left <= 0.0:
                return False
            self._pause(min(left, 0.05))

    def close(self):
        """End the pages' connections and the server. The globe cannot be shown again."""
        self._end(wait=True)

    def _end(self, wait):
        with self._changed:
            self._closed = True
            server, self._server = self._server, None
            pages = list(self._pages.values())
        if server is not None:
            server.close(wait)  # first: a page that is let go looks whether it is still there
        if self._events is not None:
            self._events.put(None)
        for page in pages:
            page.close()
        while self._tiles:
            self._tiles.popitem()[1].close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    def __del__(self):
        if ((getattr(self, "_events", None) is not None or getattr(self, "_tiles", None))
                and not sys.is_finalizing()):
            self._end(wait=False)

    def _open_page(self):
        with self._changed:
            if self._closed:
                raise ConnectionError("the globe is closed")
            self._last_page += 1
            page = self._pages[self._last_page] = self.globe.open_page()
            return self._last_page, page

    def _page_gone(self, number):
        with self._changed:
            page = self._pages.pop(number, None)
            if page is not None:
                page.close()
            self._reports.pop(number, None)
            self._changed.notify_all()

    def _take_report(self, number, report):
        """What a page says: the user's doings, and where its globe is."""
        view = report["view"]
        jobs = []
        with self._changed:
            if number not in self._pages:
                return
            before = self._reports.get(number)
            self.globe.page_view({k: v for k, v in view["camera"].items() if v is not None},
                                 view["followed"], view["width"], view["height"],
                                 view["camera_calls"])
            for name, *said in report["events"]:
                jobs += self._event(name, said)
            if before is None or before["view"]["camera"] != view["camera"]:
                jobs.append((self.viewChanged, ()))
            if before is None or before["view"]["status"] != view["status"]:
                jobs.append((self.statusChanged, (view["status"],)))
            self._reports.pop(number, None)
            self._reports[number] = {"applied": int(report["applied"]), "view": view}
            self._changed.notify_all()
            for job in jobs:
                self._events.put(job)

    def _event(self, name, said):
        """[(signal, arguments)] for one of the page's events (web/page/main.cpp)."""
        if name in ("lighting", "terrain", "stars", "coastlines"):  # the panel's switches
            getattr(self, "set_" + name)(bool(said[0]))
            return []
        if name == "map":
            if said[0] in self.available_tile_sets():
                self.set_basemap(said[0])
            return []
        if name == "polar":
            if said[1] and said[0] not in self.layer_names():
                self.set_layers(self.layer_names() + [said[0]])
            self.set_layer_visible(said[0], bool(said[1]))
            return []
        if name in ("ruler_changed", "ruler_enabled_changed"):
            on, step, *points = said
            self.globe.page_ruler(on, step, [float(p or 0.0) for p in points])
            if name == "ruler_changed":
                return [(self.rulerChanged, ())]
            return [(self.rulerEnabledChanged, (on,))]
        if name == "empty_clicked":
            return [(self.emptyClicked, (_number(said[0]), _number(said[1])))]
        if name == "double_clicked":
            object_id, lon, lat, modifiers = said
            return [(self.doubleClicked, (object_id, _number(lon), _number(lat), modifiers))]
        if name == "context_menu_requested":
            object_id, lon, lat, x, y = said
            return [(self.contextMenuRequested, (object_id, _number(lon), _number(lat), (x, y)))]
        if name in ("handle_dragged", "handle_released"):
            handle_id, lon, lat = said
            self.globe.page_handle(handle_id, lon, lat)
            signal = self.handleDragged if name == "handle_dragged" else self.handleReleased
            return [(signal, (handle_id, lon, lat))]
        signal = {"object_hovered": self.objectHovered, "object_clicked": self.objectClicked,
                  "point_hovered": self.pointHovered, "point_clicked": self.pointClicked,
                  "handle_clicked": self.handleClicked,
                  "handle_drag_refused": self.handleDragRefused}[name]
        return [(signal, tuple(said))]

    # ------------------------------------------------------------- what the page says

    def _view(self):
        """The last report of the page that spoke last, or {}."""
        with self._changed:
            return next(reversed(self._reports.values()))["view"] if self._reports else {}

    def status_text(self):
        """What the page says of the globe: where it looks, what is loading. "" without one."""
        return self._view().get("status", "")

    def error(self):
        """What the page could not have (coastlines, stars, the geoid's grid), or ""."""
        return self._view().get("error", "")

    def is_loading(self):
        """Whether the page is still fetching tiles."""
        return bool(self._view().get("loading", False))

    def is_busy(self):
        """Whether anything is on its way in the page, or a frame waits to be drawn."""
        return bool(self._view().get("busy", False))

    def graphics_info(self):
        """What draws the globe: backend, device, device_type, max_texture_size; {} while no
        page shows it."""
        view = self._view()
        return {name: view[name] for name in ("backend", "device", "device_type",
                                              "max_texture_size") if name in view}

    # ------------------------------------------------------------- the globe's own calls

    def add_object(self, item, object_id):
        """Add an object, or replace the one with this id. Files it names (a picture, an
        icon, a model) are read here, now; OSError when one cannot be. An address (http,
        https) is fetched by the page, if that site allows it."""
        paths = [path for path in (getattr(item, name, None) for name in ("image", "icon"))
                 if isinstance(path, str) and _is_file(path)]
        for path in paths:
            self._send_file(path)
        model = getattr(item, "model", None)
        if isinstance(model, str) and _is_file(model):
            for path in _files_of_model(model, self._send_file(model)):
                self._send_file(path)
        self.globe.add_object(item, object_id)

    def _send_file(self, path):
        about = os.stat(path)
        with open(path, "rb") as file:
            body = file.read()
        if self._sent_files.get(path) != (about.st_mtime_ns, about.st_size):
            self.globe.set_file(path, body)
            self._sent_files[path] = (about.st_mtime_ns, about.st_size)
        return body

    def set_coastlines(self, on, colour=None, width=None):
        """colour and width: None keeps them ("#c0304050" and 1 at first)."""
        old_colour, old_width = self._coastline_look
        look = (colour or old_colour, old_width if width is None else width)
        self.globe.set_coastlines(on, *look)
        self._coastline_look = look

    def load_basemaps(self, tile_sets):
        """Make tile sets available to set_basemap(), set_layers() and the panel. tile_sets:

        - a folder with a basemaps.json, or with GeoPackages of tiles (.gpkg), or both;
        - one GeoPackage, whose tile set is named after the file;
        - a basemaps.json, or a dict name -> entry as in one.

        Tiles on this computer (an entry's "packages" and its folder, z/y/x, beside the
        basemaps.json) are looked for first. The page fetches the others from the entry's
        address (url_template), of a site that lets pages have them, as most do. ValueError
        for an entry with neither.

        Returns the names of those the globe can show, all over it. They take the place of the
        ones the last call gave; a layer that is shown changes at the next set_layers(). Whose
        maps they are is written on the globe from now on, unless set_attribution_overlay()
        said otherwise."""
        from mapglobe._tiles import tile_sets_of
        entries, files = tile_sets_of(tile_sets)
        given = {}
        for name, entry in entries.items():
            tiles = files.get(name)
            if not tiles and not entry.get("url_template"):
                raise ValueError("the tile set %s has no address (url_template), and no tiles on "
                                 "this computer" % name)
            given[name] = dict(entry, folder="")
            if tiles:
                key = json.dumps([entry, tiles.key()], sort_keys=True)
                number = self._tile_keys.get(key)
                if number is None:
                    number = self._tile_keys[key] = str(len(self._tile_keys) + 1)
                    self._tiles[number] = tiles
                given[name]["folder"] = number
        names = self.globe.load_basemaps(json.dumps(given), "./tiles")
        if not self._attribution_asked:
            GlobeCalls.set_attribution_overlay(self, True)
        return names

    def polar_tile_sets(self):
        """The loaded tile sets in a polar projection. set_layers() puts them over a map, whose
        pole they show."""
        return self.globe.polar_tile_sets()

    def set_attribution_overlay(self, on):
        """Whether the names of those who made the shown maps are written in the corner. Most
        ask for it."""
        self._attribution_asked = True
        super().set_attribution_overlay(on)

    def set_basemap(self, name):
        """Show this tile set as the map, over the bundled one, which is there while its tiles
        are on their way, and under the polar ones that are shown. ValueError for a name that is
        not in available_tile_sets()."""
        if name not in self.available_tile_sets():
            raise ValueError("there is no tile set %s" % name)
        polar = self.polar_tile_sets()
        over = [n for n in self.layer_names() if n in polar]
        under = [] if name == "natural_earth" else ["natural_earth"]
        self.set_layers(under + [name] + over)
        for shown in under + [name]:
            self.set_layer_visible(shown, True)

    def set_overlay(self, name, image, corner="bottom-right", margin=8.0):
        """Show an image in a corner of the view, at its own size in the screen's pixels: a
        NumPy array, height x width x 3 or 4 (RGB or RGBA), uint8, the top row first, or what
        numpy.asarray makes one of (a Pillow image)."""
        import numpy
        pixels = numpy.asarray(image)
        if pixels.dtype != numpy.uint8 or pixels.ndim != 3 or pixels.shape[2] not in (3, 4):
            raise ValueError("an overlay is a height x width x 3 or 4 array of uint8")
        if pixels.shape[2] == 3:
            pixels = numpy.dstack([pixels, numpy.full(pixels.shape[:2], 255, numpy.uint8)])
        height, width = pixels.shape[:2]
        self.globe.set_overlay_rgba(name, width, height, pixels.tobytes(), corner, margin)

    def set_max_pixel_ratio(self, ratio):
        """The most pixels to a CSS pixel, along each side: a dense screen is drawn with
        fewer than it has, which is quicker. 2 at first; 0: as many as the screen has."""
        self.globe.set_max_pixel_ratio(ratio)

    def set_one_finger_for_page(self, on):
        """Leave one finger to the page around the globe, which scrolls."""
        self.globe.set_one_finger_for_page(on)
