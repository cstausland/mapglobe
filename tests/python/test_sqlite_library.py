"""MapGlobe's SQLite on Linux and macOS (bindings/python/mapglobe/_sqlite_library.py;
docs/tile-store.md, section 5): built to (MAPGLOBE_SQLITE=python), the modules must use the
SQLite library Python's sqlite3 uses. check_module()'s decisions run everywhere, with stand-ins for the
module and for Python's library; finding the library runs on Linux and macOS only.
"""
import importlib.util
import os
import sqlite3
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SCRIPT = os.path.join(HERE, "bindings", "python", "mapglobe", "_sqlite_library.py")
spec = importlib.util.spec_from_file_location("_sqlite_library", SCRIPT)
sqlite_library = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sqlite_library)


class Module:
    """A stand-in for a module (_core, _qt)."""

    def __init__(self, mode, library):
        self.SQLITE = mode
        self.library = library

    def sqlite_library(self):
        return self.library


class CheckModuleTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.python_library = os.path.join(folder.name, "libsqlite3.so.0")
        self.other_library = os.path.join(folder.name, "other", "libsqlite3.so.0")
        for path in (self.python_library, self.other_library):
            os.makedirs(os.path.dirname(path), exist_ok=True)
            open(path, "wb").close()

    def check(self, module, python_library=None, error=None):
        def python():
            if error:
                raise ValueError(error)
            return python_library or self.python_library, "3.45.1"
        sqlite_library.check_module(module, python)

    def test_the_same_library_passes(self):
        self.check(Module("python", self.python_library))

    def test_another_library_is_refused(self):
        with self.assertRaises(ImportError) as caught:
            self.check(Module("python", self.other_library))
        self.assertIn(self.other_library, str(caught.exception))
        self.assertIn(self.python_library, str(caught.exception))

    def test_an_unknown_library_is_refused(self):
        with self.assertRaises(ImportError):
            self.check(Module("python", ""))

    def test_a_python_with_sqlite_built_in_is_refused(self):
        with self.assertRaises(ImportError) as caught:
            self.check(Module("python", self.python_library),
                       error="Python's sqlite3 (_sqlite3.so) has SQLite built in")
        self.assertIn("built in", str(caught.exception))

    def test_modules_with_their_own_sqlite_pass(self):
        self.check(Module("bundled", "/somewhere/_core.so"))
        self.check(Module("shared", "/somewhere/libmapglobe_sqlite3.so"))

    def test_versions(self):
        self.assertEqual(sqlite_library.version_tuple("3.37.2"), (3, 37, 2))
        self.assertLess(sqlite_library.version_tuple("3.34.1"), sqlite_library.MINIMUM_VERSION)
        self.assertGreaterEqual(sqlite_library.version_tuple("3.37.0"),
                                sqlite_library.MINIMUM_VERSION)


@unittest.skipIf(sys.platform == "win32", "Linux and macOS: Windows locks per handle")
class PythonLibraryTest(unittest.TestCase):
    def test_python_library(self):
        """This Python's library is found, or it is said that there is none."""
        try:
            library, version = sqlite_library.python_sqlite_library()
        except ValueError as e:
            self.assertIn("built in", str(e))
            return
        self.assertTrue(os.path.isfile(library))
        self.assertEqual(version, sqlite3.sqlite_version)
        self.assertIn("sqlite", os.path.basename(library).lower())


if __name__ == "__main__":
    unittest.main()
