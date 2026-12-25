"""Tests an installed mapglobe wheel (pyproject.toml, [tool.cibuildwheel], test-command):
first as `pip install mapglobe` gives it, without Qt, and then with what `mapglobe[qt]` adds,
which this script installs into the Python it runs in.

    python tools/ci/test_wheel.py [--without-qt]"""

import importlib.metadata
import importlib.util
import os
import subprocess
import sys
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def unittests(*names):
    for name in names:
        subprocess.run([sys.executable, "-m", "unittest", "discover", "-v", "-s",
                        os.path.join(ROOT, "tests", "python"), "-p", name], check=True)


def check_page():
    """The page is in the package, whole, and the globe hands it out."""
    import mapglobe
    package = os.path.dirname(os.path.abspath(mapglobe.__file__))
    print("mapglobe", mapglobe.__version__, "in", package)
    with mapglobe.Globe() as globe:
        for name, start in (("", b"<!doctype html>"), ("globe_page.js", b"//"),
                            ("globe_controls.js", b"//"), ("notebook_cell.js", b"//"),
                            ("mapglobe_page.js", b""),
                            ("mapglobe_page.wasm", b"\0asm"),
                            ("data/natural_earth/2/0/0.jpg", b"\xff\xd8")):
            with urllib.request.urlopen(globe.url + name, timeout=30) as answer:
                body = answer.read()
            assert body.startswith(start) and len(body) > 1000, (name, len(body))


def check_runtime():
    """On Windows, Microsoft's C++ runtime is the package's own."""
    if sys.platform != "win32":
        return
    import ctypes
    import mapglobe
    package = os.path.dirname(os.path.abspath(mapglobe.__file__))
    kernel = ctypes.windll.kernel32
    kernel.GetModuleHandleW.restype = ctypes.c_void_p
    for name in ("msvcp140.dll", "msvcp140_2.dll"):
        path = ctypes.create_unicode_buffer(1024)
        kernel.GetModuleFileNameW(ctypes.c_void_p(kernel.GetModuleHandleW(name)), path, 1024)
        assert os.path.samefile(os.path.dirname(path.value), package), path.value


def main():
    os.environ.pop("MAPGLOBE_WEB_DIR", None)
    assert importlib.util.find_spec("PySide6") is None, "PySide6 is here already"
    check_page()
    check_runtime()
    unittests("test_package.py", "test_globe.py", "test_channel.py", "test_height_layer.py")
    if "--without-qt" in sys.argv:
        return
    wanted = [r.split(";")[0].strip() for r in importlib.metadata.requires("mapglobe")
              if "extra ==" in r]
    assert wanted, "mapglobe[qt] adds nothing"
    subprocess.run([sys.executable, "-m", "pip", "install", *wanted], check=True)
    subprocess.run([sys.executable, "-c", "import mapglobe.qt"], check=True)
    unittests("test_package.py")


if __name__ == "__main__":
    main()
