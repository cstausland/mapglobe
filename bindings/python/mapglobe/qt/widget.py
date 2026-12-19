"""GlobeWidget over the C++ globe: a thin PySide6 shell.

It turns Qt events into calls on the C++ GlobeView, hands it the QRhi objects of each
frame, and turns GlobeView's callbacks into Qt signals.
"""

import shiboken6
from PySide6.QtCore import QPoint, Qt, Signal
from PySide6.QtGui import QImage
from PySide6.QtWidgets import QRhiWidget, QVBoxLayout, QWidget

from mapglobe.qt import _qt as core

KEY_NAMES = {
    Qt.Key.Key_Left: "Left", Qt.Key.Key_Right: "Right", Qt.Key.Key_Up: "Up",
    Qt.Key.Key_Down: "Down", Qt.Key.Key_Plus: "Plus", Qt.Key.Key_Equal: "Plus",
    Qt.Key.Key_Minus: "Minus", Qt.Key.Key_PageUp: "PageUp", Qt.Key.Key_PageDown: "PageDown",
    Qt.Key.Key_N: "N", Qt.Key.Key_U: "U", Qt.Key.Key_R: "R", Qt.Key.Key_L: "L",
    Qt.Key.Key_T: "T", Qt.Key.Key_Escape: "Escape",
}

POINTER_SHAPES = {"move": Qt.CursorShape.SizeAllCursor,
                  "point": Qt.CursorShape.PointingHandCursor,
                  "cross": Qt.CursorShape.CrossCursor}


def address(qt_object):
    """The C++ address of a PySide6 object, for GlobeView (valid for the call only)."""
    return shiboken6.getCppPointer(qt_object)[0]


def qt_button(button):
    if button == Qt.MouseButton.LeftButton:
        return core.BUTTON_LEFT
    if button == Qt.MouseButton.RightButton:
        return core.BUTTON_RIGHT
    if button == Qt.MouseButton.MiddleButton:
        return core.BUTTON_MIDDLE
    return 0


def qt_modifiers(modifiers):
    result = 0
    if modifiers & Qt.KeyboardModifier.ShiftModifier:
        result |= core.MOD_SHIFT
    if modifiers & Qt.KeyboardModifier.ControlModifier:
        result |= core.MOD_CTRL
    if modifiers & Qt.KeyboardModifier.AltModifier:
        result |= core.MOD_ALT
    return result


def qt_modifier_flags(modifiers):
    """MOD_* -> Qt keyboard modifier flags as an int (as MapWidget sends them)."""
    flags = 0
    if modifiers & core.MOD_SHIFT:
        flags |= Qt.KeyboardModifier.ShiftModifier.value
    if modifiers & core.MOD_CTRL:
        flags |= Qt.KeyboardModifier.ControlModifier.value
    if modifiers & core.MOD_ALT:
        flags |= Qt.KeyboardModifier.AltModifier.value
    return int(flags)


def image_to_rgba(image):
    """QImage -> (width, height, RGBA bytes, top row first)."""
    image = image.convertToFormat(QImage.Format.Format_RGBA8888)
    width = image.width()
    height = image.height()
    line = image.bytesPerLine()
    data = bytes(image.constBits())[:line * height]
    if line != width * 4:
        data = b"".join(data[y * line:y * line + width * 4] for y in range(height))
    return width, height, data


format_lon_lat = core.format_lon_lat


