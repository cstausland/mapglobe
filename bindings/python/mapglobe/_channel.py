"""A globe's page over a notebook's own channel, for a notebook whose Python runs on another
computer than the browser (_cell.py): what _server.py does at an address, in messages.

Such a channel may lose a message on its way to the page (Colab's does, now and then), and
passes on only so much at a time (Jupyter's server throws away what is above 3 MB in 3 s). So
each message to a page has a number: the page says which it has got and which are missing
(web/page/notebook_cell.js). While a cell runs, Python does not hear the page; messages that
nothing is heard of are therefore also sent again unasked, and the page drops doubles."""

import collections
import gzip
import heapq
import itertools
import json
import os
import threading
import time
import weakref

from mapglobe._server import TILE, TYPES
from mapglobe._tiles import image_type

PART = 256 << 10  # the most bytes in one message
SMALL = 16 << 10
AGAIN_S = (0.6, 2.0, 6.0)  # so long after it was sent, a small message is sent again unasked
AGAIN_LARGE_S = (3.0, 12.0)
NOTE_S = 20.0  # so often a page that has not said what it got is told the last number
WINDOW_S = 3.3
WINDOW_BYTES = 2_300_000
KEPT_BYTES = 32 << 20  # of what a page has not said it got
SILENT_S = 30.0  # a page that says nothing for so long, while others are heard, is gone
IDLE_S = 5.0


class _Message:
    __slots__ = ("view", "content", "body", "rank", "sent", "number", "tries", "waits")

    def __init__(self, view, content, body, rank, sent):
        self.view = view
        self.content = content
        self.body = body
        self.rank = rank  # 0: what is urgent
        self.sent = sent  # an Event for when it has gone out, or None
        self.number = 0
        self.tries = 0
        self.waits = True  # in the queue

    def size(self):
        return 500 + (len(self.body) if self.body is not None else 0)


class _View:
    """A page that shows the globe."""

    def __init__(self, name):
        self.name = name
        self.asked = set()  # the requests heard: the page may repeat one
        self.stopped = set()  # those it no longer wants an answer to
        self.last = 0  # the last message's number
        self.out = collections.OrderedDict()  # number -> _Message that it may not have got
        self.out_bytes = 0
        self.forgotten = 0  # up to this number, some that were in out are no longer kept
        self.got = 0  # how many times it has said what it got
        self.noted = False  # whether a note is planned
        self.heard = time.monotonic()
        self.page_number = 0


