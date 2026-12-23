"""The package mapglobe as a whole: mapglobe and mapglobe.heights load no Qt, the bundled
data is found, and mapglobe.qt's module takes mapglobe's items and gives back its types.
The wheels' builds run these (pyproject.toml, [tool.cibuildwheel]); they need no screen.

The package is looked for in build/msvc/python (the C++ build), in MAPGLOBE_PYTHON_PATH, or
where it is installed. Run: py -3.14 -m unittest discover -s tests/python"""

import importlib.util
import os
import subprocess
import sys
import unittest

HERE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PACKAGE_PATH = os.environ.get("MAPGLOBE_PYTHON_PATH",
                              os.path.join(HERE, "build", "msvc", "python"))


def run(code, **environment):
    """Runs code in a new Python with the package's path first; its output."""
    lines = ["import sys", "sys.path.insert(0, %r)" % PACKAGE_PATH] + code
    out = subprocess.run([sys.executable, "-B", "-c", "\n".join(lines)], capture_output=True,
                         text=True, env=dict(os.environ, **environment))
    if out.returncode != 0:
        raise AssertionError(out.stdout + out.stderr)
    return out.stdout.strip()


needs_qt = unittest.skipUnless(importlib.util.find_spec("PySide6"), "no PySide6 here")

QT_LOADED = [
    "def qt_loaded():",
    "    if any(m.startswith(('PySide6', 'shiboken6')) for m in sys.modules):",
    "        return True",
    "    if sys.platform == 'win32':",
    "        import ctypes",
    "        get = ctypes.windll.kernel32.GetModuleHandleW",
    "        get.restype = ctypes.c_void_p",
    "        return bool(get('Qt6Core.dll'))",
    "    if sys.platform.startswith('linux'):",
    "        with open('/proc/self/maps') as maps:",
    "            return 'libQt6Core' in maps.read()",
    "    return False",
]


class PackageTest(unittest.TestCase):
    def test_no_qt(self):
        out = run(QT_LOADED + [
            "import mapglobe, mapglobe.heights",
            "ring = mapglobe.circle(10.75, 59.91, 5000.0)",
            "zone = mapglobe.ShapeItem([ring], closed=True, fill_colour='#40c03050')",
            "assert len(mapglobe.map_outline(zone)) == 1",
            "assert len(mapglobe.star_catalogue()) == 9096",
            "height = float(mapglobe.heights.geoid_height(0.0, 0.0))",
            "assert 10.0 < height < 25.0, height",
            "print(qt_loaded())",
        ])
        self.assertEqual(out, "False")

    def test_version(self):
        out = run(["import mapglobe", "print(mapglobe.__version__)"])
        cmake = os.path.join(HERE, "CMakeLists.txt")
        with open(cmake, encoding="utf-8") as file:
            self.assertIn("VERSION " + out + "\n", file.read())

    def test_qt_is_asked_for(self):
        # Without PySide6, and with another version of it, the way to the right one is told
        ask = ["try:", "    import mapglobe.qt", "except ImportError as e:", "    print(e)"]
        out = run(["sys.modules['PySide6'] = None"] + ask)
        self.assertIn('pip install "mapglobe[qt]"', out)
        out = run([
            "import types",
            "names = ['QtCore', 'QtGui', 'QtNetwork', 'QtWidgets']",
            "old = types.ModuleType('PySide6')",
            "old.__path__, old.__version__ = [], '6.5.3'",
            "sys.modules['PySide6'] = old",
            "for name in names:",
            "    sys.modules['PySide6.' + name] = types.ModuleType(name)",
            "    setattr(old, name, sys.modules['PySide6.' + name])",
            "old.QtCore.qVersion = lambda: '6.5.3'"] + ask)
        self.assertIn("PySide6 6.5.3 is here", out)
        self.assertIn('pip install "mapglobe[qt]"', out)

    @needs_qt
    def test_qt_takes_the_items(self):
        out = run([
            "from PySide6.QtGui import QGuiApplication",
            "app = QGuiApplication([])",
            "import mapglobe, mapglobe.heights, mapglobe.qt",
            "from mapglobe.qt import _qt",
            "assert mapglobe.qt.ShapeItem is mapglobe.ShapeItem",
            "view = _qt.GlobeView()",
            "view.add_object(mapglobe.ShapeItem([[[16.0, 69.0], [17.0, 69.5]]]), 'line')",
            "view.add_object(mapglobe.SphereItem(16.0, 69.0, 1000.0, radius=500.0), 'ball')",
            "view.set_star_catalogue(mapglobe.star_catalogue())",
            "view.set_height_sources(mapglobe.heights.bundled_sources(), '')",
            "print(sorted(view.object_ids()), view.height_sources())",
            "view.shutdown()",
        ], QT_QPA_PLATFORM="offscreen")
        self.assertEqual(out, "['ball', 'line'] ['aws_terrarium']")

    @needs_qt
    def test_numbers_keep_their_point(self):
        # A program may take the user's locale (QGuiApplication does, on Linux and macOS):
        # where it has a decimal comma, the view's texts still have a point.
        out = run([
            "import locale",
            "from PySide6.QtGui import QGuiApplication",
            "app = QGuiApplication([])",
            "try:",
            "    locale.setlocale(locale.LC_ALL, 'de_DE.UTF-8')",
            "except locale.Error:",
            "    pass",
            "from mapglobe.qt import _qt",
            "view = _qt.GlobeView()",
            "print(locale.localeconv()['decimal_point'])",
            "print(view.status_text().rsplit('|', 1)[-1].strip())",  # the frame time, '0.0 ms'
            "view.shutdown()",
        ], QT_QPA_PLATFORM="offscreen")
        point, frame = out.splitlines()
        if point != ",":
            self.skipTest("no locale de_DE.UTF-8 here")
        self.assertRegex(frame, r"(^|, )0\.0 ms$")


if __name__ == "__main__":
    unittest.main()
