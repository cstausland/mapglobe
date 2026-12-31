"""The globe's page over a notebook's channel (mapglobe._channel), without a browser or a
notebook: which messages go out, and what becomes of those that are lost. The page's side is
checked by tests/web/check_python.mjs.

Run: py -3.14 -m unittest discover -s tests/python (as test_package.py)"""

import gc
import gzip
import json
import os
import sys
import tempfile
import threading
import time
import types
import unittest
import weakref
from unittest import mock

HERE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.environ.get("MAPGLOBE_PYTHON_PATH",
                                  os.path.join(HERE, "build", "msvc", "python")))
import mapglobe  # noqa: E402
from mapglobe import _channel  # noqa: E402

VIEW = {"camera": {"lon": 20.0, "lat": 30.0, "height": 5e6, "heading": 0.0, "tilt": 0.0,
                   "roll": 0.0},
        "followed": "", "width": 800, "height": 600, "camera_calls": 0, "busy": False,
        "loading": False, "status": "here", "error": ""}


class ChannelTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.files = {}
        for name, body in (("page.js", b"// a script " * 100), ("large.png", os.urandom(600_000))):
            self.files[name] = os.path.join(folder.name, name)
            with open(self.files[name], "wb") as file:
                file.write(body)
        self.came = []  # (time, content, body), all that was sent
        self.changed = threading.Condition()
        self.globe = mapglobe.Globe()
        self.globe._begin()
        self.addCleanup(lambda: self.globe and self.globe.close())
        self.channel = _channel.Channel(self.globe, self.files, self.send)

    def send(self, content, buffers):
        with self.changed:
            self.came.append((time.monotonic(), content, bytes(buffers[0]) if buffers else b""))
            self.changed.notify_all()

    def say(self, method, number=0, path="", view="a", **more):
        self.channel.hear(dict({"view": view, "method": method, "id": number, "path": path}, **more))

    def wait(self, right, limit=5.0):
        """Waits until right(what came) and gives that."""
        with self.changed:
            self.assertTrue(self.changed.wait_for(lambda: right(self.came), limit),
                            [c for _, c, _ in self.came])
            return right(self.came)

    def answer(self, number, view="a"):
        """The answer to a request, when it is whole: (status, headers, body)."""
        def whole(came):
            parts = {c["k"]: (c, b) for _, c, b in came
                     if c.get("id") == number and c["view"] == view}
            ends = [k for k, (c, _) in parts.items() if c["kind"] == "end"]
            return ends and len(parts) == ends[0] + 1 and parts
        parts = self.wait(whole)
        head = parts[0][0]
        body = b"".join(parts[k][1] for k in sorted(parts))
        return head["status"], head["headers"], gzip.decompress(body) if head["packed"] else body

    def got(self, last, missing=(), count=1, view="a"):
        self.say("GOT", view=view, last=last, missing=list(missing), count=count)

    def numbers(self, view="a"):
        return [c["n"] for _, c, _ in self.came if c["view"] == view and "n" in c]

    def test_files(self):
        self.say("GET", 1, "page.js")
        status, headers, body = self.answer(1)
        self.assertEqual((status, headers), (200, {"Content-Type": "text/javascript"}))
        self.assertEqual(body, b"// a script " * 100)
        self.say("GET", 2, "large.png")
        with open(self.files["large.png"], "rb") as file:
            self.assertEqual(self.answer(2)[2], file.read())
        self.assertLessEqual(max(len(b) for *_, b in self.came), _channel.PART)
        for number, path in ((3, "nothing"), (4, "../page.js"), (5, "tiles/1/0/0/0.png")):
            self.say("GET", number, path)
            self.assertEqual(self.answer(number)[0], 404, path)
        self.say("GET", 6, "there")
        self.assertEqual(self.answer(6)[0], 200)

    def test_a_request_made_twice_is_answered_once(self):
        self.say("GET", 1, "page.js")
        self.answer(1)
        count = len(self.came)
        self.got(self.numbers()[-1])
        self.say("GET", 1, "page.js")
        time.sleep(0.2)
        self.assertEqual(len(self.came), count)

    def test_what_is_missing_is_sent_again(self):
        self.say("GET", 1, "large.png")
        self.answer(1)
        sent = {c["n"]: b for _, c, b in self.came}
        self.assertEqual(sorted(sent), [1, 2, 3, 4, 5])
        self.came.clear()
        self.got(5, [3])
        self.wait(lambda came: came)
        time.sleep(1.0)  # longer than small messages wait
        self.assertEqual([(c["n"], b == sent[3]) for _, c, b in self.came], [(3, True)])
        self.assertEqual(self.came[0][1]["got"], 1)
        self.got(5, count=2)
        self.assertEqual(len(self.channel._views["a"].out), 0)
        self.assertEqual(self.channel._views["a"].out_bytes, 0)

    def test_small_messages_come_again_while_nothing_is_heard(self):
        # As while a cell runs
        self.say("GET", 1, "there")
        came = self.wait(lambda came: len(came) >= 4 and came)
        first = {}
        for at, content, _ in came:
            first.setdefault(content["n"], []).append(at)
        self.assertEqual(sorted(first), [1, 2])
        for times in first.values():
            self.assertAlmostEqual(times[1] - times[0], _channel.AGAIN_S[0], delta=0.3)

    def test_a_silent_page_is_told_the_last_number(self):
        with mock.patch.object(_channel, "NOTE_S", 0.3), \
                mock.patch.object(_channel, "AGAIN_LARGE_S", ()), \
                mock.patch.object(_channel, "AGAIN_S", ()):
            self.say("GET", 1, "there")
            self.assertEqual(self.wait(lambda came: [c for _, c, _ in came if "note" in c])[0],
                             {"view": "a", "note": 2})
            self.got(2)
            time.sleep(0.4)
            count = len(self.came)
            time.sleep(0.5)
            self.assertEqual(len(self.came), count)  # all is well

    def test_a_page_whose_messages_are_no_longer_kept_begins_again(self):
        with mock.patch.object(_channel, "KEPT_BYTES", 300_000):
            self.say("GET", 1, "calls")
            self.wait(lambda came: came)
            self.assertEqual(self.globe.page_count(), 1)
            self.say("GET", 2, "large.png")
            self.answer(2)
            self.assertLessEqual(self.channel._views["a"].out_bytes, 300_000)
            self.got(self.channel._views["a"].last, [2])
        self.wait(lambda came: [c for _, c, _ in came if c.get("again")])
        self.assertEqual(self.globe.page_count(), 0)
        self.came.clear()
        self.say("GET", 3, "there")  # it did not hear it
        self.wait(lambda came: [c for _, c, _ in came if c == {"view": "a", "again": True}])

    def test_no_more_than_the_notebook_passes_on(self):
        self.channel._window_bytes = 700_000
        with mock.patch.object(_channel, "WINDOW_S", 0.5):
            for number in range(1, 4):
                self.say("GET", number, "large.png")
            for number in range(1, 4):
                self.answer(number)
        for start, *_ in self.came:
            size = sum(len(b) for at, _, b in self.came if start <= at < start + 0.45)
            self.assertLessEqual(size, 700_000)

    def test_what_is_urgent_overtakes(self):
        self.channel._window_bytes = 300_000
        with mock.patch.object(_channel, "WINDOW_S", 0.5):
            self.say("GET", 1, "large.png")
            self.say("GET", 2, "there")
            self.answer(1)
        order = [(c["id"], c["kind"]) for _, c, _ in self.came]
        self.assertLess(order.index((2, "end")), order.index((1, "end")))

    def test_an_answer_that_is_no_longer_wanted(self):
        self.channel._window_bytes = 300_000
        with mock.patch.object(_channel, "WINDOW_S", 0.5):
            self.say("GET", 1, "large.png")
            self.say("STOP", 1)
            self.say("GET", 2, "large.png")
            self.answer(2)
        self.assertLess(sum(c["id"] == 1 for _, c, _ in self.came), 5)
        self.assertEqual(sorted(set(self.numbers())), list(range(1, max(self.numbers()) + 1)))

    def test_calls_and_reports(self):
        clicked = []
        self.globe.objectClicked.connect(clicked.append)
        self.say("GET", 1, "calls")
        head = self.wait(lambda came: came)[0][1]
        self.assertEqual((head["status"], head["headers"]),
                         (200, {"X-Globe-Page": "1", "X-Globe-Controls": "1"}))
        self.globe.set_stars(True)
        page = self.globe._pages[1]

        def applied(came):
            parts = {c["k"]: b for _, c, b in came if c.get("kind") == "part"}
            body = b"".join(parts[k] for k in sorted(parts))
            size = 0
            while body:
                piece = int.from_bytes(body[:4], "little")
                size, body = size + piece, body[4 + piece:]
            return size == page.sent() and size
        report = {"events": [["object_clicked", "x"]], "applied": self.wait(applied), "view": VIEW}
        self.say("POST", 2, "events/1", body=json.dumps(report))
        self.assertEqual(self.answer(2)[0], 204)
        self.say("POST", 2, "events/1", body=json.dumps(report))  # the same once more
        self.assertTrue(self.globe.settle(1000))
        self.say("POST", 3, "events/1", body="{}")
        self.assertEqual(self.answer(3)[0], 400)
        self.say("POST", 4, "events/2", body=json.dumps(report))  # another page's
        self.assertEqual(self.answer(4)[0], 400)
        time.sleep(0.1)
        self.assertEqual(clicked, ["x"])
        self.say("GONE")
        self.assertEqual(self.globe.page_count(), 0)

    def test_pages_that_fell_silent(self):
        for view in ("a", "b"):
            self.say("GET", 1, "calls", view=view)
        self.wait(lambda came: {c["view"] for _, c, _ in came} == {"a", "b"})
        self.assertEqual(self.globe.page_count(), 2)
        now = time.monotonic()
        for later in range(5, 60, 5):  # only b speaks
            with mock.patch.object(_channel.time, "monotonic", lambda: now + later):  # noqa: B023
                self.got(0, view="b")
        self.assertEqual(self.globe.page_count(), 1)
        self.assertEqual(list(self.channel._views), ["b"])

    def test_the_end(self):
        self.say("GET", 1, "calls")
        self.wait(lambda came: came)
        self.globe.close()
        self.answer(1)
        self.say("GET", 2, "there")
        self.assertEqual(self.answer(2)[0], 404)
        self.say("GET", 3, "calls")
        self.assertEqual(self.answer(3)[0], 404)

    def test_the_channel_does_not_keep_the_globe(self):
        self.say("GET", 1, "calls")
        self.wait(lambda came: came)
        globe = weakref.ref(self.globe)
        self.globe = None
        end = time.monotonic() + 5.0  # its stream's thread looks once a second
        while globe() is not None and time.monotonic() < end:
            gc.collect()
            time.sleep(0.05)
        self.assertIsNone(globe())
        self.answer(1)

    def test_a_picture_that_the_page_draws(self):
        png = b"\x89PNG" + os.urandom(500_000)
        self.globe._channels.append(self.channel)
        self.globe.add_object(mapglobe.LabelItem(10.0, 60.0, "the label"), "label")

        def page():
            self.say("GET", 1, "calls")
            number = self.wait(lambda came: [c["picture"] for _, c, _ in came if "picture" in c],
                               10.0)[0]
            path = "pictures/" + number
            self.say("GET", 2, path)
            status, headers, calls = self.answer(2)
            seen.append((status, json.loads(headers["X-Globe-Picture"]), b"the label" in calls))
            for part in (1, 0, 0, 2):  # in any order, and one twice
                self.channel.hear({"view": "a", "method": "POST", "id": 3 + part, "path": path,
                                   "part": part, "parts": 3, "whole": True},
                                  [memoryview(png)[part * 200_000:(part + 1) * 200_000]])
        seen = []
        thread = threading.Thread(target=page)
        thread.start()
        with mock.patch("mapglobe._window.app_browser", lambda shown: None), \
                mock.patch.dict(sys.modules, {"mapglobe._cell": types.SimpleNamespace(
                    hear=lambda seconds: False)}):
            picture = self.globe.picture(300, 200)
        thread.join()
        self.assertEqual((picture.png, picture.width, picture.height), (png, 300, 200))
        self.assertEqual(seen, [(200, {"width": 300, "height": 200, "time": 30000}, True)])
        self.assertEqual(self.channel.pictures, {})
        self.assertIsNone(self.globe._server)  # nobody could reach it
        self.say("GET", 9, "pictures/another")
        self.assertEqual(self.answer(9)[0], 404)

    def test_a_running_cell_hears_the_globe(self):
        """Of the messages that wait, the globes' are taken and the others go on, in order."""
        from mapglobe import _globe  # noqa: F401
        waiting, passed, heard = [], [], []

        class Again(Exception):
            pass

        class Socket:
            def poll(self, ms, flag):
                return bool(waiting)

            def recv_multipart(self, flag, copy):
                if not waiting:
                    raise Again
                return waiting.pop(0)

        class Part:
            def __init__(self, value):
                self.bytes = json.dumps(value).encode()

        def message(kind, content):
            return ["who", "|", b"signature", Part({"msg_type": kind}), Part({}), Part({}),
                    Part(content)]

        def said(to, what, method="custom"):
            return message("comm_msg", {"comm_id": to, "data": {"method": method, "content": what}})
        session = types.SimpleNamespace(
            feed_identities=lambda m, copy: (m[:1], m[2:]), unpack=json.loads,
            deserialize=lambda parts, content, copy: {"content": json.loads(parts[4].bytes),
                                                      "buffers": ["a buffer"]})
        stream = types.SimpleNamespace(socket=Socket(), _recv_callback=passed.append,
                                       _run_callback=lambda called, *more: called(*more))
        new = types.SimpleNamespace(session=session, shell_stream=None,
                                    shell_channel_thread=types.SimpleNamespace(
                                        manager=types.SimpleNamespace(
                                            get_shell_channel_to_subshell_pair=lambda _:
                                            types.SimpleNamespace(to_stream=stream))))
        old = types.SimpleNamespace(session=session, shell_stream=stream)
        shell = types.SimpleNamespace(kernel=None)
        modules = {"IPython": types.SimpleNamespace(get_ipython=lambda: shell),
                   "zmq": types.SimpleNamespace(POLLIN=1, NOBLOCK=1, Again=Again),
                   "anywidget": types.SimpleNamespace(AnyWidget=object)}
        with mock.patch.dict(sys.modules, modules):
            sys.modules.pop("mapglobe._cell", None)
            from mapglobe import _cell
            sys.modules.pop("mapglobe._cell", None)
            channel = types.SimpleNamespace(hear=lambda *what: heard.append(what))
            _cell._channels = {"ours": channel}
            self.assertFalse(_cell.hear(0.0))  # not in a notebook
            for shell.kernel in (old, new):
                run = message("execute_request", {"code": "1"})
                other, state = said("another's", 2), said("ours", {}, "update")
                waiting[:] = [run, said("ours", 1), other, state, said("ours", 3)]
                self.assertTrue(_cell.hear(0.0))
                self.assertEqual(passed, [run, other, state])
                self.assertEqual(heard, [(1, ["a buffer"]), (3, ["a buffer"])])
                passed.clear()
                heard.clear()
            thread = threading.Thread(target=lambda: heard.append(_cell.hear(0.0)))
            thread.start()  # the cell's own thread alone may read them
            thread.join()
            self.assertEqual(heard, [False])
            shell.kernel = types.SimpleNamespace(session=session)  # another kind of kernel
            self.assertFalse(_cell.hear(0.0))

    def test_the_widget(self):
        """With a stand-in for anywidget."""
        import traitlets  # noqa: F401

        class AnyWidget(traitlets.HasTraits):
            model_id = "a widget"

            def on_msg(self, called):
                self.called = called

            def send(self, content, buffers=None):
                self.sent = content
        page = tempfile.TemporaryDirectory()
        self.addCleanup(page.cleanup)
        for name in ("index.html", "notebook_cell.js"):
            with open(os.path.join(page.name, name), "w", encoding="utf-8") as file:
                file.write("// " + name)
        modules = {"anywidget": types.SimpleNamespace(AnyWidget=AnyWidget)}
        with mock.patch.dict(sys.modules, modules), \
                mock.patch.dict(os.environ, {"MAPGLOBE_WEB_DIR": page.name}):
            sys.modules.pop("mapglobe._cell", None)
            from mapglobe._cell import cell_of
            widget = cell_of(self.globe, None, 400)
            sys.modules.pop("mapglobe._cell", None)
        self.assertIn("Reload this page", repr(widget))
        self.assertEqual((widget._esm, widget.width, widget.height), ("// notebook_cell.js", 0, 400))
        widget.called(widget, {"view": "a", "method": "GET", "id": 1, "path": "there"}, [])
        end = time.monotonic() + 5.0
        while not hasattr(widget, "sent") and time.monotonic() < end:
            time.sleep(0.01)
        self.assertEqual(widget.sent["view"], "a")


try:
    import traitlets  # noqa: F401
except ImportError:
    del ChannelTest.test_the_widget, ChannelTest.test_a_running_cell_hears_the_globe

if __name__ == "__main__":
    unittest.main()
