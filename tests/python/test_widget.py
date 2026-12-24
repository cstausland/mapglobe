"""Widget tests of mapglobe.qt's GlobeWidget. The package is looked for in
build/msvc/python (the C++ build), in MAPGLOBE_PYTHON_PATH, or where it is installed;
without it the tests are skipped.

The widgets are shown off the screen. Events are Qt events sent to the GPU view, so each
test goes through the widget, its event handling, the globe and back out as signals.
Run: py -3.14 -m unittest discover -s tests/python"""

import json
import math
import os
import sqlite3
import struct
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PACKAGE_PATH = os.environ.get("MAPGLOBE_PYTHON_PATH",
                              os.path.join(HERE, "build", "msvc", "python"))

from PySide6.QtCore import QEvent, QPointF, Qt, QThread  # noqa: E402
from PySide6.QtGui import QColor, QImage, QKeyEvent, QMouseEvent  # noqa: E402
from PySide6.QtWidgets import QApplication  # noqa: E402

try:
    sys.path.insert(0, PACKAGE_PATH)
    import mapglobe.qt as cpp_impl  # noqa: E402
except ImportError:
    cpp_impl = None

app = QApplication.instance() or QApplication([])

WIDTH = 800
HEIGHT = 600
CENTRE = (WIDTH / 2, HEIGHT / 2)
VIEW = {"lon": 16.0, "lat": 69.0, "height": 400000.0, "heading": 0.0, "tilt": 0.0}


def is_loading(globe):
    return globe.is_loading()


def mouse(globe, kind, x, y, button=Qt.MouseButton.NoButton,
          modifiers=Qt.KeyboardModifier.NoModifier):
    point = QPointF(x, y)
    buttons = button if kind != QEvent.Type.MouseButtonRelease else Qt.MouseButton.NoButton
    event = QMouseEvent(kind, point, globe.view.mapToGlobal(point), button, buttons, modifiers)
    QApplication.sendEvent(globe.view, event)


def click(globe, x, y, button=Qt.MouseButton.LeftButton):
    mouse(globe, QEvent.Type.MouseButtonPress, x, y, button)
    mouse(globe, QEvent.Type.MouseButtonRelease, x, y, button)


def key(globe, qt_key):
    QApplication.sendEvent(globe.view, QKeyEvent(QEvent.Type.KeyPress, qt_key,
                                                 Qt.KeyboardModifier.NoModifier))


class Recorder:
    """Collects a signal's arguments."""

    def __init__(self, signal):
        self.calls = []
        signal.connect(self.record)

    def record(self, *args):
        self.calls.append(args)


