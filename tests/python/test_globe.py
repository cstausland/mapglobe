"""mapglobe.Globe without a browser: what it refuses, what its server hands out, and what it
makes of a page's reports. The page itself is checked by tests/web/check_python.mjs.

Run: py -3.14 -m unittest discover -s tests/python (as test_package.py)"""

import gc
import http.client
import json
import math
import os
import struct
import sys
import tempfile
import threading
import time
import types
import unittest
import urllib.parse
import weakref
from unittest import mock

HERE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.environ.get("MAPGLOBE_PYTHON_PATH",
                                  os.path.join(HERE, "build", "msvc", "python")))
import mapglobe  # noqa: E402

VIEW = {"camera": {"lon": 20.0, "lat": 30.0, "height": 5e6, "heading": 0.0, "tilt": 0.0,
                   "roll": 0.0},
        "shown": {"lighting": False, "terrain": False, "stars": False, "coastlines": False},
        "followed": "", "width": 800, "height": 600, "camera_calls": 0, "busy": False,
        "loading": False, "status": "here", "error": "", "backend": "WebGL 2", "device": "a GPU",
        "device_type": "", "max_texture_size": 8192}


class Page:
    """What a page does with the server, without a browser."""

    def __init__(self, globe):
        self.address = urllib.parse.urlsplit(globe.url)
        self.stream = http.client.HTTPConnection(self.address.hostname, self.address.port,
                                                 timeout=10)
        self.stream.request("GET", self.address.path + "calls")
        self.answer = self.stream.getresponse()
        self.number = int(self.answer.headers["X-Globe-Page"])
        self.sent = globe._pages[self.number].sent
        self.applied = 0
        self.read()  # the state

    def read(self):
        """The calls made so far that were not read before: they come in one piece or more."""
        end = time.monotonic() + 10
        out = b""
        while self.applied < self.sent():
            size, = struct.unpack("<I", self.answer.read(4))
            out += self.answer.read(size)
            self.applied += size
            if time.monotonic() > end:
                raise AssertionError("the calls did not come")
        return out

    def ask(self, method, path, body=None, headers=None):
        """(status, headers, body) of a request of its own."""
        connection = http.client.HTTPConnection(self.address.hostname, self.address.port, timeout=10)
        connection.request(method, self.address.path + path, body, headers or {})
        answer = connection.getresponse()
        out = answer.status, dict(answer.headers), answer.read()
        connection.close()
        return out

    def report(self, *events, **view):
        body = {"applied": self.applied, "events": events, "view": dict(VIEW, **view)}
        return self.ask("POST", "events/%d" % self.number, json.dumps(body))[0]

    def close(self):
        self.answer.close()
        self.stream.close()


