# The tile store

The tile store keeps each tile set in one SQLite file, a GeoPackage, instead of a `z/y/x`
folder tree: a cache of what was downloaded, and offline packages. This document has the
file format and the rules for using it.

**The format is the contract.** Other programs may read and write the same files with
their own code. Anything that writes a store file follows sections 3 and 4.

## 1. Where it is used

- **On the desktop** a tile set has its cache and its packages (section 2). Folders stay
  readable, and MBTiles files are imported (section 3.4).
- **In the browser** nothing is written:
  - tiles are downloaded only, and kept by the browser's own HTTP cache;
  - an offline package opened through the browser's file dialog is read into memory,
    read-only (a few hundred MB at most), and read as on the desktop.

  A lasting store there would need more: Qt's prebuilt WebAssembly build is
  single-threaded, SQLite on the browser's file storage (OPFS) needs a worker thread, and
  Emscripten's IndexedDB file system keeps the whole file in memory.
- **A page steered by Python** (`mapglobe.Globe`) reads this computer's packages, caches and
  folders through the small server of the Python program (`_tiles.py`), in the order of
  section 2. Nothing is written: what is downloaded stays in the browser's own cache.
- **The bundled tiles** (Qt resources) are folders only.

`TileFiles` (`globe_qt_store.hpp`) says what a tiles folder's tiles are read from: `all`
(the desktop), `folders` (Qt resources) or `packages` (the browser: no folder, no cache,
downloads not kept). There a store file is a package, and an entry's own cache (copied
from the desktop) is read as its last package.

## 2. Files

- **The cache** of a tile set is `<root>/<folder>.gpkg`, next to its folder.
  - `root` is the folder that holds `basemaps.json`.
  - `folder` is the entry's `folder` field; without one, the tile set's name.
  - The downloader writes the cache, and `cache_days` and the size limit decide how long
    its tiles are kept.
- **Offline packages** are listed in the entry: `"packages": ["norway_z14.gpkg"]`, with
  paths relative to `root`.
  - They are opened read-only, and never expired or trimmed.
  - They are read before the cache, so the online source fills only what they lack.
  - A package is made in QGIS or GDAL, by downloading an area (where `offline_allowed` is
    true), by importing an MBTiles file, or by converting the folder of a tile set that
    has no URL.
  - When `<folder>.gpkg` is itself a package (its kind, section 3.2), it is read as one,
    and nothing is written to it.
- **A file is complete on its own.** A `.gpkg` file in `root` that no entry names is a
  tile set too, named after the file. Its entry comes from MapGlobe's table, or, for a
  file made elsewhere, from the GeoPackage's own tables (section 3.3).
- **The reading order** for a tile:
  1. the packages, in their order;
  2. the cache;
  3. the folder;
  4. the URL.

  A tile found in one source is not looked for in the later ones.
- **Downloads go into the cache, never into the folder.** A folder is read for as long as
  it is there. `mapglobe_tiles convert` turns it into the cache (or into a package), and
  the folder can then be deleted.
- **Height sources:**
  - they are listed in `heights.json` next to `basemaps.json`, and their store files are
    in the folder `heights/` beside it, so readers of imagery never see them;
  - within `heights/`, this document's files, format and rules hold as they are;
  - packages made with GDAL use GeoPackage's elevation extension (16-bit PNG tiles).
- **Not on network drives.** SQLite's file locks are not reliable there.
  - A network drive is a UNC path or a drive Windows reports as remote on Windows, and an
    NFS or SMB mount elsewhere.
  - When `root` is on one, the store warns once and writes nothing. Downloaded tiles are
    then kept in memory only.
  - Packages there are still read.

## 3. The format

### 3.1 GeoPackage

The file is a GeoPackage 1.4: its `application_id` is 0x47504B47 ("GPKG"), and its
`user_version` is 10400. It has these tables:

- **`gpkg_spatial_ref_sys`**:
  - the three rows every GeoPackage has (EPSG:4326, -1 and 0);
  - the tile set's CRS, with `srs_id` the EPSG code, `organization` "EPSG", and its WKT 1
    definition.

  MapGlobe bundles the WKT of the CRSs in use: EPSG:3857, 4326, 3575, 25833, 3413 and
  3031. For any other `EPSG:n` the definition is `undefined`.
- **`gpkg_contents`**: one row, with:
  - `data_type` `tiles`;
  - `table_name` the tile set's name;
  - `identifier` its title;
  - the bounds from its `bounds` field, or else those of the matrix.
