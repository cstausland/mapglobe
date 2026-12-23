"""The small web server of a globe (mapglobe.Globe): it hands the page its files, the globe's
calls in one long answer, and takes in what the user does.

It answers this computer only (127.0.0.1), and only who knows the address, which has a secret
in it: another user of the computer, or another page in the browser, does not."""

import hmac
import json
import os
import re
import secrets
import struct
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from mapglobe._tiles import image_type

TYPES = {".html": "text/html; charset=utf-8", ".js": "text/javascript", ".wasm": "application/wasm",
         ".json": "application/json", ".jpg": "image/jpeg", ".png": "image/png",
         ".csv": "text/csv; charset=utf-8"}
TILE = re.compile(r"tiles/(\d{1,9})/(\d{1,2})/(\d{1,9})/(\d{1,9})\.\w*", re.ASCII)  # set/z/y/x
HEARTBEAT_S = 1.0  # so long without calls, and the page is asked whether it is still there
MAX_REPORT = 16 << 20
MAX_PICTURE = 512 << 20


def files_under(folder, prefix=""):
    """Address -> path for the files of a folder: only these can be asked for."""
    out = {}
    for path, _, names in os.walk(folder):
        for name in names:
            full = os.path.join(path, name)
            out[prefix + os.path.relpath(full, folder).replace(os.sep, "/")] = full
    return out


class _Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    disable_nagle_algorithm = True

    def log_message(self, *args):
        pass

    def path_asked(self):
        """The address after the secret, or None (and the answer is given) for a stranger."""
        path = self.path.split("?")[0].split("/", 2)
        if (self.is_stranger() or len(path) != 3
                or not hmac.compare_digest(path[1].encode(), self.server.secret.encode())):
            self.answer(404)
            return None
        return path[2]

    def is_stranger(self):
        """Whether another site asks, or by another name than this computer's own."""
        port = self.server.server_address[1]
        hosts = ("127.0.0.1:%d" % port, "localhost:%d" % port)
        origin = self.headers.get("Origin")
        return (self.server.closed  # connections made before are still here
                or self.headers.get("Host") not in hosts
                or (origin is not None and origin not in ["http://" + h for h in hosts]))

    def answer(self, status, body=b"", content_type="text/plain", more=()):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-cache")
        self.send_header("X-Content-Type-Options", "nosniff")
        for name in more:
            self.send_header(name, more[name])
        # Tile servers may ask which site wants their tiles; the secret stays here
        self.send_header("Referrer-Policy", "strict-origin")
        if status >= 400:
            self.send_header("Connection", "close")  # what else was sent is not read
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path in self.server.tickets and not self.is_stranger():
            location = self.server.url + self.server.tickets.pop(self.path)
            self.send_response(303)
            self.send_header("Location", location)
            self.send_header("Content-Length", "0")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Referrer-Policy", "no-referrer")
            self.end_headers()
            return
        path = self.path_asked()
        if path is None:
            return
        if path == "calls":
            self.send_calls()
        elif path == "there":
            self.answer(200)
        elif path.startswith("pictures/"):
            self.send_wanted(path)
        elif path.startswith("tiles/"):
            self.send_tile(path)
        elif (path or "index.html") in self.server.files:
            file_path = self.server.files[path or "index.html"]
            with open(file_path, "rb") as file:
                body = file.read()
            self.answer(200, body, TYPES.get(os.path.splitext(file_path)[1],
                                             "application/octet-stream"))
        else:
            self.answer(404)

    def send_wanted(self, path):
        """What a picture is to show, and its size."""
        wanted = self.server.pictures.get(path[len("pictures/"):])
        if wanted is None:
            self.answer(404)
            return
        self.answer(200, wanted.calls, "application/octet-stream",
                    {"X-Globe-Picture": json.dumps({"width": wanted.width, "height": wanted.height,
                                                    "time": wanted.time_ms})})

    def send_tile(self, path):
        found = TILE.fullmatch(path)
        tiles = self.server.tiles.get(found[1]) if found else None
        if tiles is None:
            self.answer(404)
            return
        body = tiles.read(int(found[2]), int(found[4]), int(found[3]))
        if body:
            self.answer(200, body, image_type(body))
        else:
            self.answer(204)  # a 404 would be an error in the browser's console

    def send_calls(self):
        number, page = self.server.open_page()
        self.close_connection = True
        try:
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Globe-Page", str(number))
            self.send_header("X-Globe-Controls", "1" if self.server.controls else "0")
            self.send_header("Connection", "close")
            self.end_headers()
            while True:
                calls = page.take(HEARTBEAT_S)
                if calls is None:
                    return
                self.wfile.write(struct.pack("<I", len(calls)))
                self.wfile.write(calls)
        except OSError:
            pass  # the page has gone
        finally:
            page.close()
            self.server.page_gone(number)

    def do_POST(self):
        path = self.path_asked()
        if path is None:
            return
        try:
            size = int(self.headers.get("Content-Length", ""))
        except ValueError:
            size = -1
        wanted = None
        if path.startswith("pictures/"):
            wanted = self.server.pictures.get(path[len("pictures/"):])
        if size < 0 or size > (MAX_REPORT if wanted is None else MAX_PICTURE):
            self.answer(400)
            return
        body = self.rfile.read(size)
        if wanted is not None:
            wanted.take(body, self.headers.get("X-Globe-Whole") != "0")
            self.answer(204)
            return
        try:
            if not path.startswith("events/"):
                raise ValueError(path)
            number = int(path[len("events/"):])
            report = json.loads(body)
            if report is None:
                self.server.page_gone(number)  # its last word
            else:
                self.server.take_report(number, report)
        except (ValueError, KeyError, TypeError, IndexError):
            self.answer(400)
            return
        self.answer(204)


class GlobeServer(ThreadingHTTPServer):
    """files: address -> path. controls: whether the page has its panel. tiles: number ->
    LocalTiles, more of which may come.
    open_page() -> (number, _core.GlobePage), page_gone(number) and take_report(number, report)
    are called from the server's threads."""

    daemon_threads = True
    block_on_close = False
    timeout = 0.1  # so often it looks whether it is closed

    def __init__(self, files, controls, tiles, open_page, page_gone, take_report):
        super().__init__(("127.0.0.1", 0), _Handler)
        self.closed = False
        self.files = files
        self.controls = controls
        self.tiles = tiles
        self.tickets = {}  # address -> what follows the page's own
        self.pictures = {}  # id -> what is asked for (_globe.py's _Wanted)
        self.open_page = open_page
        self.page_gone = page_gone
        self.take_report = take_report
        self.secret = secrets.token_urlsafe(24)
        self.url = "http://127.0.0.1:%d/%s/" % (self.server_address[1], self.secret)
        self.thread = threading.Thread(target=self._serve, name="mapglobe server", daemon=True)
        self.thread.start()

    def _serve(self):
        try:
            while not self.closed:
                self.handle_request()
        finally:
            self.server_close()

    def handle_error(self, request, client_address):
        pass  # a page that went away in the middle of an answer

    def ticket(self, more=""):
        """An address that leads to the page once: a program's arguments, which a browser is
        given its address in, can be read by the computer's other users."""
        path = "/open-" + secrets.token_urlsafe(24)
        self.tickets[path] = more
        return "http://127.0.0.1:%d%s" % (self.server_address[1], path)

    def close(self, wait=True):
        """End it: from now on it answers nobody. wait: until its thread has ended. Not when
        Python takes a forgotten globe away, which it may do in any thread, this one too."""
        self.closed = True
        if wait and threading.current_thread() is not self.thread:
            self.thread.join(5.0)
