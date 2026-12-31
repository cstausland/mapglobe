"""Where a globe's page is shown: in a window of its own, or in a notebook."""

import html
import os
import shutil
import subprocess
import sys
import tempfile
import time
import webbrowser

# The browsers that open a page in a window of its own, without tabs and address
# (--app): what Windows calls them (the program, and its name as the default browser),
# where they are on macOS, and their commands on Linux.
_BROWSERS = [
    ("chrome.exe", "ChromeHTML", "Google Chrome", ("google-chrome", "google-chrome-stable")),
    ("msedge.exe", "MSEdgeHTM", "Microsoft Edge", ("microsoft-edge", "microsoft-edge-stable")),
    ("brave.exe", "BraveHTML", "Brave Browser", ("brave-browser",)),
    ("chromium.exe", "ChromiumHTM", "Chromium", ("chromium", "chromium-browser")),
]

_started = []  # the browsers, so that Python does not complain that they still run


def _windows_browsers():
    import winreg

    def value(root, key, name=None):
        try:
            with winreg.OpenKey(root, key) as k:
                return winreg.QueryValueEx(k, name)[0]
        except OSError:
            return ""
    default = value(winreg.HKEY_CURRENT_USER, r"Software\Microsoft\Windows\Shell\Associations"
                    r"\UrlAssociations\https\UserChoice", "ProgId")
    # The user's own browser first, when it is one of these
    for program, prog_id, _, _ in sorted(_BROWSERS, key=lambda b: not default.startswith(b[1])):
        for root in (winreg.HKEY_CURRENT_USER, winreg.HKEY_LOCAL_MACHINE):
            yield value(root, r"SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths" "\\"
                        + program).strip('"')


def app_browser(shown=True):
    """The path of a browser that can open a window without tabs, or None. shown: False for
    one that needs no screen."""
    if sys.platform == "win32":
        found = _windows_browsers()
    elif sys.platform == "darwin":
        found = ("%s/Applications/%s.app/Contents/MacOS/%s" % (home, name, name)
                 for _, _, name, _ in _BROWSERS for home in ("", os.path.expanduser("~")))
    elif not shown or os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY"):
        found = (shutil.which(command) for *_, commands in _BROWSERS for command in commands)
    else:
        found = ()
    return next((path for path in found if path and os.path.isfile(path)), None)


def open_window(url, width, height):
    """Show the address in a window of its own, or else in the user's browser. RuntimeError
    when there is none."""
    browser = app_browser()
    if browser is not None:
        # Not ended with this program: Ctrl+C in a terminal goes to all that it started
        apart = ({"creationflags": subprocess.CREATE_NEW_PROCESS_GROUP
                  | subprocess.DETACHED_PROCESS} if sys.platform == "win32"
                 else {"start_new_session": True})
        try:
            _started.append(subprocess.Popen(
                [browser, "--app=" + url, "--window-size=%d,%d" % (width, height)],
                stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                **apart))
            return
        except OSError:
            pass
    if not webbrowser.open(url):
        raise RuntimeError("no web browser was found: open the globe's url in one")


class HiddenBrowser:
    """A browser without a window at an address, with a profile of its own, for a with block.
    RuntimeError when there is none that can."""

    def __init__(self, url, width, height):
        browser = app_browser(shown=False)
        if browser is None:
            raise RuntimeError("a picture needs Chrome, Edge, Brave or Chromium, and none was "
                               "found")
        self.folder = tempfile.mkdtemp(prefix="mapglobe-")
        options = ["--headless=new", "--user-data-dir=" + self.folder, "--no-first-run",
                   "--no-default-browser-check", "--disable-extensions",
                   "--edge-skip-compat-layer-relaunch",  # it would start another, and end
                   "--force-device-scale-factor=1",
                   "--enable-unsafe-swiftshader",  # without a GPU; the page is our own
                   "--window-size=%d,%d" % (width, height)]
        if hasattr(os, "geteuid") and os.geteuid() == 0:
            options.append("--no-sandbox")  # it does not start for root with it (containers)
        try:
            self.program = subprocess.Popen(
                [browser] + options + [url], stdin=subprocess.DEVNULL,
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        except OSError as e:
            shutil.rmtree(self.folder, ignore_errors=True)
            raise RuntimeError("the browser did not start: %s" % e) from None

    def has_ended(self):
        return self.program.poll() is not None

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.program.kill()
        self.program.wait()
        for _ in range(20):  # its other processes end a moment after it
            shutil.rmtree(self.folder, ignore_errors=True)
            if not os.path.exists(self.folder):
                return
            time.sleep(0.1)


def _shell():
    """IPython's shell, when this runs in one."""
    ipython = sys.modules.get("IPython")
    return ipython.get_ipython() if ipython is not None else None


def in_notebook():
    """Whether what is displayed goes to a notebook (Jupyter's, VS Code's), and not to a
    terminal."""
    return getattr(_shell(), "kernel", None) is not None


def is_elsewhere():
    """Whether the browser that shows the notebook is on another computer than this one, as far
    as can be told: Google Colab, a JupyterHub, GitHub's Codespaces, or reached over SSH."""
    return "google.colab" in sys.modules or any(
        os.environ.get(name) for name in ("JUPYTERHUB_USER", "JUPYTERHUB_API_TOKEN",
                                          "CODESPACES", "SSH_CONNECTION"))


def is_interactive():
    """Whether someone types the program line by line."""
    return bool(hasattr(sys, "ps1") or sys.flags.interactive or _shell() is not None)


def notebook_html(url, width, height):
    """The page in a notebook's cell, in a frame that can be dragged taller by its lower edge's
    corner. width: CSS pixels, or None for the cell's."""
    # The strip below the frame leaves the corner to the mouse
    return ('<div style="resize: vertical; overflow: hidden; box-sizing: border-box; '
            'width: %s; height: %dpx; min-height: 150px; padding-bottom: 12px">'
            '<iframe src="%s" title="MapGlobe" allow="fullscreen" allowfullscreen '
            'style="width: 100%%; height: 100%%; border: 0; display: block"></iframe></div>'
            % ("100%" if width is None else "%dpx" % width, height + 12, html.escape(url)))