class GlobeView(QRhiWidget):
    """The GPU view: hands the C++ GlobeView its frames and events. Owner: GlobeWidget,
    whose `view` it is."""

    def __init__(self, owner):
        super().__init__(owner)
        self.owner = owner
        self.setSampleCount(4)
        self.setMouseTracking(True)
        self.setFocusPolicy(Qt.FocusPolicy.StrongFocus)

    @property
    def frame_ms(self):
        return self.owner.globe.graphics_info()["frame_ms"]

    @property
    def frame_count(self):
        return self.owner.globe.graphics_info()["frames"]

    def initialize(self, cb):
        self.owner.globe.set_device_pixel_ratio(self.devicePixelRatioF())
        self.owner.globe.initialize(address(self.rhi()), address(self.renderTarget()),
                                    self.sampleCount(), self.width(), self.height())

    def render(self, cb):
        self.owner.globe.render(address(cb), address(self.renderTarget()))

    def releaseResources(self):
        self.owner.globe.release_resources()

    def mousePressEvent(self, event):
        button = qt_button(event.button())
        modifiers = qt_modifiers(event.modifiers())
        position = event.position()
        taken = self.owner.globe.press(position.x(), position.y(), button, modifiers)
        if not taken and button == core.BUTTON_LEFT and modifiers == 0:
            self.setCursor(Qt.CursorShape.ClosedHandCursor)

    def mouseMoveEvent(self, event):
        position = event.position()
        self.owner.globe.move(position.x(), position.y())

    def mouseReleaseEvent(self, event):
        position = event.position()
        self.owner.globe.release(position.x(), position.y(), qt_button(event.button()),
                                 qt_modifiers(event.modifiers()))
        self.show_shape(self.owner.globe.pointer_shape())

    def show_shape(self, shape):
        cursor = POINTER_SHAPES.get(shape)
        if cursor is None:
            self.unsetCursor()
        else:
            self.setCursor(cursor)

    def mouseDoubleClickEvent(self, event):
        position = event.position()
        self.owner.globe.double_click(position.x(), position.y(), qt_button(event.button()),
                                      qt_modifiers(event.modifiers()))

    def wheelEvent(self, event):
        delta = event.angleDelta().y()
        if delta == 0:
            delta = event.angleDelta().x()
        position = event.position()
        self.owner.globe.wheel(position.x(), position.y(), float(delta),
                               qt_modifiers(event.modifiers()))
        event.accept()

    def keyPressEvent(self, event):
        name = KEY_NAMES.get(event.key(), "")
        if name and self.owner.globe.key(name, qt_modifiers(event.modifiers())):
            event.accept()
            return
        super().keyPressEvent(event)

    def leaveEvent(self, event):
        self.owner.globe.leave()
        super().leaveEvent(event)


class _Events(core.GlobeViewListener):
    """The C++ GlobeView's callbacks as the widget's signals."""

    def __init__(self, widget):
        super().__init__()
        self.widget = widget

    def update_requested(self):
        self.widget.view.update()

    def status_changed(self, text):
        self.widget.statusChanged.emit(text)

    def view_changed(self):
        self.widget.viewChanged.emit()

    def context_menu_requested(self, object_id, lon, lat, x, y):
        position = self.widget.view.mapToGlobal(QPoint(int(x), int(y)))
        self.widget.contextMenuRequested.emit(object_id, lon, lat, position)

    def double_clicked(self, object_id, lon, lat, modifiers):
        self.widget.doubleClicked.emit(object_id, lon, lat, qt_modifier_flags(modifiers))

    def empty_clicked(self, lon, lat):
        self.widget.emptyClicked.emit(lon, lat)

    def object_hovered(self, object_id):
        self.widget.objectHovered.emit(object_id)

    def object_clicked(self, object_id):
        self.widget.objectClicked.emit(object_id)

    def point_hovered(self, object_id, index):
        self.widget.pointHovered.emit(object_id, index)

    def point_clicked(self, object_id, index, lon, lat):
        self.widget.pointClicked.emit(object_id, index, lon, lat)

    def handle_dragged(self, handle_id, lon, lat):
        self.widget.handleDragged.emit(handle_id, lon, lat)

    def handle_released(self, handle_id, lon, lat):
        self.widget.handleReleased.emit(handle_id, lon, lat)

    def handle_clicked(self, handle_id):
        self.widget.handleClicked.emit(handle_id)

    def handle_drag_refused(self, handle_id):
        self.widget.handleDragRefused.emit(handle_id)

    def ruler_changed(self):
        self.widget.rulerChanged.emit()

    def ruler_enabled_changed(self, on):
        self.widget.rulerEnabledChanged.emit(on)

    def pointer_shape(self, shape):
        self.widget.view.show_shape(shape)


class _TileSetInfo:
    def __init__(self, title):
        self.title = title