class WidgetChecks:
    """The tests; `impl` is the package (mapglobe.qt)."""

    impl = None

    def setUp(self):
        if self.impl is None:
            self.skipTest("the package mapglobe.qt is not built")
        self.globe = self.impl.GlobeWidget()
        self.globe.setAttribute(Qt.WidgetAttribute.WA_DontShowOnScreen)
        self.globe.resize(WIDTH, HEIGHT)
        self.globe.show()
        self.globe.apply_view_state(VIEW)

    def tearDown(self):
        if self.impl is not None:
            self.globe.close()
            self.globe.deleteLater()
            app.processEvents()

    def settle(self):
        """Draw until every tile and image is in, then a few frames more."""
        image = self.globe.render_image()
        for _ in range(400):
            if not is_loading(self.globe):
                break
            app.processEvents()
            QThread.msleep(5)
            image = self.globe.render_image()
        for _ in range(3):
            app.processEvents()
            image = self.globe.render_image()
        return image

    # ------------------------------------------------------------- drawing

    def test_draws_the_globe_and_reports_its_status(self):
        status = Recorder(self.globe.statusChanged)
        image = self.settle()
        ratio = image.width() / WIDTH
        self.assertEqual(image.height(), round(HEIGHT * ratio))
        centre = image.pixelColor(image.width() // 2, image.height() // 2)
        self.assertGreater(centre.blue(), 60)                  # the sea off Norway, lit
        self.assertTrue(status.calls)
        self.assertIn("eye 400 km", status.calls[-1][0])

    def test_overlay_in_its_corner(self):
        overlay = QImage(40, 30, QImage.Format.Format_ARGB32_Premultiplied)
        overlay.fill(QColor(255, 0, 0))
        self.globe.set_overlay("legend", overlay, "top-left", 0.0)
        image = self.settle()
        self.assertEqual(image.pixelColor(5, 5).name(), "#ff0000")
        self.globe.remove_overlay("legend")
        image = self.settle()
        self.assertNotEqual(image.pixelColor(5, 5).name(), "#ff0000")
        # Given anew at each frame, as a sensor's frame: the latest drawn every time (four
        # atlas pages hold 48 of these; each took a new place before)
        offscreen = cpp_impl.OffscreenGlobe(160, 120, 1.0)
        self.assertTrue(offscreen.is_valid(), offscreen.error())
        frame = QImage(600, 500, QImage.Format.Format_ARGB32_Premultiplied)
        for tick in range(100):
            colour = (255, 0, 0) if tick % 2 else (0, 0, 255)
            frame.fill(QColor(*colour))
            offscreen.set_overlay("camera", frame, "top-left", 0.0)
            rgba, _ = offscreen.render(False)
            self.assertEqual(tuple(int(c) for c in rgba[5, 5, :3]), colour, f"tick {tick}")
        offscreen.shutdown()

    # ------------------------------------------------------------- the view

    def test_view_state_round_trip(self):
        state = {"lon": 10.0, "lat": 50.0, "height": 1.0e6, "heading": 30.0, "tilt": 20.0}
        self.globe.apply_view_state(state)
        got = self.globe.view_state()
        for name in state:
            self.assertAlmostEqual(got[name], state[name], places=6)
        self.assertFalse(got["lit"])

    def test_field_of_view(self):
        changed = Recorder(self.globe.viewChanged)
        self.assertEqual(self.globe.field_of_view(), 40.0)
        lon, lat = VIEW["lon"], VIEW["lat"]
        self.globe.add_object(self.impl.ShapeItem(
            [[[lon - 2.0, lat + 0.5], [lon + 2.0, lat + 0.5]]], colour="#ff0000", width=6.0),
            "line")

        def above_middle():
            """How far above the middle the red line is drawn, in logical pixels."""
            image = self.settle()
            x = image.width() // 2
            rows = [y for y in range(image.height())
                    if image.pixelColor(x, y).name() == "#ff0000"]
            self.assertTrue(rows)
            return (image.height() / 2 - sum(rows) / len(rows)) * WIDTH / image.width()

        at_40 = above_middle()
        before = self.globe.view_state()
        self.globe.set_field_of_view(20.0)
        self.assertEqual(self.globe.field_of_view(), 20.0)
        self.assertTrue(changed.calls)
        # The camera stays where it is, and a smaller angle magnifies
        self.assertEqual(self.globe.view_state(), before)
        magnified = math.tan(math.radians(20.0)) / math.tan(math.radians(10.0))
        self.assertAlmostEqual(above_middle() / at_40, magnified, delta=0.03)
        # A setting, not part of the view
        self.assertNotIn("field_of_view", before)
        self.globe.apply_view_state({"lon": 10.0, "lat": 50.0, "height": 1.0e6})
        self.assertEqual(self.globe.field_of_view(), 20.0)
        for wrong in (0.005, 121.0, math.nan):
            with self.assertRaises(ValueError):
                self.globe.set_field_of_view(wrong)
        self.assertEqual(self.globe.field_of_view(), 20.0)

    def test_camera_pose(self):
        lon, lat = VIEW["lon"], VIEW["lat"]
        self.globe.add_object(self.impl.ShapeItem(
            [[[lon - 2.0, lat], [lon + 2.0, lat]]], colour="#ff0000", width=6.0), "line")

        def red_extent():
            """The red line's width and height in the picture, in pixels."""
            image = self.settle()
            xs, ys = [], []
            for y in range(0, image.height(), 2):
                for x in range(0, image.width(), 2):
                    if image.pixelColor(x, y).name() == "#ff0000":
                        xs.append(x)
                        ys.append(y)
            self.assertTrue(xs)
            return max(xs) - min(xs), max(ys) - min(ys)

        # Straight down, north up: the east-west line lies across
        width, height = red_extent()
        self.assertGreater(width, 4 * height)
        pose = self.globe.camera_pose()
        self.assertEqual(set(pose), {"eye", "forward", "up"})
        eye, forward = pose["eye"], pose["forward"]
        self.assertAlmostEqual(math.hypot(*eye), 6363000.0 + 400000.0, delta=20000.0)
        # East up the picture: the line stands
        east = (-math.sin(math.radians(lon)), math.cos(math.radians(lon)), 0.0)
        changed = Recorder(self.globe.viewChanged)
        self.globe.set_camera_pose(eye, forward, east)
        self.assertTrue(changed.calls)
        width, height = red_extent()
        self.assertGreater(height, 4 * width)
        got = self.globe.camera_pose()
        for a, b in zip(got["up"], east):
            self.assertAlmostEqual(a, b, places=9)

        # A roll, in the view state and back
        self.globe.apply_view_state({"lon": lon, "lat": lat - 3.0, "height": 400000.0,
                                     "heading": 0.0, "tilt": 45.0})
        self.assertNotIn("roll", self.globe.view_state())
        pose = self.globe.camera_pose()
        f, u = pose["forward"], pose["up"]
        right = (f[1] * u[2] - f[2] * u[1], f[2] * u[0] - f[0] * u[2], f[0] * u[1] - f[1] * u[0])
        r = math.radians(60.0)
        rolled = tuple(math.cos(r) * a + math.sin(r) * b for a, b in zip(u, right))
        self.globe.set_camera_pose(pose["eye"], f, rolled)
        state = self.globe.view_state()
        self.assertAlmostEqual(state["roll"], 60.0, places=6)
        self.globe.apply_view_state(VIEW)
        self.assertNotIn("roll", self.globe.view_state())
        self.globe.apply_view_state(state)
        self.assertAlmostEqual(self.globe.view_state()["roll"], 60.0, places=6)
        for wrong in (lambda: self.globe.set_camera_pose(eye, (0.0, 0.0, 0.0), east),
                      lambda: self.globe.set_camera_pose(eye, forward, forward),
                      lambda: self.globe.set_camera_pose((math.nan, 0.0, 0.0), forward, east)):
            with self.assertRaises(ValueError):
                wrong()

        # The camera input off: a drag leaves the camera alone, a click still comes
        self.globe.apply_view_state(VIEW)
        self.assertTrue(self.globe.camera_input())
        self.globe.set_camera_input(False)
        self.assertFalse(self.globe.camera_input())
        before = self.globe.view_state()
        mouse(self.globe, QEvent.Type.MouseButtonPress, 400, 300, Qt.MouseButton.LeftButton)
        mouse(self.globe, QEvent.Type.MouseMove, 450, 340, Qt.MouseButton.LeftButton)
        mouse(self.globe, QEvent.Type.MouseButtonRelease, 450, 340, Qt.MouseButton.LeftButton)
        key(self.globe, Qt.Key.Key_Up)
        self.settle()
        self.assertEqual(self.globe.view_state(), before)
        self.globe.set_camera_input(True)

        # The largest distance, and a field of view to 0.01 degrees
        self.assertAlmostEqual(self.globe.max_distance(), 8.0 * 6378137.0)
        self.globe.set_max_distance(1.0e10)
        self.assertEqual(self.globe.max_distance(), 1.0e10)
        for wrong in (1.0e6, 2.0e10, math.nan):
            with self.assertRaises(ValueError):
                self.globe.set_max_distance(wrong)
        self.globe.set_field_of_view(0.01)
        self.assertEqual(self.globe.field_of_view(), 0.01)

        # The stars' rotation: the application's, or MapGlobe's own
        c, s = math.cos(0.5), math.sin(0.5)
        self.globe.set_star_rotation([[c, -s, 0.0], [s, c, 0.0], [0.0, 0.0, 1.0]])
        import numpy
        self.globe.set_star_rotation(numpy.eye(3))
        self.globe.set_star_rotation(None)
        for wrong in ([[2.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]],
                      [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, -1.0]]):
            with self.assertRaises(ValueError):
                self.globe.set_star_rotation(wrong)

    def test_lighting_key(self):
        changed = Recorder(self.globe.viewChanged)
        key(self.globe, Qt.Key.Key_L)
        self.assertTrue(self.globe.lighting())
        self.assertTrue(changed.calls)

    def test_layers_and_attribution(self):
        self.assertIn("natural_earth", self.globe.available_tile_sets())
        self.assertEqual(self.globe.layer_names(), ["natural_earth"])
        self.assertIn("Natural Earth", self.globe.attribution())
        self.globe.set_layer_visible("natural_earth", False)
        self.assertEqual(self.globe.attribution(), "")

    # ------------------------------------------------------------- objects

    def test_objects_are_added_replaced_and_removed(self):
        impl = self.impl
        self.globe.add_object(impl.ShapeItem([[[16, 69], [17, 69.5]]], colour="#ff0000"), "line")
        self.globe.add_object(impl.LabelItem(16.0, 69.0, "Andøya"), "label")
        self.globe.add_object(impl.MeshItem([[16, 69, 0], [16.1, 69, 0], [16, 69.1, 500]],
                                            [[0, 1, 2]], "#ff00ff00"), "mesh")
        self.globe.add_object(impl.ShapeItem([[[16, 69], [16.2, 69], [16.2, 69.1]]],
                                             closed=True, fill_colour="#8000ff00"), "line")
        self.assertEqual(self.globe.object_ids(), ["line", "label", "mesh"])
        self.globe.remove_object_id("label")
        self.assertEqual(self.globe.object_ids(), ["line", "mesh"])
        self.settle()

    def test_items_refused_as_in_python(self):
        impl = self.impl
        with self.assertRaises(ValueError):
            impl.PointSetItem([[0.0, 0.0]], symbol="hexagon")
        with self.assertRaises(ValueError):
            impl.ShapeItem([[[0.0, 0.0], [1.0, 1.0]]], interpolation="spline")
        with self.assertRaises(ValueError):
            impl.ShapeItem([[[0.0, 0.0], [1.0, 1.0]]], top_altitude=100.0)

    def test_hover_and_click_a_point(self):
        hovered = Recorder(self.globe.objectHovered)
        point_hovered = Recorder(self.globe.pointHovered)
        clicked = Recorder(self.globe.objectClicked)
        point_clicked = Recorder(self.globe.pointClicked)
        self.globe.add_object(self.impl.PointSetItem([[VIEW["lon"], VIEW["lat"]]], size=16.0),
                              "boat")
        self.settle()
        mouse(self.globe, QEvent.Type.MouseMove, *CENTRE)
        self.assertEqual(hovered.calls[-1], ("boat",))
        self.assertEqual(point_hovered.calls[-1], ("boat", 0))
        click(self.globe, *CENTRE)
        self.assertEqual(clicked.calls, [("boat",)])
        object_id, index, lon, lat = point_clicked.calls[0]
        self.assertEqual((object_id, index), ("boat", 0))
        self.assertAlmostEqual(lon, VIEW["lon"], places=6)
        self.assertAlmostEqual(lat, VIEW["lat"], places=6)
        self.assertEqual(self.globe.object_at(*CENTRE), ("boat", 0))

    def test_click_on_nothing_and_the_context_menu(self):
        empty = Recorder(self.globe.emptyClicked)
        menu = Recorder(self.globe.contextMenuRequested)
        self.settle()
        click(self.globe, *CENTRE)
        lon, lat = empty.calls[0]
        self.assertAlmostEqual(lon, VIEW["lon"], places=3)
        self.assertAlmostEqual(lat, VIEW["lat"], places=3)
        click(self.globe, *CENTRE, Qt.MouseButton.RightButton)
        object_id, lon, lat, position = menu.calls[0]
        self.assertEqual(object_id, "")
        self.assertAlmostEqual(lat, VIEW["lat"], places=3)

    # ------------------------------------------------------------- editing

    def test_handles_click_and_drag(self):
        clicked = Recorder(self.globe.handleClicked)
        dragged = Recorder(self.globe.handleDragged)
        released = Recorder(self.globe.handleReleased)
        self.globe.set_handles([("h1", VIEW["lon"], VIEW["lat"], "square")])
        self.settle()
        self.assertEqual(self.globe.handle_ids(), ["h1"])
        click(self.globe, *CENTRE)
        self.assertEqual(clicked.calls, [("h1",)])
        x, y = CENTRE
        mouse(self.globe, QEvent.Type.MouseButtonPress, x, y, Qt.MouseButton.LeftButton)
        mouse(self.globe, QEvent.Type.MouseMove, x + 40, y, Qt.MouseButton.LeftButton)
        mouse(self.globe, QEvent.Type.MouseButtonRelease, x + 40, y, Qt.MouseButton.LeftButton)
        self.assertTrue(dragged.calls)
        handle_id, lon, lat = released.calls[-1]
        self.assertEqual(handle_id, "h1")
        self.assertGreater(lon, VIEW["lon"])                    # dragged east
        self.assertAlmostEqual(lat, VIEW["lat"], places=1)

    def test_ruler(self):
        enabled = Recorder(self.globe.rulerEnabledChanged)
        changed = Recorder(self.globe.rulerChanged)
        self.settle()
        self.globe.set_ruler_enabled(True)
        self.assertEqual(enabled.calls, [(True,)])
        click(self.globe, *CENTRE)
        self.assertTrue(self.globe.ruler_measuring())
        self.globe.set_ruler(10.75, 59.91, 18.96, 69.65)
        lon1, lat1, lon2, lat2, metres, azimuth = self.globe.ruler()
        # Oslo to Tromsø: pyproj's geodesic (tests/cases/calls.json, ruler_measure)
        self.assertAlmostEqual(metres, 1151556.24604, delta=0.01)
        self.assertAlmostEqual(azimuth, 16.1028415269, places=6)
        self.assertFalse(self.globe.ruler_measuring())
        self.assertTrue(changed.calls)
        self.globe.ruler_escape()
        self.assertIsNone(self.globe.ruler())