- **`gpkg_tile_matrix_set`**: the matrix's bounds, from the entry:
  - `min_x = top_left[0]`, `max_y = top_left[1]`;
  - `max_x = min_x + matrix_size_z0[0] * tile_size * resolution_z0`;
  - `min_y = max_y - matrix_size_z0[1] * tile_size * resolution_z0`.
- **`gpkg_tile_matrix`**: a row for each zoom z from `min_zoom` to `max_zoom`, with:
  - `matrix_width = matrix_size_z0[0] * 2^z`, `matrix_height = matrix_size_z0[1] * 2^z`;
  - `tile_width = tile_height = tile_size`;
  - `pixel_x_size = pixel_y_size = resolution_z0 / 2^z`.

  The zoom level is the tile set's own (the URL's `{z}`), not renumbered.
- **The tile table**, named after the tile set, with:
  - `id`;
  - `zoom_level`;
  - `tile_column` (x);
  - `tile_row` (y, 0 at the top, as in the `z/y/x` folders and the URLs);
  - `tile_data`: the bytes as the server sent them.
- **`gpkg_extensions`**:
  - MapGlobe's tables (section 3.2), as the extension `mapglobe_tile_store`;
  - `gpkg_webp`, when a tile is WebP.

**Why every tile set in use fits.** GeoPackage requires each zoom level's matrix to cover
the matrix set's bounds exactly (`max_x - min_x = matrix_width * tile_width *
pixel_x_size`). So all levels share one top-left corner, and each level halves the
resolution. `basemaps.json` describes every tile set that way (`top_left`,
`resolution_z0`, `matrix_size_z0`), so these all fit:
- Web Mercator;
- EPSG:4326, 2 × 1 tiles at zoom 0;
- EPSG:3575 and UTM 33N, 1 × 1;
- NPI's Svalbard map, 2 × 1. Its server crops the matrices to Svalbard, and the file simply
  has no tiles outside;
- GIBS's polar sets, 2 × 2 tiles of 512 pixels at zoom 0;
- GIBS's EPSG:4326 tiles, which are 288° wide. Their bounds go beyond ±180°, and GeoPackage
  allows that.

A WMTS set whose levels have different corners, or a ratio other than 2, would not fit.
None is in use.

### 3.2 MapGlobe's tables

```sql
CREATE TABLE mapglobe_tile_set (
  table_name TEXT NOT NULL PRIMARY KEY, -- the tile table
  kind TEXT NOT NULL,                   -- 'cache' or 'package'
  entry TEXT NOT NULL,                  -- the tile set's basemaps.json entry (JSON)
  format INTEGER NOT NULL               -- 1: this document's format
);
CREATE TABLE mapglobe_tile_info (       -- a row for each tile in the tile table
  zoom_level INTEGER NOT NULL,
  tile_column INTEGER NOT NULL,
  tile_row INTEGER NOT NULL,
  downloaded INTEGER,                   -- Unix seconds; NULL: not downloaded into this file
  etag TEXT,                            -- the server's ETag, or NULL
  expires INTEGER,                      -- when the server says it is stale (Unix seconds), or NULL
  used INTEGER NOT NULL,                -- the last use (Unix seconds, kept to the day)
  PRIMARY KEY (zoom_level, tile_column, tile_row)
) WITHOUT ROWID;
CREATE INDEX mapglobe_tile_info_used ON mapglobe_tile_info (used);
CREATE TABLE mapglobe_missing (         -- tiles the server does not have
  zoom_level INTEGER NOT NULL,
  tile_column INTEGER NOT NULL,
  tile_row INTEGER NOT NULL,
  checked INTEGER NOT NULL,             -- when the server last said so (Unix seconds)
  PRIMARY KEY (zoom_level, tile_column, tile_row)
) WITHOUT ROWID;
```

- **`entry`** is the tile set's entry as `basemaps.json` gives it, with every field (also
  those MapGlobe does not know), plus `"name"`.
  - When a cache is opened with an entry from `basemaps.json`, that entry wins, and the
    stored one is updated.
  - If the grid differs (`projection`, `top_left`, `resolution_z0`, `matrix_size_z0`,
    `tile_size`), the file is not that tile set's: it is not used, and the store warns.
  - If `url_template` differs, the missing list is cleared.
- **A tile and its info row** are written in the same transaction.
- **`downloaded` is NULL** for tiles that were not downloaded into this file: tiles from
  an MBTiles import or a package made elsewhere. Converted folders get the files'
  modification times instead (section 6).

### 3.3 Files made elsewhere

A GeoPackage without MapGlobe's tables (made in QGIS or GDAL) is read as a package. Its
entry is taken from the GeoPackage's own tables:
- **the tile table:** the entry's `"table"` if given, else the only `tiles` row in
  `gpkg_contents`. With more than one, the entry must name it;
- **`projection`:** `EPSG:n` from the CRS's organization and code;
- **`top_left`:** the matrix set's `min_x` and `max_y`;
- **`tile_size`:** `tile_width` (the tiles must be square);
- **the zooms:** `min_zoom` and `max_zoom` from the `gpkg_tile_matrix` rows;
- **at the coarsest level z:** `resolution_z0 = pixel_x_size * 2^z`, and
  `matrix_size_z0 = matrix_width / 2^z` (a whole number);
- **`extension`:** from the first tile's bytes;
- **`title`:** from `identifier`.

A file whose levels do not halve the resolution is refused. MapGlobe never writes into a
file made elsewhere.

**Heights.** A table whose `data_type` is
`2d-gridded-coverage` is read too: GeoPackage's elevation extension, as GDAL writes it with
16-bit PNG tiles.
- **Its entry** also gets `"encoding": "gpkg_coverage"` and a `"coverage"` object: the
  `datatype`, `scale`, `offset`, `data_null` and `grid_cell_encoding` of its row in
  `gpkg_2d_gridded_coverage_ancillary` (1, 0 and the rest left out when it has none).
- **A tile read from it** comes with the file's scale, offset and `data_null`, and its own
  scale and offset from `gpkg_2d_gridded_tile_ancillary` (1 and 0 when it has no row).
  A height is (value × the tile's scale + its offset) × the file's scale + its offset; a
  value equal to `data_null` is no data, before any scaling. This is GDAL's reading.
- **Absent tiles:** GDAL does not write a tile that is all no data. So a tile that is
  not in the file, inside its bounds (`gpkg_contents`) and zoom levels, is read as
  missing (`Found::missing`): the file has no data there, and the height layer goes on
  to its next source. Outside them it is absent, as in any file.
- **Float coverages** (TIFF tiles) are opened, but the height layer refuses them.

### 3.4 MBTiles

`mapglobe_tiles import` turns an MBTiles file into a package. It is not read directly.
- **Web Mercator raster tiles only:** `png`, `jpg` or `webp`. Vector tiles (`pbf`) are
  refused.
- **The rows are flipped:** MBTiles counts them from the bottom, so `y = 2^z - 1 -
  tile_row`.
- **The entry:** the title, the attribution and the bounds come from the `metadata`
  table (`name`, `attribution`, `bounds`), the zoom levels and the tile size from the
  tiles themselves.

## 4. The rules

Every program that reads or writes store files keeps these rules. Times are whole Unix
seconds, UTC.

- **`cache_days`** (in the entry, optional): how long a downloaded tile may be kept.
  Without it, tiles are kept for good.
  - A cache tile whose `downloaded` is more than `cache_days` days ago has expired. It is
    never shown, and it is downloaded again when it is wanted.
  - Expired tiles are deleted when a writer opens the file, and once a day after that.
  - Tiles with `downloaded` NULL never expire, and neither do packages.
- **Missing tiles:** a 404 or 410 answer is recorded in `mapglobe_missing`. The tile is
  not asked for again for 30 days (`MISSING_DAYS`).
  - Other failures are not recorded: timeouts, 5xx and 429 answers are tried again
    (five attempts with back-off, honouring Retry-After), and are then given up for
    the session.
  - A successful download takes the tile off the list.
  - A 400 from an ArcGIS server, for a tile outside its matrix, can count as missing
    too, kept in memory only (`QtHost::set_bad_request_missing`).
- **Last use:** when a cache tile is read and its `used` is a day or more old, it is set
  to now. The update goes into the writer's batches.
- **The size limit:** `cache_mb` (in the entry, optional; without it there is no limit).
  When a cache's tiles take more than that (the sum of the `tile_data` lengths), the least
  recently used tiles are deleted until 90% of the limit is left. A MB is 1,048,576 bytes,
  as Windows counts file sizes.
- **ETag and Expires** are stored as the server gives them. `expires` comes from
  Cache-Control's `max-age` when it is given, and from the Expires header otherwise.
  Nothing acts on them yet. Refreshing tiles that a server calls stale (with
  If-None-Match) comes later.
- **`offline_allowed`** (in the entry, optional, false by default): whether
  `mapglobe_tiles download` may fetch an area ahead of time into a package. Viewing still
  downloads only what is in view.

## 5. Threads and writing

- **The core decides; the Host runs it.** The core decides what is
  read, written and kept, and has no threads. In Qt, the reads run on the pool threads and
  the writers on their own threads.
- **Readers:** each reading thread has its own connection to each file, since SQLite
  connections are not shared between threads. Packages are opened read-only.
- **One writer per cache file, on its own thread.**
  - The loaders hand it tiles with their info, missing marks and last uses.
  - It writes them in batches: a transaction at most every half second or every 64 items.
  - It also deletes expired tiles and trims the file to its size limit.
  - It creates the file when it writes the first tile, so tile sets that never download
    get no empty files.
    - Two programs may create the same file at once, when both download a tile set's
      first tiles. Each takes the write lock first and then
      looks. The second finds the first one's tables, and opens the file instead.
    - The file stays empty until the commit, and readers pass an empty file by.
  - On shutdown it writes what is queued and checkpoints the WAL.
- **A file that was only read** keeps the `-wal` and `-shm` files that its read-only
  connections made. On shutdown a short read-write connection removes them, when it is the
  last one.
- **The connection settings:**
  - `journal_mode=WAL`, so the views keep reading while tiles are written;
  - `synchronous=NORMAL`;
  - `busy_timeout` 5 s.

  So two programs can share a file.

  The WebAssembly build uses `journal_mode=DELETE` instead. Emscripten gives each
  connection its own copy of a mapped file, so WAL's shared memory would not be shared.
  The browser writes no store files (section 1), but the core's tests run in that build.
- **Linux and macOS: one SQLite per file in a process.** There, two copies of SQLite in
  one process must not open the same file. The cause is POSIX locks: they belong to the
  process, so a close in one copy drops the other copy's locks, and two writers can then
  damage the file. Windows locks per handle, so each copy is safe there.

  `MAPGLOBE_SQLITE` says which SQLite the tile store uses:
  - `bundled`: the amalgamation in `third_party/sqlite`, compiled in. Windows, the browser
    and the C++ libraries use it.
  - `shared`: the same amalgamation as a library of its own, `libmapglobe_sqlite3`, in the
    Python package. Its two modules (`mapglobe._core` and `mapglobe.qt._qt`) both use it,
    so a process has one MapGlobe SQLite. The default when the Python package is built on
    Linux or macOS, and what the wheels have.
  - `python`: the shared SQLite library that Python's `sqlite3` uses. For a program that
    opens MapGlobe's store files with Python's `sqlite3` too. `_sqlite_library.py` finds
    the library (the file that holds the `sqlite3_libversion` that `_sqlite3` calls); the
    build stops when Python has SQLite built in (python.org's macOS installer, uv's
    Pythons) or it is older than 3.37.0, the newest functions MapGlobe calls. When
    imported, the modules import `sqlite3` first, so Python's library is the one loaded,
    and check that they use the same file. A Linux distribution's, Homebrew's and conda's
    Pythons use a shared library.
  - `auto` (the default): `shared` when the Python package is built on Linux or macOS,
    else `bundled`.

- **Packages made by MapGlobe** (`convert`, `import`, `download`) are switched back to
  `journal_mode=DELETE` when they are finished, so they can be copied as one file and read
  from read-only places.

## 6. The tools

`mapglobe_tiles` is a console program with Qt Core and Qt Network:

- `convert`: a tile set's folder into its cache, or into a package for a tile set without
  a URL. The tiles get the files' modification times as `downloaded`. The folder is kept.
- `import`: an MBTiles file into a package (section 3.4).
- `info`: what a store file holds.
- `download`: an area into a package, only where `offline_allowed` is true. It takes the
  area in degrees (`--bbox`, for Web Mercator and EPSG:4326 tile sets) or in the tile
  set's own coordinates (`--bounds`, for any grid). It:
  - makes two requests at a time;
  - tries a failing tile five times, waiting 1, 2, 4 and 8 seconds, or what Retry-After
    asks;
  - records 404s and 410s;
  - refuses areas of more than `--max-tiles` tiles (100,000).

The packages it makes are finished in `journal_mode=DELETE` (section 5).
