"""The SQLite library Python's sqlite3 uses, and whether MapGlobe's modules use the same
one (Linux and macOS; docs/tile-store.md, section 5).

On Linux and macOS two copies of SQLite in one process must not open one file: a file's
locks (POSIX locks) belong to the process, so a close in one copy drops the locks the
other copy holds, and two writers can then damage the file. The wheels have one SQLite of
their own, which both modules use (MAPGLOBE_SQLITE=shared). A program that opens
MapGlobe's tile files with Python's sqlite3 too can build MapGlobe against the shared
SQLite library that Python's sqlite3 uses (MAPGLOBE_SQLITE=python,
../../../third_party/CMakeLists.txt); the modules then check that it is that library when
they are imported (check_module()). Windows locks per handle: each module has its own
SQLite there.

Run as a script (CMake does, with the Python it builds for), it prints that library's path
and its SQLite version on two lines, or says why it cannot be used and exits with 1.
"""
import ctypes
import os
import sys

# MapGlobe calls functions of SQLite 3.37.0 (sqlite3_changes64); these are the newest
MINIMUM_VERSION = (3, 37, 0)
NEWEST_FUNCTIONS = ("sqlite3_changes64", "sqlite3_deserialize")


class _DlInfo(ctypes.Structure):
    _fields_ = [("dli_fname", ctypes.c_char_p), ("dli_fbase", ctypes.c_void_p),
                ("dli_sname", ctypes.c_char_p), ("dli_saddr", ctypes.c_void_p)]


def library_of(address):
    """The file of the library that holds an address (dladdr), or None. Linux and macOS."""
    dladdr = ctypes.CDLL(None).dladdr  # libc's (libdl's before glibc 2.34, which Python links)
    dladdr.argtypes = [ctypes.c_void_p, ctypes.POINTER(_DlInfo)]
    dladdr.restype = ctypes.c_int
    info = _DlInfo()
    if not address or dladdr(address, ctypes.byref(info)) == 0 or not info.dli_fname:
        return None
    return os.path.realpath(os.fsdecode(info.dli_fname))


def version_tuple(text):
    """"3.37.2" as (3, 37, 2)."""
    return tuple(int(part) for part in text.split(".")[:3])


def python_sqlite_library():
    """(the path of the shared SQLite library Python's sqlite3 uses, its SQLite version).
    ValueError says why there is none: Python's sqlite3 has SQLite built in."""
    import _sqlite3
    import sqlite3
    module = getattr(_sqlite3, "__file__", None)
    if not module:
        raise ValueError("Python's sqlite3 is part of Python itself (%s), with SQLite built in"
                         % sys.executable)
    module = os.path.realpath(module)
    try:
        # Looked up in the module and the libraries it loaded with it
        function = ctypes.CDLL(module).sqlite3_libversion
    except AttributeError:
        raise ValueError("Python's sqlite3 (%s) has SQLite built in" % module) from None
    library = library_of(ctypes.cast(function, ctypes.c_void_p).value)
    if library is None or library == module:
        raise ValueError("Python's sqlite3 (%s) has SQLite built in" % module)
    return library, sqlite3.sqlite_version


def problems(library, version):
    """Why MapGlobe cannot use a SQLite library of this version: [] when it can."""
    found = []
    if version_tuple(version) < MINIMUM_VERSION:
        found.append("its SQLite is %s, and MapGlobe needs %s or newer"
                     % (version, ".".join(str(n) for n in MINIMUM_VERSION)))
    loaded = ctypes.CDLL(library)
    missing = [name for name in NEWEST_FUNCTIONS if not hasattr(loaded, name)]
    if missing:
        found.append("it has no " + " and no ".join(missing))
    return found


def check_module(module, python_library=python_sqlite_library):
    """Whether a module of MapGlobe (mapglobe._core, mapglobe.qt._qt) uses the SQLite
    library Python's sqlite3 uses: ImportError when it was built to (module.SQLITE
    "python") and does not. Modules with SQLite of their own ("bundled", "shared") pass.
    Linux and macOS."""
    package = "mapglobe"
    if module.SQLITE != "python":
        return
    ours = module.sqlite_library()
    try:
        theirs, _ = python_library()
    except ValueError as e:
        raise ImportError("%s uses the SQLite library Python's sqlite3 uses, and "
                          "this Python has none: %s. Build %s with a Python whose "
                          "sqlite3 uses a shared SQLite library" % (package, e, package)) from None
    if not ours or not os.path.exists(ours) or not os.path.samefile(ours, theirs):
        raise ImportError("%s uses the SQLite library %s, and Python's sqlite3 "
                          "uses %s: two copies of SQLite must not open the same tile files. "
                          "Build %s again with this Python" % (package, ours or "(unknown)",
                                                               theirs, package))


def main():
    try:
        library, version = python_sqlite_library()
    except ValueError as e:
        print(e)
        return 1
    found = problems(library, version)
    if found:
        print("Python's SQLite library (%s): %s" % (library, "; ".join(found)))
        return 1
    print(library)
    print(version)
    return 0


if __name__ == "__main__":
    sys.exit(main())