class CppWidgetTest(WidgetChecks, unittest.TestCase):
    impl = cpp_impl

    def test_stars_and_time(self):
        catalogue = cpp_impl.star_catalogue()
        self.assertEqual(len(catalogue), 9096)
        self.assertIn("Hoffleit", catalogue.notes)
        sirius = min(catalogue.stars, key=lambda star: star.vmag)
        self.assertEqual((sirius.hr, sirius.name, sirius.vmag, sirius.b_v),
                         (2491, "9 Alp CMa", -1.46, 0.0))
        self.assertAlmostEqual(sirius.pm_dec, -1.205)
        self.assertTrue(any(star.b_v is None for star in catalogue.stars))
        own = cpp_impl.star_catalogue("hr,name,ra,dec,pm_ra,pm_dec,vmag,b_v\n1,,10,20,0,0,4,\n")
        self.assertEqual((len(own), own.stars[0].ra, own.stars[0].b_v), (1, 10.0, None))
        with self.assertRaises(RuntimeError):
            cpp_impl.star_catalogue("not,a,star,file\n")

        # Off by default; on from Oslo looking at Orion, with the sky off, they show.
        self.assertFalse(self.globe.stars())
        self.assertIsNone(self.globe.time())
        self.globe.set_sky(False)
        self.globe.set_time(1796859360.0)   # 2026-12-09 23:36 UTC
        self.assertEqual(self.globe.time(), 1796859360.0)
        self.globe.apply_view_state({"lon": 10.75, "lat": 59.91, "height": 200.0,
                                     "heading": 180.0, "tilt": 115.0})
        dark = self.settle()
        self.globe.set_stars(True, 2.0)
        self.assertTrue(self.globe.stars())
        self.assertEqual(self.globe.star_brightness(), 2.0)
        starry = self.settle()

        def lit(image):
            return sum(1 for y in range(0, image.height(), 2) for x in range(0, image.width(), 2)
                       if QColor(image.pixel(x, y)).lightness() > 60)

        self.assertEqual(lit(dark), 0)
        self.assertGreater(lit(starry), 50)
        with self.assertRaises(ValueError):
            self.globe.set_stars(True, -1.0)
        self.globe.set_star_catalogue(own)
        self.globe.set_time(None)
        self.assertIsNone(self.globe.time())

    def test_lit_look(self):
        def lightness(image):
            values = [QColor(image.pixel(x, y)).lightness()
                      for y in range(0, image.height(), 8) for x in range(0, image.width(), 8)]
            return sum(values) / len(values)

        self.globe.set_time(1796859360.0)   # 2026-12-09 23:36 UTC: night over Europe
        self.globe.apply_view_state({"lon": 10.75, "lat": 59.91, "height": 2000000.0,
                                     "heading": 0.0, "tilt": 0.0})
        flat = lightness(self.settle())
        self.assertFalse(self.globe.lighting())
        self.globe.set_lighting(True)
        self.assertTrue(self.globe.lighting())
        self.assertEqual(self.globe.night_brightness(), 0.35)
        night = lightness(self.settle())
        self.assertLess(night, flat * 0.8)
        self.globe.set_night_brightness(0.1)
        self.assertEqual(self.globe.night_brightness(), 0.1)
        darker = lightness(self.settle())
        self.assertLess(darker, night)
        with self.assertRaises(ValueError):
            self.globe.set_night_brightness(1.5)

        # The sun behind the viewer: the side in view is lit, whatever the time
        self.assertFalse(self.globe.sun_follows_camera())
        self.globe.set_sun_follows_camera(True)
        self.assertTrue(self.globe.sun_follows_camera())
        day = lightness(self.settle())
        self.assertGreater(day, night)

        name = self.globe.layer_names()[0]
        self.globe.set_layer_shading(name, 0.5)
        with self.assertRaises(ValueError):
            self.globe.set_layer_shading(name, 2.0)

        # The sun's shadows: on by default, out to a distance chosen from the height
        self.assertTrue(self.globe.shadows())
        self.assertEqual(self.globe.shadow_distance(), 0.0)
        self.globe.set_shadow_distance(8000.0)
        self.assertEqual(self.globe.shadow_distance(), 8000.0)
        with self.assertRaises(ValueError):
            self.globe.set_shadow_distance(-1.0)
        self.globe.set_shadows(False)
        self.assertFalse(self.globe.shadows())
        self.settle()

    def test_corridors_and_volumes(self):
        impl, lon, lat = cpp_impl, VIEW["lon"], VIEW["lat"]
        corridor = impl.ShapeItem([[[lon - 0.5, lat], [lon + 0.5, lat]]], fill_colour="#ff0000",
                                  corridor_width=20000.0, corners="mitre")
        self.assertEqual((corridor.corridor_width, corridor.corners), (20000.0, "mitre"))
        (band,) = impl.map_outline(corridor)
        self.assertAlmostEqual(min(p[1] for p in band), lat - 0.0898, places=3)   # 10 km south
        self.assertEqual(len(impl.corridor([[[lon - 0.5, lat], [lon + 0.5, lat]]], 20000.0)), 1)
        self.globe.add_object(corridor, "corridor")
        image = self.settle()
        self.assertEqual(image.pixelColor(image.width() // 2, image.height() // 2).name(),
                         "#ff0000")
        self.assertEqual(self.globe.object_at(*CENTRE), ("corridor", -1))
        self.globe.remove_object_id("corridor")

        sphere = impl.SphereItem(lon, lat, 20000.0, radius=15000.0, fill_colour="#ff00ff00")
        self.assertEqual(len(impl.map_outline(sphere)), 1)
        self.globe.add_object(sphere, "sphere")
        self.settle()
        self.assertEqual(self.globe.object_at(*CENTRE), ("sphere", -1))
        self.globe.remove_object_id("sphere")

        # Up from the ground, aimed by a direction (ECEF: straight up at the apex)
        up = (math.cos(math.radians(lat)) * math.cos(math.radians(lon)),
              math.cos(math.radians(lat)) * math.sin(math.radians(lon)),
              math.sin(math.radians(lat)))
        cone = impl.ConeItem(lon, lat, shape="rectangle", half_angles=(30.0, 20.0),
                             range=30000.0, direction=up)
        self.assertEqual(cone.half_angles, [30.0, 20.0])
        self.globe.add_object(cone, "cone")
        self.settle()
        self.assertEqual(self.globe.object_at(*CENTRE), ("cone", -1))

        with self.assertRaises(ValueError):
            impl.ConeItem(lon, lat, target=(lon, lat + 1.0), direction=up)
        with self.assertRaises(ValueError):
            impl.SphereItem(lon, lat, radii=(1.0, 2.0))
        with self.assertRaises(ValueError):
            impl.ShapeItem([[[lon, lat], [lon + 1.0, lat]]], corridor_width=10.0, corners="odd")
        # Changed after it was made, an item is checked again when it is added
        cone.shape = "triangle"
        with self.assertRaises(ValueError):
            self.globe.add_object(cone, "cone")

    def test_poses(self):
        impl, lon, lat = cpp_impl, VIEW["lon"], VIEW["lat"]
        sphere = impl.SphereItem(lon + 1.0, lat, 20000.0, radius=15000.0,
                                 fill_colour="#ff00ff00")
        self.globe.add_object(sphere, "sphere")
        self.globe.add_object(impl.LabelItem(lon + 1.0, lat - 1.0, "Here"), "label")
        self.globe.add_object(impl.ShapeItem([[[lon, lat + 1.0], [lon + 1.0, lat + 1.0]]]), "line")
        self.settle()
        self.assertEqual(self.globe.object_at(*CENTRE), ("", -1))
        # Moved under the centre, turned, and picked there
        self.globe.set_object_pose("sphere", lon, lat, 20000.0, heading=30.0)
        self.settle()
        self.assertEqual(self.globe.object_at(*CENTRE), ("sphere", -1))
        # Many in one call, from arrays; those left out are 0
        import numpy
        self.globe.set_object_poses(["sphere", "label"], numpy.array([lon - 1.0, lon]),
                                    [lat, lat], alts=[20000.0, 0.0])
        self.settle()
        self.assertEqual(self.globe.object_at(*CENTRE)[0], "label")
        for refused in (lambda: self.globe.set_object_pose("nobody", lon, lat),
                        lambda: self.globe.set_object_pose("line", lon, lat),
                        lambda: self.globe.set_object_pose("sphere", lon, 91.0),
                        lambda: self.globe.set_object_pose("sphere", lon, math.nan),
                        lambda: self.globe.set_object_poses(["sphere"], [lon, lon], [lat])):
            with self.assertRaises(ValueError):
                refused()

    def test_transforms_segments_and_points(self):
        impl, lon, lat = cpp_impl, VIEW["lon"], VIEW["lat"]
        import numpy
        identity = ((1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0))
        # A red line 50 km up, two degrees east of the centre, turned there about the
        # Earth's axis
        line = impl.ShapeItem([[[lon + 2.0, lat - 0.5, 50000.0], [lon + 2.0, lat + 0.5, 50000.0]]],
                              colour="#ff0000", width=8.0, altitude_mode="ellipsoid",
                              transform=(numpy.eye(3), [0, 0, 0]))
        self.assertEqual(line.transform, (identity, (0.0, 0.0, 0.0)))
        self.globe.add_object(line, "line")
        self.settle()
        self.assertEqual(self.globe.object_at(*CENTRE), ("", -1))
        turn = math.radians(-2.0)
        rotation = ((math.cos(turn), -math.sin(turn), 0.0), (math.sin(turn), math.cos(turn), 0.0),
                    (0.0, 0.0, 1.0))
        self.globe.set_object_transform("line", rotation)
        image = self.settle()
        self.assertEqual(self.globe.object_at(*CENTRE)[0], "line")
        self.assertEqual(image.pixelColor(image.width() // 2, image.height() // 2).name(),
                         "#ff0000")
        # Back where its points are, and many in one call from arrays
        self.globe.set_object_transform("line")
        self.settle()
        self.assertEqual(self.globe.object_at(*CENTRE), ("", -1))
        self.globe.set_object_transforms(["line"], numpy.array([rotation]),
                                         numpy.zeros((1, 3)))
        self.settle()
        self.assertEqual(self.globe.object_at(*CENTRE)[0], "line")
        mesh = impl.MeshItem([[lon, lat, 1000.0], [lon + 0.1, lat, 1000.0], [lon, lat + 0.1, 1000.0]],
                             [[0, 1, 2]], transform=(identity, (1.0, 2.0, 3.0)))
        self.assertEqual(mesh.transform, (identity, (1.0, 2.0, 3.0)))
        mesh.transform = None
        self.assertIsNone(mesh.transform)
        self.globe.add_object(impl.SphereItem(lon + 3.0, lat + 1.0, 1000.0), "sphere")
        for refused in (lambda: self.globe.set_object_transform("nobody", rotation),
                        lambda: self.globe.set_object_transform("sphere", rotation),
                        lambda: self.globe.set_object_transform("line", numpy.eye(3) * 2.0),
                        lambda: self.globe.set_object_transform("line", translation=[0.0, 1.0]),
                        lambda: self.globe.set_object_transforms(["line", "line"],
                                                                 numpy.array([rotation])),
                        lambda: impl.ShapeItem([[[lon, lat], [lon + 1.0, lat]]],
                                               transform=(identity, (0.0, 0.0, 0.0))),
                        lambda: impl.ShapeItem([[[lon, lat, 10.0], [lon + 1.0, lat, 10.0]]],
                                               transform=(identity[:2], (0.0, 0.0, 0.0)))):
            with self.assertRaises(ValueError):
                refused()
        self.globe.remove_object_id("line")

        # Segments across the centre, a colour each; given again with one colour
        starts = numpy.array([[lon - 1.0, lat, 10000.0], [lon, lat - 0.5, 10000.0]])
        ends = numpy.array([[lon + 1.0, lat, 10000.0], [lon, lat + 0.5, 10000.0]])
        self.globe.set_segments("links", starts, ends, ["#00ff00", "#0000ff"], width=6.0)
        image = self.settle()
        self.assertEqual(self.globe.object_at(*CENTRE)[0], "links")
        self.assertIn(image.pixelColor(image.width() // 2, image.height() // 2).name(),
                      ("#00ff00", "#0000ff"))
        self.globe.set_segments("links", starts.tolist(), ends.tolist(), "#ff00ff", width=6.0)
        image = self.settle()
        self.assertEqual(image.pixelColor(image.width() // 2, image.height() // 2).name(),
                         "#ff00ff")
        for refused in (lambda: self.globe.set_segments("x", starts, ends[:1], "#ff00ff"),
                        lambda: self.globe.set_segments("x", starts[:, :2], ends[:, :2],
                                                        "#ff00ff"),
                        lambda: self.globe.set_segments("x", starts, ends, ["#ff00ff"] * 3),
                        lambda: self.globe.set_segments("x", starts, ends, "#ff00ff", 0.0)):
            with self.assertRaises(ValueError):
                refused()
        self.globe.remove_object_id("links")

        # A point set's points given anew, from arrays
        self.globe.add_object(impl.PointSetItem([[lon + 1.0, lat + 1.0]], size=16.0), "points")
        self.settle()
        self.assertEqual(self.globe.object_at(*CENTRE), ("", -1))
        self.globe.set_object_points("points", numpy.array([lon + 1.0, lon]),
                                     numpy.array([lat + 1.0, lat]), numpy.array([0.0, 1000.0]))
        self.settle()
        self.assertEqual(self.globe.object_at(*CENTRE), ("points", 1))
        for refused in (lambda: self.globe.set_object_points("nobody", [lon], [lat]),
                        lambda: self.globe.set_object_points("sphere", [lon], [lat]),
                        lambda: self.globe.set_object_points("points", [lon, lon], [lat]),
                        lambda: self.globe.set_object_points("points", [lon], [91.0])):
            with self.assertRaises(ValueError):
                refused()

    def test_offscreen_globe(self):
        """An offscreen globe at the widget's size in pixels and its pixel ratio draws the
        widget's frame to the pixel, and each pixel's distance from the eye."""
        impl, lon, lat = cpp_impl, VIEW["lon"], VIEW["lat"]
        import numpy
        # A yellow plate 20 km up under the camera, a red line on the ground north of it
        plate = impl.MeshItem([[lon - 1.0, lat - 0.2, 20000.0], [lon + 1.0, lat - 0.2, 20000.0],
                               [lon + 1.0, lat + 0.4, 20000.0], [lon - 1.0, lat + 0.4, 20000.0]],
                              [[0, 1, 2], [0, 2, 3]], colours=["#ffff00"], lit=False,
                              altitude_mode="ellipsoid")
        line = impl.ShapeItem([[[lon - 2.0, lat + 1.0], [lon + 2.0, lat + 1.0]]],
                              colour="#ff0000", width=3.0)
        self.globe.add_object(plate, "plate")
        self.globe.add_object(line, "line")
        self.settle()
        for _ in range(400):
            if not self.globe.is_busy():
                break
            app.processEvents()
            QThread.msleep(5)
            image = self.globe.render_image()
        image = self.globe.render_image().convertToFormat(QImage.Format.Format_RGBA8888)
        width, height = image.width(), image.height()
        shown = numpy.frombuffer(bytes(image.constBits()), numpy.uint8).reshape(
            height, image.bytesPerLine())[:, :width * 4].reshape(height, width, 4)

        offscreen = impl.OffscreenGlobe(width, height, width / WIDTH)
        self.assertTrue(offscreen.is_valid(), offscreen.error())
        self.assertEqual(offscreen.size(), (width, height))
        offscreen.apply_view_state(VIEW)
        offscreen.add_object(plate, "plate")
        offscreen.add_object(line, "line")
        self.assertTrue(offscreen.settle())
        rgba, ranges = offscreen.render()
        self.assertEqual(rgba.shape, (height, width, 4))
        self.assertEqual(rgba.dtype, numpy.uint8)
        differ = numpy.any(rgba != shown, axis=2)
        self.assertEqual(int(differ.sum()), 0, "pixels that differ from the widget's")
        # The distances: the plate's 380 km, in the corners the ground's, nowhere infinite
        self.assertEqual(ranges.shape, (height, width))
        self.assertEqual(ranges.dtype, numpy.float32)
        self.assertTrue(numpy.isfinite(ranges).all())
        self.assertAlmostEqual(float(ranges[height // 2, width // 2]), 380000.0, delta=1000.0)
        self.assertGreater(float(ranges[10, 10]), 420000.0)
        self.assertLess(float(ranges[10, 10]), 520000.0)
        self.assertEqual(tuple(rgba[height // 2, width // 2]), (255, 255, 0, 255))
        # Colour alone, as an image; another size; refused sizes
        rgba, ranges = offscreen.render(False)
        self.assertIsNone(ranges)
        self.assertEqual(offscreen.render_image().size().toTuple(), (width, height))
        offscreen.set_size(64, 48)
        self.assertEqual(offscreen.render()[1].shape, (48, 64))
        with self.assertRaises(ValueError):
            offscreen.set_size(0, 48)
        offscreen.shutdown()

    def test_measures(self):
        impl, lon, lat = cpp_impl, VIEW["lon"], VIEW["lat"]
        import numpy
        # A track through the centre, there at 100 s
        track = impl.ShapeItem([[[lon - 1.0, lat], [lon, lat], [lon + 1.0, lat]]],
                               colour="#ff0000", width=8.0,
                               measures=numpy.array([0.0, 100.0, 200.0]))
        self.assertEqual(list(track.measures), [0.0, 100.0, 200.0])
        self.assertEqual(track.shown, (-math.inf, math.inf))
        self.globe.add_object(track, "track")
        image = self.settle()
        self.assertEqual(image.pixelColor(image.width() // 2, image.height() // 2).name(),
                         "#ff0000")
        self.assertEqual(self.globe.object_at(*CENTRE)[0], "track")
        # Cut after the centre: neither drawn nor picked there
        self.globe.set_object_range("track", 120.0, 200.0)
        image = self.settle()
        self.assertNotEqual(image.pixelColor(image.width() // 2, image.height() // 2).name(),
                            "#ff0000")
        self.assertEqual(self.globe.object_at(*CENTRE), ("", -1))
        # Many in one call, from arrays; open ends
        self.globe.set_object_ranges(["track"], numpy.array([-math.inf]), [150.0])
        self.settle()
        self.assertEqual(self.globe.object_at(*CENTRE)[0], "track")
        self.globe.add_object(impl.ShapeItem([[[lon, lat + 1.0], [lon + 1.0, lat + 1.0]]]), "line")
        for refused in (lambda: impl.ShapeItem([[[lon, lat], [lon + 1.0, lat]]], measures=[1.0]),
                        lambda: impl.ShapeItem([[[lon, lat], [lon + 1.0, lat]]],
                                               measures=[2.0, 1.0]),
                        lambda: impl.ShapeItem([[[lon, lat], [lon + 1.0, lat], [lon, lat + 1]]],
                                               closed=True, measures=[1.0, 2.0, 3.0]),
                        lambda: self.globe.set_object_range("nobody", 0.0, 1.0),
                        lambda: self.globe.set_object_range("line", 0.0, 1.0),
                        lambda: self.globe.set_object_range("track", math.nan, 1.0),
                        lambda: self.globe.set_object_ranges(["track"], [0.0, 1.0], [2.0])):
            with self.assertRaises(ValueError):
                refused()
        # A 2D map draws the part the item's own range shows (the scene's is its own)
        self.assertEqual(track.shown, (-math.inf, math.inf))
        self.assertEqual(len(impl.map_outline(track)[0]), 3)
        track.shown = (50.0, 150.0)
        (part,) = impl.map_outline(track)
        self.assertEqual(len(part), 3)
        self.assertAlmostEqual(part[0][0], lon - 0.5, places=9)
        self.assertEqual(list(part[1]), [lon, lat, 0.0])
        self.assertAlmostEqual(part[2][0], lon + 0.5, places=9)
        track.shown = (300.0, 400.0)
        self.assertEqual(impl.map_outline(track), [])

    def test_following(self):
        impl, lon, lat = cpp_impl, VIEW["lon"], VIEW["lat"]
        sphere = impl.SphereItem(lon + 1.0, lat, 20000.0, radius=15000.0,
                                 fill_colour="#ff00ff00")
        self.globe.add_object(sphere, "sphere")
        self.globe.add_object(impl.ShapeItem([[[lon, lat + 1.0], [lon + 1.0, lat + 1.0]]]), "line")
        self.settle()
        self.assertEqual(self.globe.object_at(*CENTRE), ("", -1))
        self.assertEqual(self.globe.followed_object(), "")
        # Straight down on it from 300 km, at once
        self.globe.follow_object("sphere", 300000.0, 0.0, 0.0, duration=0.0)
        self.assertEqual(self.globe.followed_object(), "sphere")
        self.settle()
        self.assertEqual(self.globe.object_at(*CENTRE), ("sphere", -1))
        # It moves: the camera with it, at the next frame
        self.globe.set_object_pose("sphere", lon - 2.0, lat + 1.0, 20000.0)
        self.settle()
        self.assertEqual(self.globe.object_at(*CENTRE), ("sphere", -1))
        view = self.globe.view_state()
        self.assertAlmostEqual(view["lon"], lon - 2.0, places=6)
        self.assertAlmostEqual(view["height"], 320000.0, delta=200.0)  # the geoid's few metres
        # A pan with the mouse ends it; the object then moves alone
        x, y = CENTRE
        mouse(self.globe, QEvent.Type.MouseButtonPress, x, y + 100, Qt.MouseButton.LeftButton)
        mouse(self.globe, QEvent.Type.MouseMove, x, y + 160, Qt.MouseButton.LeftButton)
        mouse(self.globe, QEvent.Type.MouseButtonRelease, x, y + 160, Qt.MouseButton.LeftButton)
        self.assertEqual(self.globe.followed_object(), "")
        self.globe.set_object_pose("sphere", lon, lat - 1.0, 20000.0)
        self.settle()
        self.assertEqual(self.globe.object_at(*CENTRE), ("", -1))
        # Turning with it; stop_following
        self.globe.follow_object("sphere", 300000.0, turn=True, duration=0.0)
        self.assertEqual(self.globe.followed_object(), "sphere")
        self.globe.stop_following()
        self.assertEqual(self.globe.followed_object(), "")
        for refused in (lambda: self.globe.follow_object("nobody"),
                        lambda: self.globe.follow_object("line"),
                        lambda: self.globe.follow_object("sphere", 0.0),
                        lambda: self.globe.follow_object("sphere", tilt=200.0)):
            with self.assertRaises(ValueError):
                refused()

    def test_images_and_grids(self):
        impl, lon, lat = cpp_impl, VIEW["lon"], VIEW["lat"]
        import numpy
        with tempfile.TemporaryDirectory() as folder:
            picture = QImage(64, 64, QImage.Format.Format_ARGB32)
            picture.fill(QColor(0, 255, 0))
            path = os.path.join(folder, "a picture.png")
            self.assertTrue(picture.save(path))
            item = impl.ImageItem(path, box=(lon - 0.2, lat - 0.1, lon + 0.2, lat + 0.1),
                                  alt=20000.0)
            self.globe.add_object(item, "image")
            image = self.settle()
            self.assertEqual(image.pixelColor(image.width() // 2, image.height() // 2).name(),
                             "#00ff00")
            self.assertEqual(self.globe.object_at(*CENTRE)[0], "image")
            self.globe.remove_object_id("image")
        with self.assertRaises(ValueError):
            impl.ImageItem("a.png")                       # neither a box nor corners

        # 3 x 3 cells round the view's centre; the middle one is cell 4
        frame = impl.LonLatFrame(lon - 0.5, lat + 0.1, 0.5, -0.1)
        grid = impl.GridItem(frame, [[0.1, 0.1, 0.1], [0.1, 0.9, None], [0.1, 0.1, 0.1]],
                             ["#0000ff", "#ffff00"])
        self.assertEqual((grid.rows, grid.cols), (3, 3))
        self.assertTrue(math.isnan(grid.levels[1][2]))
        self.assertEqual(impl.map_outline(grid), [])
        self.globe.add_object(grid, "grid")
        image = self.settle()
        self.assertEqual(image.pixelColor(image.width() // 2, image.height() // 2).name(),
                         "#ffff00")
        self.assertEqual(self.globe.object_at(*CENTRE), ("grid", 4))
        # Its values given anew: the middle without a level, then low
        self.globe.set_grid_values("grid", [[0.1, 0.1, 0.1], [0.1, None, 0.9], [0.1, 0.1, 0.1]])
        self.settle()
        self.assertEqual(self.globe.object_at(*CENTRE), ("", -1))
        self.globe.set_grid_values("grid", numpy.full((3, 3), 0.1, dtype=numpy.float64))
        image = self.settle()
        self.assertEqual(image.pixelColor(image.width() // 2, image.height() // 2).name(),
                         "#0000ff")
        self.assertEqual(self.globe.object_at(*CENTRE), ("grid", 4))
        self.globe.add_object(impl.SphereItem(lon + 3.0, lat, 1000.0), "sphere")
        for refused in (lambda: self.globe.set_grid_values("nobody", [[0.5]]),
                        lambda: self.globe.set_grid_values("sphere", [[0.5]]),
                        lambda: self.globe.set_grid_values("grid", [[0.5] * 3] * 2),
                        lambda: self.globe.set_grid_values("grid", [0.5] * 9)):
            with self.assertRaises(ValueError):
                refused()
        self.globe.remove_object_id("sphere")
        self.globe.remove_object_id("grid")
        with self.assertRaises(ValueError):
            impl.GridItem(frame, [0.1, 0.2, 0.3], ["#0000ff"])        # not rows x cols
        with self.assertRaises(ValueError):
            impl.GridItem(impl.LonLatFrame(0.0, 0.0, 0.0, 1.0), [[0.5]], ["#0000ff"])

    def test_3d_grids(self):
        impl, lon, lat = cpp_impl, VIEW["lon"], VIEW["lat"]
        # 2 layers of 3 x 3 cells round the view's centre, from 1 to 20 km high, seen from
        # above: the top layer's middle cell (13) in front of the bottom layer's (4)
        frame = impl.LonLatFrame(lon - 0.5, lat + 0.1, 0.5, -0.1)
        blue = [[0.1] * 3] * 3
        top = [[None] * 3, [None, 0.9, None], [None] * 3]
        cloud = impl.Grid3DItem(frame, [blue, top], ["#0000ff", "#ffff00"],
                                heights=[1000.0, 20000.0], smooth=False,
                                opacity_distance=100.0)
        self.assertEqual((cloud.layers, cloud.rows, cloud.cols), (2, 3, 3))
        self.assertEqual(cloud.levels.shape, (2, 3, 3))
        self.assertTrue(math.isnan(cloud.levels[1][0][0]))
        outline = impl.map_outline(cloud)
        self.assertEqual(len(outline), 1)
        self.assertEqual(outline[0][0], outline[0][-1])               # closed, on the ground
        self.assertAlmostEqual(min(p[0] for p in outline[0]), lon - 0.75)
        self.assertAlmostEqual(max(p[1] for p in outline[0]), lat + 0.15)
        self.globe.add_object(cloud, "cloud")
        image = self.settle()
        centre = image.pixelColor(image.width() // 2, image.height() // 2)
        self.assertGreater(centre.red(), 240)
        self.assertGreater(centre.green(), 240)
        self.assertLess(centre.blue(), 20)
        self.assertEqual(self.globe.object_at(*CENTRE), ("cloud", 13))
        # Without the top cell, the bottom one; hidden, none
        cloud.levels = [blue, [[None] * 3] * 3]
        self.globe.add_object(cloud, "cloud")
        image = self.settle()
        centre = image.pixelColor(image.width() // 2, image.height() // 2)
        self.assertLess(centre.red(), 20)
        self.assertGreater(centre.blue(), 240)
        self.assertEqual(self.globe.object_at(*CENTRE), ("cloud", 4))
        self.globe.set_object_visible("cloud", False)
        self.assertEqual(self.globe.object_at(*CENTRE)[0], "")

        # A radar volume: sweeps by elevation, rays by azimuth, gates by range; on a 2D
        # map the ground under its beams, a circle out to where the lowest reaches
        radar = impl.Grid3DItem(impl.PolarFrame(lon, lat, 500.0, 1000.0, 0.5, 1.0),
                                [[[0.5] * 50] * 360] * 2, ["#8000ff00"],
                                elevations=[0.5, 1.5], beam_width=1.0, alt=100.0)
        self.assertEqual((radar.layers, radar.rows, radar.cols), (2, 360, 50))
        self.assertEqual(radar.elevations, [0.5, 1.5])
        self.assertEqual(len(impl.map_outline(radar)), 1)
        self.globe.add_object(radar, "radar")
        self.settle()
        self.assertIn("radar", self.globe.object_ids())

        # Refused: levels not layers x rows x cols, a layer too many or too few, a corner
        # frame, heights for a radar, an altitude mode other than msl or ellipsoid
        with self.assertRaises(ValueError):
            impl.Grid3DItem(frame, blue, ["#0000ff"], heights=[0.0, 1.0])
        with self.assertRaises(ValueError):
            impl.Grid3DItem(frame, [blue, blue, blue], ["#0000ff"], heights=[0.0, 1.0])
        with self.assertRaises(ValueError):
            impl.Grid3DItem(impl.CornerFrame([[0.0, 1.0], [0.0, 1.0]], [[1.0, 1.0], [0.0, 0.0]]),
                            [[[0.5]], [[0.5]]], ["#0000ff"], heights=[0.0, 1.0])
        with self.assertRaises(ValueError):
            impl.Grid3DItem(impl.PolarFrame(lon, lat), [[[0.5]]], ["#0000ff"], heights=[0.0])
        with self.assertRaises(ValueError):
            impl.Grid3DItem(frame, [blue, blue], ["#0000ff"], heights=[0.0, 1.0],
                            altitude_mode="ground")
        # Changed after it was made, it is checked again when it is added
        cloud.heights = [1000.0]
        with self.assertRaises(ValueError):
            self.globe.add_object(cloud, "cloud")

    def test_models(self):
        impl, lon, lat = cpp_impl, VIEW["lon"], VIEW["lat"]
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "box.glb")
            with open(path, "wb") as file:
                file.write(red_box_glb())
            item = impl.ModelItem(path, lon, lat, minimum_pixel_size=100.0,
                                  nodes={"box": {"heading": 45.0},
                                         "none": impl.NodeMove(offset=(1.0, 0.0, 0.0))})
            self.assertEqual(item.nodes["box"].heading, 45.0)
            self.assertEqual(item.nodes["none"].offset, [1.0, 0.0, 0.0])
            self.globe.add_object(item, "model")
            image = self.settle()
            self.assertFalse(is_loading(self.globe))
            centre = image.pixelColor(image.width() // 2, image.height() // 2)
            self.assertGreater(centre.red(), 150)
            self.assertLess(centre.green(), 60)
            self.assertEqual(self.globe.object_at(*CENTRE), ("model", 0))

            # A file that is not there: nothing drawn, and no loading left
            self.globe.add_object(impl.ModelItem(os.path.join(folder, "missing.glb"), lon, lat,
                                                 minimum_pixel_size=100.0), "model")
            self.settle()
            self.assertFalse(is_loading(self.globe))
            self.assertEqual(self.globe.object_at(*CENTRE)[0], "")
        with self.assertRaises(ValueError):
            impl.ModelItem("box.glb", lon, lat, nodes={"box": {"yaw": 1.0}})
        with self.assertRaises(ValueError):
            impl.ModelItem("box.glb", lon, lat, scale=0.0)

    def test_sphere_with_an_image(self):
        """A sphere with an image seen from above: its top half (red) at the top, its bottom
        half (blue) when it is turned over."""
        impl, lon, lat = cpp_impl, VIEW["lon"], VIEW["lat"]
        with tempfile.TemporaryDirectory() as folder:
            picture = QImage(64, 32, QImage.Format.Format_ARGB32)
            picture.fill(QColor(255, 0, 0))
            for y in range(16, 32):
                for x in range(64):
                    picture.setPixelColor(x, y, QColor(0, 0, 255))
            path = os.path.join(folder, "body.png")
            self.assertTrue(picture.save(path))
            item = impl.SphereItem(lon, lat, 100000.0, radius=50000.0, colour="", lit=False,
                                   image=path)
            self.assertEqual(item.image, path)
            self.globe.add_object(item, "body")
            image = self.settle()
            self.assertFalse(is_loading(self.globe))
            centre = image.pixelColor(image.width() // 2, image.height() // 2)
            self.assertGreater(centre.red(), 200)
            self.assertLess(centre.blue(), 60)
            self.assertEqual(self.globe.object_at(*CENTRE), ("body", -1))
            self.globe.set_object_pose("body", lon, lat, 100000.0, pitch=180.0)
            image = self.settle()
            centre = image.pixelColor(image.width() // 2, image.height() // 2)
            self.assertGreater(centre.blue(), 200)
            self.assertLess(centre.red(), 60)
            # Without its file: white, nothing left loading
            self.globe.add_object(impl.SphereItem(lon, lat, 100000.0, radius=50000.0, colour="",
                                                  lit=False,
                                                  image=os.path.join(folder, "missing.png")),
                                  "body")
            image = self.settle()
            self.assertFalse(is_loading(self.globe))
            self.assertEqual(image.pixelColor(image.width() // 2, image.height() // 2).name(),
                             "#ffffff")

    # Terrain and vertical exaggeration. A package of heights made here (a plateau 5000 m
    # high), so that nothing is downloaded.
    def test_terrain_and_exaggeration(self):
        import mapglobe.heights as mh
        tests = os.path.dirname(os.path.abspath(__file__))
        if tests not in sys.path:
            sys.path.insert(0, tests)
        from test_height_layer import make_coverage_gpkg, png_grey16
        folder = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)  # the view holds
        self.addCleanup(folder.cleanup)                                    # the file open
        path = os.path.join(folder.name, "plateau.gpkg")
        make_coverage_gpkg(path)
        plateau = png_grey16(4, [10200] * 16)                     # 10200 x 0.5 - 100 m
        with sqlite3.connect(path) as db:
            db.execute("UPDATE dem SET tile_data = ?", (plateau,))
            for column, row in ((0, 0), (0, 1), (1, 1)):          # all of zoom 1's tiles
                db.execute("INSERT INTO dem (zoom_level, tile_column, tile_row, tile_data) "
                           "VALUES (1, ?, ?, ?)", (column, row, plateau))
        db.close()

        def camera_height():
            self.globe.render_image()
            for _ in range(600):
                if not self.globe.is_busy():
                    break
                app.processEvents()
                QThread.msleep(5)
                self.globe.render_image()
            self.globe.render_image()
            return self.globe.view_state()["height"]

        self.assertEqual(self.globe.height_sources(), ["aws_terrarium"])      # the bundled
        self.assertFalse(self.globe.terrain())
        self.globe.set_height_sources([mh.package_source(path)])
        self.assertEqual(self.globe.height_sources(), ["dem"])
        self.globe.set_height_sources([path])                                 # a path will do
        self.assertEqual(self.globe.height_sources(), ["dem"])
        with self.assertRaises(ValueError):
            self.globe.set_height_sources([path, path])                       # two of a name
        with self.assertRaises(TypeError):
            self.globe.set_height_sources([42])

        # The camera 1000 m up; with the terrain on, it stays above the plateau
        self.globe.apply_view_state({"lon": VIEW["lon"], "lat": VIEW["lat"], "height": 1000.0,
                                     "heading": 0.0, "tilt": 0.0})
        self.assertAlmostEqual(camera_height(), 1000.0, delta=1.0)
        self.globe.set_terrain(True)
        self.assertTrue(self.globe.terrain())
        self.assertGreater(camera_height(), 5000.0)
        self.assertEqual(self.globe.vertical_exaggeration(), 1.0)
        self.globe.set_vertical_exaggeration(2.0)
        self.assertEqual(self.globe.vertical_exaggeration(), 2.0)
        self.assertGreater(camera_height(), 10000.0)
        with self.assertRaises(ValueError):
            self.globe.set_vertical_exaggeration(0.0)
        self.globe.set_terrain(False)
        self.assertEqual(self.globe.load_heights(), ["aws_terrarium"])
        with self.assertRaises(RuntimeError):
            self.globe.load_heights(heights_file=os.path.join(folder.name, "none.json"))

    def test_a_see_through_line_is_drawn_once(self):
        import numpy
        globe = cpp_impl.OffscreenGlobe(600, 400, 1.0)
        self.assertTrue(globe.is_valid(), globe.error())
        globe.fly_to(20.0, 60.0, 4_000_000.0, duration=0.0)
        self.assertTrue(globe.settle())
        empty = globe.render(False)[0][:, :, 1].astype(float)

        def opacity():
            self.assertTrue(globe.settle())
            return 1.0 - globe.render(False)[0][:, :, 1] / empty       # red covers the green
        turns = numpy.linspace(0.0, 2.0 * numpy.pi, 13)
        lines = {
            "over cells": ([(4.0 + 3.0 * k, 58.0 + k % 2 * 2.0, 200e3) for k in range(12)], None),
            "long": ([(5.0 + 30.0 * k / 5000, 60.0, 200e3) for k in range(5001)],
                     (numpy.eye(3), (0.0, 0.0, 0.0))),
            "closed": ([(20.0 + 9.0 * numpy.cos(t), 60.0 + 5.0 * numpy.sin(t), 200e3)
                        for t in turns[:-1]], None)}
        for name, (points, transform) in lines.items():
            globe.add_object(self.impl.ShapeItem(
                [points], closed=name == "closed", colour="#bfff0000", width=8.0,
                interpolation="straight", altitude_mode="ellipsoid", transform=transform), "line")
            drawn = opacity()
            self.assertGreater((drawn > 0.7).sum(), 1500, name)
            # 0.75, and what rounding adds where segments are far below a pixel; twice is 0.94
            self.assertLess(drawn.max(), 0.85, name)

    def test_a_symbol_on_a_slope_is_whole(self):
        tests = os.path.dirname(os.path.abspath(__file__))
        if tests not in sys.path:
            sys.path.insert(0, tests)
        from test_height_layer import make_coverage_gpkg, png_grey16
        folder = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(folder.cleanup)
        path = os.path.join(folder.name, "slope.gpkg")
        make_coverage_gpkg(path)
        # Up eastwards from 22.5 degrees east, 4000 m in 45 degrees
        slope = png_grey16(4, [200, 8200, 16200, 24200] * 4)
        with sqlite3.connect(path) as db:
            db.execute("UPDATE dem SET tile_data = ? WHERE zoom_level = 1", (slope,))
        db.close()
        globe = cpp_impl.OffscreenGlobe(300, 200, 1.0)
        self.assertTrue(globe.is_valid(), globe.error())
        globe.set_height_sources([path])
        globe.set_vertical_exaggeration(50.0)                     # about 1 in 9
        globe.set_terrain(True)
        globe.add_object(self.impl.PointSetItem([(25.0, 69.0)], symbol="square", size=80,
                                                colour="#ff0000"), "square")
        for tilt in (0.0, 40.0):
            globe.fly_to(25.0, 69.0, 100000.0, tilt=tilt, duration=0.0)
            self.assertTrue(globe.settle())
            image = globe.render_image()
            red = sum(image.pixelColor(x, y).name() == "#ff0000" for x in range(300)
                      for y in range(200))
            self.assertGreater(red, 6000, "tilt %g" % tilt)       # of 80 x 80, less the edge


def red_box_glb():
    """A glTF binary file: a red box 10 m wide and high, its base at the origin, in node
    "box" (double-sided; normals left to the reader)."""
    corners = [(x, y, z) for x in (-5.0, 5.0) for y in (0.0, 10.0) for z in (-5.0, 5.0)]
    faces = [(0, 1, 3, 2), (4, 6, 7, 5), (0, 4, 5, 1), (2, 3, 7, 6), (0, 2, 6, 4), (1, 5, 7, 3)]
    indices = [i for a, b, c, d in faces for i in (a, b, c, a, c, d)]
    data = (b"".join(struct.pack("<3f", *p) for p in corners)
            + struct.pack("<%dH" % len(indices), *indices))
    document = {
        "asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}],
        "nodes": [{"name": "box", "mesh": 0}],
        "meshes": [{"primitives": [{"attributes": {"POSITION": 0}, "indices": 1,
                                    "material": 0}]}],
        "materials": [{"doubleSided": True,
                       "pbrMetallicRoughness": {"baseColorFactor": [1, 0, 0, 1],
                                                "metallicFactor": 0}}],
        "accessors": [
            {"bufferView": 0, "componentType": 5126, "count": 8, "type": "VEC3",
             "min": [-5, 0, -5], "max": [5, 10, 5]},
            {"bufferView": 1, "componentType": 5123, "count": len(indices), "type": "SCALAR"}],
        "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 96},
                        {"buffer": 0, "byteOffset": 96, "byteLength": 2 * len(indices)}],
        "buffers": [{"byteLength": len(data)}]}
    text = json.dumps(document).encode("utf-8")
    text += b" " * (-len(text) % 4)
    data += b"\0" * (-len(data) % 4)
    length = 12 + 8 + len(text) + 8 + len(data)
    return (struct.pack("<4sII", b"glTF", 2, length)
            + struct.pack("<I4s", len(text), b"JSON") + text
            + struct.pack("<I4s", len(data), b"BIN\0") + data)


if __name__ == "__main__":
    unittest.main()
