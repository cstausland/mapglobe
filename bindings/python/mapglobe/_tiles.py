"""Tiles on this computer for a globe that a page draws: found here, and handed to the page by
the globe's server (_server.py). docs/tile-store.md has the files and their order: a tile set's
packages, its cache, its folder. What none of them has, the page fetches from the tile set's
address."""

import json
import os
import warnings

from mapglobe import _core


def tile_sets_of(source):
    """(entries, files) of what Globe.load_basemaps() is given. entries: name -> entry as in a
    basemaps.json. files: name -> its LocalTiles, for those with tiles on this computer."""
    if isinstance(source, dict):
        return _with_files(source, "")
    source = os.path.abspath(os.fspath(source))
    if source.lower().endswith(".gpkg"):
        try:
            return _of_packages([source])
        except (RuntimeError, ValueError) as e:
            raise ValueError(str(e)) from None
    folder, path = os.path.split(source)
    if os.path.isdir(source):
        folder, path = source, "basemaps.json"
    entries, files = {}, {}
    path = os.path.join(folder, path)
    packages = _packages_in(source) if folder == source else []
    if os.path.isfile(path) or not packages:
        with open(path, encoding="utf-8") as file:
            entries, files = _with_files(json.load(file), folder)
    # A package that no entry names is a tile set too
    used = {os.path.normcase(p) for tiles in files.values() for p in tiles.packages}
    for package in packages:
        if os.path.normcase(package) in used:
            continue
        try:
            more, its_files = _of_packages([package])
        except (RuntimeError, ValueError) as e:
            warnings.warn("not shown: %s" % e, stacklevel=3)
            continue
        for name in more:
            if name in entries:
                warnings.warn("%s is not read: there is another tile set of that name" % package,
                              stacklevel=3)
            else:
                entries[name], files[name] = more[name], its_files[name]
    return entries, files


def _packages_in(folder):
    return sorted(os.path.join(folder, name) for name in os.listdir(folder)
                  if name.lower().endswith(".gpkg"))


def _with_files(entries, root):
    """root: the folder that the entries' files are in; "": only files they name."""
    files = {}
    for name, entry in entries.items():
        folder = entry.get("folder", name if root else "")
        folder = os.path.abspath(os.path.join(root, folder)) if folder else ""
        cache = folder + ".gpkg" if folder else ""
        packages = [os.path.abspath(os.path.join(root, p)) for p in entry.get("packages", [])]
        missing = [p for p in packages if not os.path.isfile(p)]
        if missing:
            warnings.warn("%s: there is no %s" % (name, ", ".join(missing)), stacklevel=4)
        packages = [p for p in packages if os.path.isfile(p)]
        if cache not in packages and os.path.isfile(cache):
            packages.append(cache)
        if packages or os.path.isdir(folder):
            files[name] = LocalTiles(entry, packages, folder)
    return dict(entries), files


def _of_packages(paths):
    """Packages that are tile sets of their own, named after their files."""
    entries, files = {}, {}
    for path in paths:
        file = _core.TileFile(path)
        if file.has_heights:
            raise ValueError("%s has heights, and no pictures" % path)
        name = os.path.splitext(os.path.basename(path))[0]
        entries[name] = json.loads(file.entry)
        files[name] = LocalTiles(entries[name], [path], "")
    return entries, files


class LocalTiles:
    """One tile set's files on this computer. packages: GeoPackages, first to last, the cache
    among them; folder: of z/y/x tiles, or ""."""

    def __init__(self, entry, packages, folder):
        self.packages = packages
        self.folder = folder
        self.extension = str(entry.get("extension", entry.get("format", "png")))
        days = entry.get("cache_days")
        self.cache_days = days if isinstance(days, (int, float)) else None
        self.files = []
        text = json.dumps(entry)
        for path in packages:
            try:
                file = _core.TileFile(path)
                if not file.fits(text):
                    raise RuntimeError("%s has another grid than its tile set" % path)
                self.files.append((path, file))
            except RuntimeError as e:
                warnings.warn("not read: %s" % e, stacklevel=5)

    def __bool__(self):
        return bool(self.files or os.path.isdir(self.folder))

    def key(self):
        """What tells these files from others."""
        return self.packages, self.folder, self.extension, self.cache_days

    def read(self, z, x, y):
        """A tile's bytes, or None. y: 0 at the top."""
        for path, file in self.files:
            try:
                body = file.read(z, x, y, self.cache_days)
            except RuntimeError as e:  # a broken file; the others may have the tile
                warnings.warn("%s: %s" % (path, e))
                continue
            if body:
                return body
        if self.folder:
            try:
                with open(os.path.join(self.folder, str(z), str(y),
                                       "%d.%s" % (x, self.extension)), "rb") as file:
                    return file.read()
            except OSError:
                pass
        return None

    def close(self):
        paths = [path for path, file in self.files if file.is_cache]
        self.files = []  # closes them
        for path in paths:
            if os.path.exists(path + "-wal") and not path.startswith(("\\\\", "//")):
                try:
                    _core.tidy_tile_file(path)
                except RuntimeError:
                    pass  # another program has it open, or it cannot be written


def image_type(body):
    """What a browser calls a picture of these bytes."""
    if body[:4] == b"\x89PNG":
        return "image/png"
    if body[:2] == b"\xff\xd8":
        return "image/jpeg"
    if body[:4] == b"RIFF" and body[8:12] == b"WEBP":
        return "image/webp"
    return "application/octet-stream"