class GlobeCalls:
    """The globe's calls, GlobeWidget's and OffscreenGlobe's alike: each goes to the C++
    GlobeView, self.globe."""

    # ------------------------------------------------------------- setup

    @property
    def notice(self):
        return self.globe.notice()

    @property
    def tile_sets(self):
        """name -> (an object with the tile set's title, ""), for the loaded tile sets the
        globe can show."""
        return {name: (_TileSetInfo(self.globe.tile_set_title(name)), "")
                for name in self.globe.available_tile_sets()}

    def load_basemaps(self, tiles_dir):
        return self.globe.load_basemaps(tiles_dir)

    def available_tile_sets(self):
        return self.globe.available_tile_sets()

    def set_layers(self, names):
        self.globe.set_layers(list(names))

    def layer_names(self):
        return self.globe.layer_names()

    def set_layer_visible(self, name, on):
        self.globe.set_layer_visible(name, on)

    def set_layer_opacity(self, name, opacity):
        self.globe.set_layer_opacity(name, opacity)

    def set_layer_shading(self, name, shading):
        """How strongly the terrain's relief shades a layer in the lit look: 1 (the
        default) fully, 0 not at all, for maps with relief painted in (ValueError outside
        0..1). Day and night shade it either way."""
        self.globe.set_layer_shading(name, shading)

    def set_pole_feather(self, degrees):
        self.globe.set_pole_feather(degrees)

    def set_user_agent(self, user_agent):
        self.globe.set_user_agent(user_agent)

    # ------------------------------------------------------------- lines and points

    def add_lines(self, name, lons, lats, starts=None, colour="#000000", width=1.0, dash=0.0,
                  gap=0.0, height=0.0, densify=0.1):
        self.globe.add_lines(name, lons, lats, [0] if starts is None else starts, colour,
                             width, dash, gap, height, densify)

    def remove_lines(self, name):
        self.globe.remove_lines(name)

    def set_lines_visible(self, name, on):
        self.globe.set_lines_visible(name, on)

    def add_points(self, name, lons, lats, heights=0.0, colour="#ff0000", size=6.0,
                   outline_colour="#ffffff", outline_width=1.0):
        if isinstance(heights, (int, float)):
            heights = [float(heights)]
        self.globe.add_points(name, lons, lats, heights, colour, size, outline_colour,
                              outline_width)

    def remove_points(self, name):
        self.globe.remove_points(name)

    def set_points_visible(self, name, on):
        self.globe.set_points_visible(name, on)

    def set_coastlines(self, on, colour="#c0304050", width=1.0):
        self.globe.set_coastlines(on, colour, width)

    def set_graticule(self, on):
        self.globe.set_graticule(on)

    # ------------------------------------------------------------- objects

    def add_object(self, item, object_id):
        """Add or replace an object: a PointSetItem, LabelItem, ShapeItem, MeshItem,
        SphereItem, ConeItem, ImageItem, GridItem, ModelItem or Grid3DItem (from mapglobe).
        ValueError for an item whose fields were changed to values its constructor
        refuses."""
        self.globe.add_object(item, object_id)

    def remove_object_id(self, object_id):
        self.globe.remove_object_id(object_id)

    def set_object_visible(self, object_id, on):
        self.globe.set_object_visible(object_id, on)

    def set_object_z(self, object_id, z):
        self.globe.set_object_z(object_id, z)

    def set_object_highlighted(self, object_id, on):
        self.globe.set_object_highlighted(object_id, on)

    def set_object_pose(self, object_id, lon, lat, alt=0.0, heading=0.0, pitch=0.0, roll=0.0):
        """Move a ModelItem, SphereItem, ConeItem or LabelItem to a new place and turn it
        (a cone's heading and pitch are its azimuth and elevation; a label only moves),
        without building it again: cheap enough to do for many objects at each tick of a
        playback. alt counts as the item's altitude_mode says. ValueError for an unknown
        id, another kind of object, or a value that is not a number."""
        self.globe.set_object_pose(object_id, lon, lat, alt, heading, pitch, roll)

    def set_object_poses(self, object_ids, lons, lats, alts=None, headings=None, pitches=None,
                         rolls=None):
        """set_object_pose for many objects in one call: a list of ids and arrays (NumPy or
        lists) of one value for each; those left out are 0. None moves if one is
        refused."""
        self.globe.set_object_poses(list(object_ids), lons, lats, alts, headings, pitches, rolls)

    def set_object_range(self, object_id, start, end):
        """Show a ShapeItem with measures from the measure `start` to `end` (either may be
        infinite): its line, and its wall, are cut there, between points too, without
        building it again: cheap enough for a track drawn up to the moment shown at each
        tick of a playback. ValueError for an unknown id, an object without measures, or a
        value that is not a number."""
        self.globe.set_object_range(object_id, start, end)

    def set_object_ranges(self, object_ids, starts, ends):
        """set_object_range for many objects in one call: a list of ids and arrays (NumPy or
        lists) of one value for each. None changes if one is refused."""
        self.globe.set_object_ranges(list(object_ids), starts, ends)

    def set_object_transform(self, object_id, rotation=None, translation=None):
        """Move a ShapeItem or a MeshItem wholly in the air as a whole, without building it
        again: its points p (where they would be drawn without this) are drawn at rotation @
        p + translation, in ECEF (rotation: 3 rows of 3 numbers, the identity if left out;
        translation: metres, 0 if left out). An orbit drawn in an inertial frame is its
        points turned about the Earth's axis at each tick. With neither, the object is back
        where its points are. The item keeps the transform when it is made again.
        ValueError for an unknown id, another kind of object, an item on the ground or with
        heights from it or a wall down to it, or a rotation that is not one (within
        1e-6)."""
        self.globe.set_object_transform(object_id, rotation, translation)

    def set_object_transforms(self, object_ids, rotations, translations=None):
        """set_object_transform for many objects in one call: a list of ids, rotations as
        an (n, 3, 3) array and translations as an (n, 3) array (NumPy or lists; 0 if left
        out). None moves if one is refused."""
        self.globe.set_object_transforms(list(object_ids), rotations, translations)

    def set_segments(self, object_id, starts, ends, colours, width=2.0):
        """Add or replace an object of straight segments (lines of sight, links): from
        starts[i] to ends[i], each (lon, lat, height above the ellipsoid) in (n, 3) arrays
        (NumPy or lists), in colours[i] (a list of one colour for each segment, or one colour
        for all), width pixels across. Cheap enough to give again at each tick of a playback.
        ValueError for counts that do not match, ends that are not numbers or a latitude
        beyond -90 to 90, or a width not above 0."""
        self.globe.set_segments(object_id, starts, ends, colours, width)

    def set_object_points(self, object_id, lons, lats, alts=None):
        """Give a PointSetItem's points anew (arrays, NumPy or lists; as many as wanted; alt
        0 if left out), the rest of the item as it was: cheaper than adding it again at each
        tick. ValueError for an unknown id, another kind of object, counts that do not
        match, or values that are not numbers."""
        self.globe.set_object_points(object_id, lons, lats, alts)

    def set_grid_values(self, object_id, levels):
        """Give a GridItem's levels anew (rows x cols: a 2D array or a list of rows; NaN or
        None: no level), the rest of the item as it was: only the levels are replaced, so it
        is much cheaper than adding the grid again (coverage that changes with time).
        ValueError for an unknown id, another kind of object, or levels that are not rows x
        cols."""
        self.globe.set_grid_values(object_id, levels)

    def object_ids(self):
        return self.globe.object_ids()

    def object_at(self, x, y):
        return tuple(self.globe.object_at(x, y))

    def set_tile_download_enabled(self, on):
        self.globe.set_tile_download_enabled(on)

    def tile_download_enabled(self):
        return self.globe.tile_download_enabled()

    # ------------------------------------------------------------- editing

    def set_handles(self, handles):
        self.globe.set_handles([tuple(h) for h in handles])

    def set_selected_handle(self, handle_id):
        self.globe.set_selected_handle(handle_id)

    def set_fixed_handles(self, handle_ids):
        self.globe.set_fixed_handles(list(handle_ids))

    def move_handle(self, handle_id, lon, lat):
        self.globe.move_handle(handle_id, lon, lat)

    def clear_handles(self):
        self.globe.clear_handles()

    def handle_ids(self):
        return self.globe.handle_ids()

    def handle_drag_active(self):
        return self.globe.handle_drag_active()

    def cancel_handle_drag(self):
        self.globe.cancel_handle_drag()

    def set_handle_guides(self, lines):
        self.globe.set_handle_guides([(list(lons), list(lats)) for lons, lats in lines])

    def set_ruler_enabled(self, enabled):
        self.globe.set_ruler_enabled(bool(enabled))

    def ruler_enabled(self):
        return self.globe.ruler_enabled()

    def set_ruler(self, lon1, lat1, lon2, lat2, measuring=False):
        self.globe.set_ruler(lon1, lat1, lon2, lat2, measuring)

    def start_ruler(self, lon, lat):
        self.globe.start_ruler(lon, lat)

    def clear_ruler(self):
        self.globe.clear_ruler()

    def ruler(self):
        return self.globe.ruler()

    def ruler_measuring(self):
        return self.globe.ruler_measuring()

    def ruler_escape(self):
        self.globe.ruler_escape()

    # ------------------------------------------------------------- overlays

    def set_overlay(self, name, image, corner="bottom-right", margin=8.0):
        """Show a QImage in a corner of the view, at its own size in device pixels."""
        width, height, rgba = image_to_rgba(image)
        self.globe.set_overlay_rgba(name, width, height, rgba, corner, margin)

    def remove_overlay(self, name):
        self.globe.remove_overlay(name)

    def set_attribution_overlay(self, on):
        self.attribution_overlay = on
        self.globe.set_attribution_overlay(on)

    def attribution(self):
        return self.globe.attribution()

    # ------------------------------------------------------------- the view

    def center_on(self, lon, lat):
        self.globe.center_on(lon, lat)

    def set_sky(self, on, zenith=None, horizon=None, height_scale=None):
        self.globe.set_sky(on, zenith, horizon, height_scale)

    def graphics_info(self):
        return self.globe.graphics_info()

    def fly_to(self, lon, lat, range_m, heading=0.0, tilt=0.0, duration=-1.0):
        self.globe.fly_to(lon, lat, range_m, heading, tilt, duration)

    def zoom_to_bbox(self, west, south, east, north):
        self.globe.zoom_to_bbox(west, south, east, north)

    def follow_object(self, object_id, range_m=None, heading=None, tilt=None, turn=False,
                      duration=-1.0):
        """The camera follows a model, a sphere, a cone or a label: at each frame it looks
        at the object's origin from range_m metres with heading and tilt (degrees; tilt 0
        looks straight down), from where the object is then. None: as the camera sees the
        object now. turn: the heading counts from the object's own heading (a cone's
        azimuth), so the view turns as it does; else from north. Orbiting and zooming go
        round the object; panning, looking around, the arrow keys, a fly-to (a double
        click, the N, U and R keys), apply_view_state, Escape and removing the object end
        it. duration: of the way there, as fly_to's (< 0 chooses one; 0 jumps). ValueError
        for an unknown id, an object without a pose, a range not above 0, or a tilt
        outside 0 to 175."""
        self.globe.follow_object(object_id, range_m, heading, tilt, turn, duration)

    def stop_following(self):
        """Stop following: the camera stays where it is."""
        self.globe.stop_following()

    def followed_object(self):
        """The id of the object the camera follows, or ""."""
        return self.globe.followed_object()

    def view_state(self):
        return self.globe.view_state()

    def apply_view_state(self, state):
        self.globe.apply_view_state(dict(state))

    def set_stars(self, on, brightness=None):
        """The stars behind the globe, off by default: the bundled Yale Bright Star
        Catalogue (or set_star_catalogue's), drawn where the sky is dark, everywhere with
        the sky off. brightness: 1 as their magnitudes say, more to show fainter ones;
        None keeps it (ValueError outside 0..100)."""
        self.globe.set_stars(on, brightness)

    def stars(self):
        return self.globe.stars()

    def star_brightness(self):
        return self.globe.star_brightness()

    def set_star_catalogue(self, catalogue):
        """Draw these stars (a StarCatalogue, from star_catalogue()) in place of the
        bundled ones."""
        self.globe.set_star_catalogue(catalogue)

    def set_time(self, unix_seconds=None):
        """The time the sun and the stars are placed for: unix seconds, UTC. None (the
        default) follows the clock."""
        self.globe.set_time(unix_seconds)

    def time(self):
        """set_time's time, or None while the view follows the clock."""
        return self.globe.time()

    def set_lighting(self, on):
        """The lit look (off by default: the flat look, exact colours as on the 2D map):
        the sun's light and the sky's on the ground and on lit meshes, in the air's
        colours, day and night, the hills shaded; the sky through the air, from the ground
        and from space, with the sun's disc; far ground and objects hazed by the air in
        front of them; at night the stars come out. Lines, points and labels keep their
        colours."""
        self.globe.set_lighting(on)

    def lighting(self):
        return self.globe.lighting()

    def set_night_brightness(self, brightness):
        """How bright the night side is in the lit look, as its colours look: 0 black,
        1 as by day (default 0.35; ValueError outside 0..1)."""
        self.globe.set_night_brightness(brightness)

    def night_brightness(self):
        return self.globe.night_brightness()

    def set_sun_follows_camera(self, on):
        """The sun stands behind the viewer, over the left shoulder, so the side in view
        is lit, whatever the time (off by default)."""
        self.globe.set_sun_follows_camera(on)

    def sun_follows_camera(self):
        return self.globe.sun_follows_camera()

    def set_shadows(self, on):
        """The sun's shadows in the lit look (on by default): cast by the terrain and by
        opaque meshes in view, on the ground and on lit meshes, out to the shadow
        distance."""
        self.globe.set_shadows(on)

    def shadows(self):
        return self.globe.shadows()

    def set_shadow_distance(self, metres):
        """The view depth where shadows end, in metres; 0 (the default) chooses it from
        the height above the ground: 40 times that, from 5 km to 200 km (ValueError below
        0)."""
        self.globe.set_shadow_distance(metres)

    def shadow_distance(self):
        return self.globe.shadow_distance()

    def set_double_click_zoom(self, on):
        self.globe.set_double_click_zoom(on)

    def set_inertia(self, on):
        self.globe.set_inertia(on)

    def set_keep_north(self, on):
        self.globe.set_keep_north(on)

    def keep_north(self):
        return self.globe.keep_north()

    def status_text(self):
        return self.globe.status_text()

    # ------------------------------------------------------------- loading, terrain, depth

    def is_loading(self):
        """Whether tiles are still being read, downloaded or uploaded."""
        return self.globe.is_loading()

    def is_busy(self):
        """Tiles, or symbol, label and icon images, or (with terrain) heights, or (lit)
        the atmosphere's tables, still on their way, or what lies on the terrain still
        to be put on it."""
        return self.globe.is_busy()

    def set_terrain(self, on):
        """Terrain (off by default): the ground takes its heights from the height sources
        (by default the bundled heights.json: AWS's Terrarium tiles, downloaded as they
        are needed, and kept in the tiles folder's heights/ when there is one). Lines,
        fills and points on the ground lie on it, and objects' heights count as their
        altitude_mode says. The camera stays above it, and the cursor, clicks and picking
        are on it."""
        self.globe.set_terrain(on)

    def terrain(self):
        return self.globe.terrain()

    def load_heights(self, tiles_dir="", heights_file=""):
        """Take the height sources from heights_file, or else from tiles_dir/heights.json,
        or else the bundled heights.json; their store files are in tiles_dir/heights.
        Returns their names, the most detailed first. RuntimeError for a file that cannot
        be read, or is not a heights.json."""
        return self.globe.load_heights(tiles_dir, heights_file)

    def set_height_sources(self, sources, root=""):
        """An application's own height sources, the most detailed first: HeightSource
        objects from mapglobe.heights (read_sources, bundled_sources, package_source), or
        paths of store files (a GeoPackage of heights, such as GDAL makes); root: the
        folder of their store files ("" for none). ValueError for two of one name."""
        self.globe.set_height_sources(sources, root)

    def height_sources(self):
        return self.globe.height_sources()

    def set_vertical_exaggeration(self, factor):
        """Heights drawn factor times as high above sea level, the terrain's and the
        objects' alike (1, the default, is the natural height). The cursor's height and
        the objects' own heights stay true. ValueError for 0 or less."""
        self.globe.set_vertical_exaggeration(factor)

    def vertical_exaggeration(self):
        return self.globe.vertical_exaggeration()

    def set_field_of_view(self, degrees):
        """The camera's field of view: the angle from the top of the view to its bottom,
        in degrees (40 by default); the width follows from the view's shape. The camera
        stays where it is: a smaller angle magnifies, a larger one shows more round the
        same middle. A setting for the application to keep, not part of view_state.
        ValueError outside 0.01 to 120."""
        self.globe.set_field_of_view(degrees)

    def field_of_view(self):
        return self.globe.field_of_view()

    def set_camera_pose(self, eye, forward, up):
        """Place the camera from outside: the eye (ECEF metres, x, y, z) looking along
        forward, with up the picture's up (ECEF; made square to forward). It may roll, look
        anywhere and stand anywhere; it is kept as given until the mouse, the keys or a call
        move the camera, and the first such move drops the roll. ValueError for values
        that are not numbers, a forward of no length, or an up along it."""
        self.globe.set_camera_pose(eye, forward, up)

    def camera_pose(self):
        """{"eye": (x, y, z), "forward": (x, y, z), "up": (x, y, z)} in ECEF."""
        return self.globe.camera_pose()

    def set_camera_input(self, on):
        """Off: the mouse, the wheel and the keys leave the camera to the application
        (clicks, double clicks, hovering and the context menu still come)."""
        self.globe.set_camera_input(on)

    def camera_input(self):
        return self.globe.camera_input()

    def set_max_distance(self, metres):
        """How far from the Earth's centre the user may take the camera: 8 Earth radii by
        default, from 2 Earth radii to 1e10 m (ValueError outside)."""
        self.globe.set_max_distance(metres)

    def max_distance(self):
        return self.globe.max_distance()

    def set_star_rotation(self, j2000_to_ecef):
        """The rotation (3 x 3, rows) from J2000 directions to ECEF the stars are drawn
        with: an application's own for the time, or None for MapGlobe's (precession and the
        sidereal time). ValueError for a matrix that is not a rotation."""
        if j2000_to_ecef is not None:
            j2000_to_ecef = [[float(v) for v in row] for row in j2000_to_ecef]
        self.globe.set_star_rotation(j2000_to_ecef)

    def set_depth_slicing(self, mode, max_ratio):
        """DEPTH_RANGE or DEPTH_CLEAR (mapglobe.qt._qt), and the largest far / near
        of a slice with the whole depth range."""
        self.globe.set_depth_slicing(mode, max_ratio)

    def set_tile_edges(self, on):
        self.globe.set_tile_edges(on)

    def stats(self):
        """The last frame's statistics: tiles, draws, slices, near, far, textures ..."""
        return self.globe.stats()

    def shutdown(self):
        """Stop the downloads and the decoding."""
        self.globe.shutdown()