class Channel:
    """The pages of one globe on one channel. send(content, buffers) sends a message to all of
    them, from any thread; hear(content) takes one of theirs. It does not keep the globe."""

    def __init__(self, globe, files, send, window_bytes=WINDOW_BYTES):
        self._globe = weakref.ref(globe)
        self._files = files
        self._send = send
        self._window_bytes = window_bytes
        self._window = collections.deque()  # (time, bytes) of what was sent lately
        self._packed = {}
        self._views = {}
        self._dropped = set()  # names of views that are to begin again when they speak
        self._wake = threading.Condition()
        self._queue = []  # (rank, count, _Message)
        self._timers = []  # (time, count, _Message, or _View for a note)
        self._count = itertools.count()
        self._thread = None  # while there is something to send
        self.pictures = {}  # id -> what is asked for (_globe.py's _Wanted)
        self._heard = 0.0
        self._hearing_since = 0.0

    # ------------------------------------------------------------- what the pages say

    def hear(self, said, buffers=()):
        name, method = said["view"], said["method"]
        with self._wake:
            view = self._views.get(name)
            if method == "GONE":
                self._drop(name, for_good=True)
                return
            if view is None:
                if name in self._dropped:
                    self._tell_again(name)
                if name in self._dropped or method == "GOT":
                    return
                view = self._views[name] = _View(name)
            self._note_heard(view)
            if method == "GOT":
                self._got(view, said["last"], said["missing"], said["count"])
                return
            number = said["id"]
            if method == "STOP":
                view.stopped.add(number)
                return
            if number in view.asked:
                return
            view.asked.add(number)
        path = said["path"]
        if method == "POST":
            if path.startswith("pictures/"):
                self._answer(view, number, self._take_picture(path, said, buffers))
            else:
                self._answer(view, number, self._take(view, path, said["body"]))
        elif path == "calls":
            self._open(view, number)
        elif path == "there":
            globe = self._globe()
            self._answer(view, number, 404 if globe is None or globe._closed else 200)
        elif path.startswith("tiles/"):
            self._send_tile(view, number, path)
        elif path.startswith("pictures/"):
            self._send_wanted(view, number, path)
        elif path in self._files:
            self._send_file(view, number, path)
        else:
            self._answer(view, number, 404)

    def _note_heard(self, view):
        """Of the views that are silent though Python hears: their pages are gone."""
        now = time.monotonic()
        if now - self._heard > NOTE_S + 5.0:  # a cell may have run
            self._hearing_since = now
        self._heard = view.heard = now
        for other in list(self._views.values()):
            if other.out and now - max(other.heard, self._hearing_since) > SILENT_S:
                self._drop(other.name)

    def _got(self, view, last, missing, count):
        view.got = max(view.got, count)
        missing = set(missing)
        for number in [n for n in view.out if n <= last and n not in missing]:
            view.out_bytes -= view.out.pop(number).size()
        for number in sorted(missing):
            message = view.out.get(number)
            if message is not None:
                if not message.waits:
                    self._put(message)
            elif number <= view.forgotten:
                self._drop(view.name)
                self._tell_again(view.name)
                return

    def _drop(self, name, for_good=False):
        view = self._views.pop(name, None)
        if view is None:
            return
        if not for_good:
            self._dropped.add(name)
        view.out.clear()
        globe = self._globe()
        if globe is not None and view.page_number:
            globe._page_gone(view.page_number)

    def _tell_again(self, name):
        """The page is to begin again, as a new view."""
        self._put(_Message(None, {"view": name, "again": True}, None, 0, None))

    def _take(self, view, path, body):
        """What a page reports."""
        globe = self._globe()
        try:
            if globe is None or path != "events/%d" % view.page_number:
                raise ValueError(path)
            globe._take_report(view.page_number, json.loads(body))
        except (ValueError, KeyError, TypeError, IndexError):
            return 400
        return 204

    # ------------------------------------------------------------- pictures

    def ask_for_picture(self, number, times):
        """Ask a page for a picture (self.pictures), the one heard last first and another the
        next time. A page may be asked more than once. False when there is none."""
        with self._wake:
            views = sorted((v for v in self._views.values() if v.page_number),
                           key=lambda v: -v.heard)
            if views:
                view = views[times % len(views)]
                self._put(_Message(None, {"view": view.name, "picture": number}, None, 0, None))
            return bool(views)

    def _send_wanted(self, view, number, path):
        wanted = self.pictures.get(path[len("pictures/"):])
        if wanted is None:
            self._answer(view, number, 404)
            return
        wanted.asked = True
        self._answer(view, number, 200, wanted.calls, "application/octet-stream",
                     more={"X-Globe-Picture": wanted.about()})

    def _take_picture(self, path, said, buffers):
        """A part of a picture."""
        wanted = self.pictures.get(path[len("pictures/"):])
        if wanted is None:
            return 404
        if not buffers:
            return 400
        wanted.parts[said["part"]] = bytes(buffers[0])
        if len(wanted.parts) == said["parts"]:
            wanted.take(b"".join(wanted.parts[k] for k in sorted(wanted.parts)), said["whole"])
        return 204

    # ------------------------------------------------------------- the answers

    def _head(self, view, number, status, headers=None, packed=False):
        """An answer begins. The page puts its messages in order by k."""
        self.put(view, {"id": number, "k": 0, "kind": "head", "status": status,
                        "headers": headers or {}, "packed": packed})

    def _answer(self, view, number, status, body=b"", content_type="text/plain", packed=False,
                more=None):
        self._head(view, number, status, {"Content-Type": content_type, **(more or {})}, packed)
        rank = 0 if len(body) <= SMALL else 1
        k = 0
        for at in range(0, len(body), PART):
            k += 1
            self.put(view, {"id": number, "k": k, "kind": "part"},
                     memoryview(body)[at:at + PART], rank)
        self.put(view, {"id": number, "k": k + 1, "kind": "end"}, None, rank)

    def _send_file(self, view, number, path):
        packed = not path.endswith((".png", ".jpg"))
        body = self._packed.get(path)
        if body is None:
            with open(self._files[path], "rb") as file:
                body = file.read()
            if packed:
                body = self._packed[path] = gzip.compress(body, 6)
        self._answer(view, number, 200, body,
                     TYPES.get(os.path.splitext(path)[1], "application/octet-stream"), packed)

    def _send_tile(self, view, number, path):
        found = TILE.fullmatch(path)
        globe = self._globe()
        tiles = globe._tiles.get(found[1]) if found and globe is not None else None
        if tiles is None:
            self._answer(view, number, 404)
            return
        body = tiles.read(int(found[2]), int(found[4]), int(found[3]))
        if body:
            self._answer(view, number, 200, body, image_type(body))
        else:
            self._answer(view, number, 204)

    def _open(self, view, number):
        """The globe's calls, in an answer that goes on."""
        globe = self._globe()
        try:
            if globe is None:
                raise ConnectionError("the globe is gone")
            view.page_number, page = globe._open_page()
        except ConnectionError:
            self._answer(view, number, 404)
            return
        self._head(view, number, 200, {"X-Globe-Page": str(view.page_number),
                                       "X-Globe-Controls": "1" if globe._controls else "0"})
        threading.Thread(target=self._stream, args=(view, number, page), name="mapglobe calls",
                         daemon=True).start()

    def _stream(self, view, number, page):
        k = 0
        while True:
            calls = page.take(1.0)
            if calls is None:
                break
            if not calls:
                continue
            body = len(calls).to_bytes(4, "little") + calls
            sent = threading.Event()
            for at in range(0, len(body), PART):
                k += 1
                self.put(view, {"id": number, "k": k, "kind": "part"},
                         memoryview(body)[at:at + PART], 0, sent if at + PART >= len(body) else None)
            sent.wait()  # what is called meanwhile goes in one piece
        self.put(view, {"id": number, "k": k + 1, "kind": "end"})
        page.close()
        globe = self._globe()
        if globe is not None:
            globe._page_gone(view.page_number)

    # ------------------------------------------------------------- sending

    def put(self, view, content, body=None, rank=0, sent=None):
        with self._wake:
            self._put(_Message(view, content, body, rank, sent))

    def _put(self, message):
        message.waits = True
        heapq.heappush(self._queue, (message.rank, next(self._count), message))
        self._wake.notify()
        if self._thread is None:
            self._thread = threading.Thread(target=self._run, name="mapglobe channel",
                                            daemon=True)
            self._thread.start()

    def _run(self):
        while True:
            with self._wake:
                message = self._next()
                if message is None:
                    return
                content = self._prepared(message)
            if content is not None:
                try:
                    self._send(content, None if message.body is None else [message.body])
                except Exception:  # the notebook has gone; if not, the page asks for it
                    pass
            if message.sent is not None:
                message.sent.set()
            del message, content

    def _next(self):
        """The next message to send, when it is time for it. None: there has been none for a
        while, and the thread ends."""
        while True:
            now = time.monotonic()
            while self._timers and self._timers[0][0] <= now:
                self._due(heapq.heappop(self._timers)[2], now)
            if self._queue:
                wait = self._pace(self._queue[0][2].size(), now)
                if wait <= 0.0:
                    message = heapq.heappop(self._queue)[2]
                    message.waits = False
                    return message
            elif self._timers:
                wait = self._timers[0][0] - now
            else:
                if not self._wake.wait(IDLE_S) and not self._queue and not self._timers:
                    self._thread = None
                    return None
                continue
            self._wake.wait(wait)

    def _pace(self, size, now):
        """How long this many bytes have to wait."""
        while self._window and self._window[0][0] <= now - WINDOW_S:
            self._window.popleft()
        if not self._window or sum(s for _, s in self._window) + size <= self._window_bytes:
            return 0.0
        return self._window[0][0] + WINDOW_S - now

    def _due(self, what, now):
        if isinstance(what, _View):
            what.noted = False
            if what.out and self._views.get(what.name) is what:
                self._put(_Message(None, {"view": what.name, "note": what.last}, None, 0, None))
                self._plan_note(what, now)
        elif not what.waits and what.number in what.view.out:
            self._put(what)

    def _plan_note(self, view, now):
        if not view.noted:
            view.noted = True
            heapq.heappush(self._timers, (now + NOTE_S, next(self._count), view))

    def _prepared(self, message):
        """What to send of the message, or None when it is no longer wanted."""
        now = time.monotonic()
        view = message.view
        if view is None:
            self._window.append((now, message.size()))
            return message.content
        if self._views.get(view.name) is not view:
            return None
        if message.number == 0:
            if message.content["id"] in view.stopped:
                return None
            view.last += 1
            message.number = view.last
            view.out[message.number] = message
            view.out_bytes += message.size()
            while view.out_bytes > KEPT_BYTES and len(view.out) > 1:
                view.forgotten, old = view.out.popitem(last=False)
                view.out_bytes -= old.size()
        elif message.number not in view.out:
            return None  # the page has got it
        again = AGAIN_S if message.size() <= SMALL else AGAIN_LARGE_S
        if message.tries < len(again):
            heapq.heappush(self._timers, (now + again[message.tries], next(self._count), message))
        message.tries += 1
        self._plan_note(view, now)
        self._window.append((now, message.size()))
        return dict(message.content, view=view.name, n=message.number, got=view.got)