class GlobeTest(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        with open(self.file("index.html"), "w", encoding="utf-8") as file:
            file.write("a page")
        patch = mock.patch.dict(os.environ, MAPGLOBE_WEB_DIR=self.folder.name)
        patch.start()
        self.addCleanup(patch.stop)
        self.globe = mapglobe.Globe()
        self.addCleanup(self.globe.close)

    def file(self, name, body=None):
        path = os.path.join(self.folder.name, name)
        if body is not None:
            with open(path, "wb") as file:
                file.write(body)
        return path

    def page(self):
        page = Page(self.globe)
        self.addCleanup(page.close)
        return page

    def wait(self, condition):
        end = time.monotonic() + 10
        while not condition():
            self.assertLess(time.monotonic(), end)
            time.sleep(0.01)

    def test_a_call_is_made_at_once(self):
        globe = self.globe
        self.assertEqual(globe.layer_names(), ["natural_earth"])
        globe.add_object(mapglobe.LabelItem(10.0, 60.0, "here"), "label")
        self.assertEqual(globe.object_ids(), ["label"])
        globe.fly_to(10.0, 60.0, 5e6)
        self.assertAlmostEqual(globe.view_state()["lon"], 10.0)
        with self.assertRaises(ValueError):
            globe.set_vertical_exaggeration(0.0)
        with self.assertRaises((KeyError, ValueError, IndexError)):
            globe.set_object_pose("nobody", 0.0, 0.0)

    def test_tiles_need_an_address(self):
        entry = {"title": "Mine", "projection": "EPSG:4326", "top_left": [-180.0, 90.0],
                 "resolution_z0": 0.703125, "matrix_size_z0": [2, 1], "tile_size": 256,
                 "min_zoom": 0, "max_zoom": 5}
        with self.assertRaisesRegex(ValueError, "mine has no address"):
            self.globe.load_basemaps({"mine": dict(entry, folder="mine", extension="png")})
        there = {"mine": dict(entry, url_template="https://example.com/{z}/{x}/{y}.png")}
        self.assertEqual(self.globe.load_basemaps(there), ["mine"])
        path = self.file("basemaps.json", json.dumps(there).encode())
        self.assertEqual(self.globe.load_basemaps(path), ["mine"])
        self.globe.set_layers(["natural_earth", "mine"])
        self.assertEqual(self.globe.layer_names(), ["natural_earth", "mine"])

    def test_the_server(self):
        page = self.page()
        status, headers, body = page.ask("GET", "")
        self.assertEqual((status, body), (200, b"a page"))
        self.assertTrue(headers["Content-Type"].startswith("text/html"))
        self.assertEqual(page.ask("GET", "data/natural_earth/0/0/0.jpg")[2][:2], b"\xff\xd8")
        for name in ("data/bsc5_stars.csv", "data/egm2008-5.png", "data/ne_50m_coastline.bin"):
            self.assertEqual(page.ask("GET", name)[0], 200, name)
        for name in ("data/", "data/../index.html", "nothing", "calls/", "../calls"):
            self.assertEqual(page.ask("GET", name)[0], 404, name)
        for headers in ({"Host": "example.com"}, {"Origin": "http://example.com"},
                        {"Origin": "null"}):
            self.assertEqual(page.ask("GET", "there", headers=headers)[0], 404, headers)
        for body in ("", "{", "[]", '{"events": []}', '{"applied": 0, "view": {}, "events": []}'):
            self.assertEqual(page.ask("POST", "events/%d" % page.number, body)[0], 400, body)
        self.assertEqual(page.ask("POST", "events/x", "null")[0], 400)
        self.assertEqual(page.ask("POST", "elsewhere", "null")[0], 400)

    def test_calls_go_out_to_every_page(self):
        first, second = self.page(), self.page()
        self.assertEqual(self.globe.page_count(), 2)
        self.globe.set_graticule(True)
        self.assertEqual(first.read(), second.read())
        with self.assertRaises(ValueError):
            self.globe.set_field_of_view(-1.0)  # refused: nobody hears of it
        self.globe.set_graticule(False)
        self.assertEqual(len(first.read()), 7)  # the length, the number and a truth value
        # One that says goodbye is no longer counted
        self.assertEqual(second.ask("POST", "events/%d" % second.number, "null")[0], 204)
        self.assertEqual(self.globe.page_count(), 1)

    def test_what_a_page_says(self):
        heard = []
        done = threading.Event()
        self.globe.objectClicked.connect(lambda name: 1 / 0)  # printed, and the rest goes on
        self.globe.objectClicked.connect(lambda name: heard.append(name))
        self.globe.pointClicked.connect(lambda *said: heard.append(said))
        self.globe.handleReleased.connect(lambda *said: heard.append(said))
        self.globe.contextMenuRequested.connect(lambda *said: heard.append(said))
        self.globe.rulerEnabledChanged.connect(lambda on: done.set())
        self.globe.set_handles([("h", 1.0, 2.0, "square")])
        page = self.page()
        self.assertFalse(self.globe.settle(50))
        with mock.patch("sys.stderr"):
            self.assertEqual(page.report(
                ["object_clicked", "a"], ["point_clicked", "p", 3, 1.0, 2.0],
                ["handle_released", "h", 5.0, 6.0],
                ["context_menu_requested", "", None, None, 4, 5],
                ["ruler_enabled_changed", True, 0, 0, 0, 0, 0]), 204)
            self.assertTrue(done.wait(10))
        self.assertEqual(heard[:3], ["a", ("p", 3, 1.0, 2.0), ("h", 5.0, 6.0)])
        self.assertTrue(math.isnan(heard[3][1]) and heard[3][3] == (4, 5))
        self.assertTrue(self.globe.ruler_enabled())
        self.assertAlmostEqual(self.globe.view_state()["lon"], 20.0)
        self.assertEqual(self.globe.status_text(), "here")
        self.assertEqual(self.globe.graphics_info()["device"], "a GPU")
        self.assertTrue(self.globe.settle(1000))
        self.globe.set_graticule(True)  # which the page has not made yet
        self.assertFalse(self.globe.settle(50))
        # Where the camera was before a call that moves it is not believed
        self.globe.fly_to(-70.0, 0.0, 1e6)
        page.report()
        self.assertAlmostEqual(self.globe.view_state()["lon"], -70.0)
        page.report(camera_calls=1)
        self.assertAlmostEqual(self.globe.view_state()["lon"], 20.0)

    def test_the_panel_asks(self):
        self.assertEqual(self.page().answer.headers["X-Globe-Controls"], "1")
        plain = mapglobe.Globe(controls=False)
        self.addCleanup(plain.close)
        without = Page(plain)
        self.addCleanup(without.close)
        self.assertEqual(without.answer.headers["X-Globe-Controls"], "0")

        page, globe = self.page(), self.globe
        globe.set_coastlines(True, "#123456", 2.0)
        globe.set_coastlines(False)
        page.report(["lighting", True], ["terrain", True], ["stars", True], ["coastlines", True])
        self.assertEqual((globe.lighting(), globe.terrain(), globe.stars()), (True, True, True))
        self.assertIn(b"#123456", page.read()[-60:])  # the coastlines as they were
        page.report()  # says nothing of them, and changes nothing
        self.assertTrue(globe.lighting())

    def test_a_window(self):
        opened = []

        def browser(url, width, height):
            opened.append((url, width, height))
            path = urllib.parse.urlsplit(url).path
            for status in (303, 404):  # the address is good once
                connection = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
                connection.request("GET", path)
                answer = connection.getresponse()
                self.assertEqual((status, answer.status), (answer.status, status))
                if status == 303:
                    self.assertEqual(answer.headers["Location"], self.globe.url)
                connection.close()
            page = Page(self.globe)
            threading.Timer(0.3, lambda: page.report() and page.ask(
                "POST", "events/%d" % page.number, "null")).start()
        self.port = urllib.parse.urlsplit(self.globe.url).port
        with mock.patch("mapglobe._globe.open_window", browser):
            for _ in range(2):  # the second does not take the first's end for its own
                start = time.monotonic()
                self.globe.show(800, block=True)
                self.assertGreater(time.monotonic() - start, 1.5)
            self.assertEqual(self.globe.page_count(), 0)
            self.assertEqual(opened[0][1:], (800, 700))
            self.assertNotIn(self.globe.url, opened[0][0])
            with mock.patch("mapglobe._globe.is_interactive", lambda: True):
                start = time.monotonic()
                self.globe.show()
                self.assertLess(time.monotonic() - start, 1.0)
            self.globe.wait()

    def test_in_a_notebook(self):
        self.assertIsNone(self.globe._repr_html_())
        shown = []
        shell = types.SimpleNamespace(kernel=object())
        display = types.ModuleType("IPython.display")
        display.display = lambda data, raw: shown.append(data["text/html"])
        ipython = types.ModuleType("IPython")
        ipython.get_ipython, ipython.display = lambda: shell, display
        with mock.patch.dict(sys.modules, {"IPython": ipython, "IPython.display": display}):
            self.globe.show()
            self.globe.show(400, 300)
            self.assertEqual(shown[0], self.globe._repr_html_())
            shell.kernel = None  # a terminal
            self.assertIsNone(self.globe._repr_html_())
        self.assertIn('src="%s"' % self.globe.url, shown[0])
        self.assertIn("width: 100%; height: 512px", shown[0])
        self.assertIn("width: 400px; height: 312px", shown[1])

    def test_browsers(self):
        from mapglobe import _window
        path = _window.app_browser()
        self.assertTrue(path is None or os.path.isfile(path))
        with mock.patch.object(_window, "app_browser", lambda: None):
            with mock.patch("webbrowser.open", lambda url: False):
                with self.assertRaisesRegex(RuntimeError, "no web browser"):
                    _window.open_window("http://127.0.0.1/", 10, 10)

    def test_files_go_along(self):
        page = self.page()
        icon = self.file("icon.png", b"an icon")
        self.globe.add_object(mapglobe.PointSetItem([(1.0, 2.0)], icon=icon), "icon")
        self.assertIn(b"an icon", page.read())
        self.globe.add_object(mapglobe.PointSetItem([(1.0, 3.0)], icon=icon), "again")
        self.globe.set_graticule(True)
        self.assertNotIn(b"an icon", page.read())
        model = json.dumps({"buffers": [{"uri": "a%20b.bin"}, {"uri": "data:,x"}],
                            "images": [{"uri": "icon.png"}, {"bufferView": 0}]}).encode()
        self.file("a b.bin", b"the buffer")
        self.globe.add_object(mapglobe.ModelItem(self.file("m.gltf", model), 0.0, 0.0), "model")
        self.assertIn(b"the buffer", page.read())
        with self.assertRaises(OSError):
            self.globe.add_object(mapglobe.ImageItem(self.file("none.png"), box=(0, 0, 1, 1)), "x")
        self.assertNotIn("x", self.globe.object_ids())
        # An address is the page's to fetch
        self.globe.add_object(mapglobe.ImageItem("https://example.com/a.png", box=(0, 0, 1, 1)), "y")

    def test_overlays(self):
        import numpy
        page = self.page()
        self.globe.set_overlay("legend", numpy.full((3, 5, 3), 7, numpy.uint8))
        self.assertIn(b"\7\7\7\xff" * 15, page.read())
        for wrong in (numpy.zeros((3, 5)), numpy.zeros((3, 5, 2), numpy.uint8)):
            with self.assertRaises(ValueError):
                self.globe.set_overlay("legend", wrong)

    def test_many_threads(self):
        page = self.page()
        ids = ["%d" % k for k in range(8)]
        for name in ids:
            self.globe.add_object(mapglobe.LabelItem(0.0, 0.0, name), name)

        def work(name):
            for k in range(300):
                self.globe.set_object_pose(name, k * 0.1, 0.0)
        threads = [threading.Thread(target=work, args=(name,)) for name in ids]
        reports = threading.Thread(target=lambda: [page.report() for _ in range(50)])
        for thread in threads + [reports]:
            thread.start()
        for thread in threads + [reports]:
            thread.join()
        messages = page.read()
        # Whole messages, one after the other
        at = 0
        while at < len(messages):
            at += 4 + struct.unpack_from("<I", messages, at)[0]
        self.assertEqual(at, len(messages))

    def test_the_end(self):
        page = self.page()
        self.globe.close()
        self.assertEqual(page.answer.read(4), b"")
        with self.assertRaises(OSError):
            page.ask("GET", "there")
        with self.assertRaises(RuntimeError):
            self.globe.url
        self.globe.close()
        # One that nobody has any longer ends by itself, its server too
        globe = mapglobe.Globe()
        self.assertIn("127.0.0.1", globe.url)
        gone, thread = weakref.ref(globe), globe._server.thread
        del globe
        gc.collect()
        self.assertIsNone(gone())
        self.wait(lambda: not thread.is_alive())

    def test_without_the_page(self):
        os.remove(self.file("index.html"))
        with self.assertRaisesRegex(RuntimeError, "built without it"):
            self.globe.url


if __name__ == "__main__":
    unittest.main()