class GlobeWidget(QWidget, GlobeCalls):
    """A 3D globe with tiled imagery, terrain, objects, light and stars."""

    # Signals named as a 2D map widget's often are, so that one can stand in for the other.
    statusChanged = Signal(str)
    viewChanged = Signal()
    doubleClicked = Signal(str, float, float, int)
    contextMenuRequested = Signal(str, float, float, QPoint)
    objectHovered = Signal(str)
    objectClicked = Signal(str)
    emptyClicked = Signal(float, float)
    pointHovered = Signal(str, int)
    pointClicked = Signal(str, int, float, float)
    handleDragged = Signal(str, float, float)
    handleReleased = Signal(str, float, float)
    handleClicked = Signal(str)
    handleDragRefused = Signal(str)
    rulerChanged = Signal()
    rulerEnabledChanged = Signal(bool)

    def __init__(self, tiles_dir="", tile_set_name="", parent=None, api=""):
        """The bundled Natural Earth base layer is always available and shown at the
        bottom. tiles_dir: a folder with a basemaps.json; its tile set `tile_set_name` (or
        the first one the globe can show) is shown on top. api: "" (Qt's default),
        "OpenGL", "Direct3D11", "Direct3D12", "Vulkan" or "Metal"."""
        super().__init__(parent)
        self.globe = core.GlobeView(tiles_dir or "", tile_set_name or "")
        self.view = GlobeView(self)
        if api:
            self.view.setApi(getattr(QRhiWidget.Api, api))
        layout = QVBoxLayout(self)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.addWidget(self.view)
        self.events = _Events(self)
        self.globe.set_listener(self.events)
        self.globe.set_device_pixel_ratio(self.devicePixelRatioF())
        # When the GPU view goes, its GPU resources go too, while the window's QRhi is still
        # there, and late callbacks (images still arriving) no longer reach the widget.
        globe = self.globe

        def detach():
            globe.set_listener(None)
            globe.shutdown()
            globe.release_resources()
        self.view.destroyed.connect(detach)
        self.attribution_overlay = False

    # ------------------------------------------------------------- the widget's own

    def closeEvent(self, event):
        self.globe.shutdown()
        super().closeEvent(event)

    def render_image(self):
        """The current view as a QImage (renders a frame; tiles may still be loading)."""
        return self.view.grabFramebuffer()

    def save_image(self, path):
        return self.render_image().save(path)
