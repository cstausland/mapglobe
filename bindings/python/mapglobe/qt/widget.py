"""GlobeWidget over the C++ globe: a thin PySide6 shell.

It turns Qt events into calls on the C++ GlobeView, hands it the QRhi objects of each
frame, and turns GlobeView's callbacks into Qt signals.
"""

import shiboken6
from PySide6.QtCore import QPoint, Qt, Signal
from PySide6.QtGui import QImage
from PySide6.QtWidgets import QRhiWidget, QVBoxLayout, QWidget

from mapglobe._calls import GlobeCalls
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


class QtGlobeCalls(GlobeCalls):
    """The calls that only the Qt globes have: files and folders on this computer, and what
    is asked of the globe as it is drawn."""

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

    def set_user_agent(self, user_agent):
        self.globe.set_user_agent(user_agent)

    def object_at(self, x, y):
        return tuple(self.globe.object_at(x, y))

    def handle_drag_active(self):
        return self.globe.handle_drag_active()

    def set_overlay(self, name, image, corner="bottom-right", margin=8.0):
        """Show a QImage in a corner of the view, at its own size in device pixels."""
        width, height, rgba = image_to_rgba(image)
        self.globe.set_overlay_rgba(name, width, height, rgba, corner, margin)

    def graphics_info(self):
        return self.globe.graphics_info()

    def status_text(self):
        return self.globe.status_text()

    def is_loading(self):
        """Whether tiles are still being read, downloaded or uploaded."""
        return self.globe.is_loading()

    def is_busy(self):
        """Tiles, or symbol, label and icon images, or (with terrain) heights, or (lit)
        the atmosphere's tables, still on their way, or what lies on the terrain still
        to be put on it."""
        return self.globe.is_busy()

    def load_heights(self, tiles_dir="", heights_file=""):
        """Take the height sources from heights_file, or else from tiles_dir/heights.json,
        or else the bundled heights.json; their store files are in tiles_dir/heights.
        Returns their names, the most detailed first. RuntimeError for a file that cannot
        be read, or is not a heights.json."""
        return self.globe.load_heights(tiles_dir, heights_file)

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


class GlobeWidget(QWidget, QtGlobeCalls):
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
