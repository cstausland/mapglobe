// mapglobe.qt._qt: GlobeView (all of the globe but the widget) and the listener it
// reports to, for mapglobe.qt's GlobeWidget, and OffscreenGlobe (a GlobeView drawn off the
// screen) for mapglobe.qt's OffscreenGlobe. The object items it draws are mapglobe._core's:
// the two modules share their types.
//
// The Python GlobeWidget (mapglobe/qt/widget.py) is a PySide6 QRhiWidget: in
// initialize() and render() it hands GlobeView the addresses of its QRhi objects
// (shiboken6.getCppPointer), valid only for that call.
//
// The module links the same Qt as PySide6 (6.12.x): PySide6 is imported first, so its Qt
// libraries are the ones in the process.

#include "view_calls.hpp"

#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/core/globe_depth.hpp>
#include <mapglobe/core/globe_heights.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_stars.hpp>
#include <mapglobe/qt/globe_view.hpp>
#include <mapglobe/qt/offscreen_globe.hpp>

#include <pybind11/numpy.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace mq = mapglobe::qt;

using namespace mapglobe_python;

namespace {

/// Lets Python classes implement GlobeViewListener (the Python GlobeWidget turns these
/// into Qt signals). The overrides take the GIL: Qt's event loop may run without it.
class PyGlobeViewListener : public mq::GlobeViewListener {
public:
    using mq::GlobeViewListener::GlobeViewListener;

    void update_requested() override {
        PYBIND11_OVERRIDE(void, mq::GlobeViewListener, update_requested);
    }
    void status_changed(const std::string& text) override {
        PYBIND11_OVERRIDE(void, mq::GlobeViewListener, status_changed, text);
    }
    void view_changed() override { PYBIND11_OVERRIDE(void, mq::GlobeViewListener, view_changed); }
    void context_menu_requested(const std::string& object_id, double lon, double lat, double x,
                                double y) override {
        PYBIND11_OVERRIDE(void, mq::GlobeViewListener, context_menu_requested, object_id, lon, lat,
                          x, y);
    }
    void double_clicked(const std::string& object_id, double lon, double lat,
                        int modifiers) override {
        PYBIND11_OVERRIDE(void, mq::GlobeViewListener, double_clicked, object_id, lon, lat,
                          modifiers);
    }
    void empty_clicked(double lon, double lat) override {
        PYBIND11_OVERRIDE(void, mq::GlobeViewListener, empty_clicked, lon, lat);
    }
    void object_hovered(const std::string& object_id) override {
        PYBIND11_OVERRIDE(void, mq::GlobeViewListener, object_hovered, object_id);
    }
    void object_clicked(const std::string& object_id) override {
        PYBIND11_OVERRIDE(void, mq::GlobeViewListener, object_clicked, object_id);
    }
    void point_hovered(const std::string& object_id, long long index) override {
        PYBIND11_OVERRIDE(void, mq::GlobeViewListener, point_hovered, object_id, index);
    }
    void point_clicked(const std::string& object_id, long long index, double lon,
                       double lat) override {
        PYBIND11_OVERRIDE(void, mq::GlobeViewListener, point_clicked, object_id, index, lon, lat);
    }
    void handle_dragged(const std::string& handle_id, double lon, double lat) override {
        PYBIND11_OVERRIDE(void, mq::GlobeViewListener, handle_dragged, handle_id, lon, lat);
    }
    void handle_released(const std::string& handle_id, double lon, double lat) override {
        PYBIND11_OVERRIDE(void, mq::GlobeViewListener, handle_released, handle_id, lon, lat);
    }
    void handle_clicked(const std::string& handle_id) override {
        PYBIND11_OVERRIDE(void, mq::GlobeViewListener, handle_clicked, handle_id);
    }
    void handle_drag_refused(const std::string& handle_id) override {
        PYBIND11_OVERRIDE(void, mq::GlobeViewListener, handle_drag_refused, handle_id);
    }
    void ruler_changed() override { PYBIND11_OVERRIDE(void, mq::GlobeViewListener, ruler_changed); }
    void ruler_enabled_changed(bool on) override {
        PYBIND11_OVERRIDE(void, mq::GlobeViewListener, ruler_enabled_changed, on);
    }
    void pointer_shape(const std::string& shape) override {
        PYBIND11_OVERRIDE(void, mq::GlobeViewListener, pointer_shape, shape);
    }
};

} // namespace

PYBIND11_MODULE(_qt, m) {
    // The object items, the star catalogue and the height sources are _core's
    py::module_::import("mapglobe._core");
    m.doc() = "MapGlobe's globe with Qt: GlobeView, for mapglobe.qt's GlobeWidget";

    // ----------------------------------------------------------------- constants
    namespace gcam = mapglobe::globe_camera;
    m.attr("BUTTON_LEFT") = gcam::BUTTON_LEFT;
    m.attr("BUTTON_RIGHT") = gcam::BUTTON_RIGHT;
    m.attr("BUTTON_MIDDLE") = gcam::BUTTON_MIDDLE;
    m.attr("MOD_SHIFT") = gcam::MOD_SHIFT;
    m.attr("MOD_CTRL") = gcam::MOD_CTRL;
    m.attr("MOD_ALT") = gcam::MOD_ALT;
    m.attr("DEPTH_RANGE") = mapglobe::globe_depth::DEPTH_RANGE;
    m.attr("DEPTH_CLEAR") = mapglobe::globe_depth::DEPTH_CLEAR;
    m.attr("MAX_DEPTH_RATIO") = mapglobe::globe_depth::MAX_DEPTH_RATIO;
    m.def("format_lon_lat", &mq::format_lon_lat);
    m.def("format_distance", &mq::format_distance);

    bind_sqlite_info(m);

    // ----------------------------------------------------------------- GlobeView
    py::class_<mq::GlobeViewListener, PyGlobeViewListener>(
        m, "GlobeViewListener", "What GlobeView reports; subclass it and override the methods.")
        .def(py::init<>())
        .def("update_requested", &mq::GlobeViewListener::update_requested)
        .def("status_changed", &mq::GlobeViewListener::status_changed)
        .def("view_changed", &mq::GlobeViewListener::view_changed)
        .def("context_menu_requested", &mq::GlobeViewListener::context_menu_requested)
        .def("double_clicked", &mq::GlobeViewListener::double_clicked)
        .def("empty_clicked", &mq::GlobeViewListener::empty_clicked)
        .def("object_hovered", &mq::GlobeViewListener::object_hovered)
        .def("object_clicked", &mq::GlobeViewListener::object_clicked)
        .def("point_hovered", &mq::GlobeViewListener::point_hovered)
        .def("point_clicked", &mq::GlobeViewListener::point_clicked)
        .def("handle_dragged", &mq::GlobeViewListener::handle_dragged)
        .def("handle_released", &mq::GlobeViewListener::handle_released)
        .def("handle_clicked", &mq::GlobeViewListener::handle_clicked)
        .def("handle_drag_refused", &mq::GlobeViewListener::handle_drag_refused)
        .def("ruler_changed", &mq::GlobeViewListener::ruler_changed)
        .def("ruler_enabled_changed", &mq::GlobeViewListener::ruler_enabled_changed)
        .def("pointer_shape", &mq::GlobeViewListener::pointer_shape);

    py::class_<mq::GlobeView> view(m, "GlobeView", "All of the globe but the widget.");
    view.def(py::init([](const std::string& tiles_dir, const std::string& tile_set_name) {
                 return std::make_unique<mq::GlobeView>(QString::fromStdString(tiles_dir),
                                                        QString::fromStdString(tile_set_name));
             }),
             py::arg("tiles_dir") = "", py::arg("tile_set_name") = "")
        .def("set_listener", &mq::GlobeView::set_listener, py::arg("listener"),
             py::keep_alive<1, 2>())
        .def("notice", &mq::GlobeView::notice)
        // frames: QRhi objects as addresses (shiboken6.getCppPointer), valid for the call
        .def("initialize",
             [](mq::GlobeView& v, std::uintptr_t rhi, std::uintptr_t target, int sample_count,
                int width, int height) {
                 v.initialize(pointer<QRhi>(rhi), pointer<QRhiRenderTarget>(target), sample_count,
                              width, height);
             })
        .def("render",
             [](mq::GlobeView& v, std::uintptr_t cb, std::uintptr_t target) {
                 v.render(pointer<QRhiCommandBuffer>(cb), pointer<QRhiRenderTarget>(target));
             })
        .def("release_resources", &mq::GlobeView::release_resources)
        .def("shutdown", &mq::GlobeView::shutdown)
        // input
        .def("press", &mq::GlobeView::press)
        .def("move", &mq::GlobeView::move)
        .def("release", &mq::GlobeView::release)
        .def("double_click", &mq::GlobeView::double_click)
        .def("wheel", &mq::GlobeView::wheel)
        .def("key", &mq::GlobeView::key)
        .def("leave", &mq::GlobeView::leave)
        .def("pointer_shape", &mq::GlobeView::pointer_shape)
        // tile sets and layers
        .def("load_basemaps",
             [](mq::GlobeView& v, const std::string& dir) {
                 return v.load_basemaps(QString::fromStdString(dir));
             })
        .def("set_user_agent", &mq::GlobeView::set_user_agent)
        .def("object_at", &mq::GlobeView::object_at)
        .def("handle_drag_active", &mq::GlobeView::handle_drag_active)
        .def("set_device_pixel_ratio", &mq::GlobeView::set_device_pixel_ratio)
        .def(
            "load_heights",
            [](mq::GlobeView& v, const py::object& tiles_dir, const py::object& heights_file) {
                const auto qpath = [](const py::object& path) {
                    return path.is_none() ? QString() : QString::fromStdString(path_of(path));
                };
                return v.load_heights(qpath(tiles_dir), qpath(heights_file));
            },
            py::arg("tiles_dir") = "", py::arg("heights_file") = "")
        .def("heights_root", &mq::GlobeView::heights_root)
        .def("is_loading", &mq::GlobeView::is_loading)
        .def("is_busy", &mq::GlobeView::is_busy)
        .def("status_text", &mq::GlobeView::status_text)
        .def("graphics_info",
             [](const mq::GlobeView& v) {
                 const mq::GraphicsInfo info = v.graphics_info();
                 py::dict d;
                 d["backend"] = info.backend;
                 d["device"] = info.device;
                 d["device_type"] = info.device_type;
                 d["max_texture_size"] = info.max_texture_size;
                 d["frames"] = info.frames;
                 d["frame_ms"] = info.frame_ms;
                 return d;
             })
        .def("stats", [](mq::GlobeView& v) {
            const gs::FrameStats& s = v.scene().stats;
            py::dict d;
            d["tiles"] = s.tiles;
            d["draws"] = s.draws;
            d["line_segments"] = s.line_segments;
            d["points"] = s.points;
            d["triangles"] = s.triangles;
            d["slices"] = s.slices;
            d["near"] = s.near_plane;
            d["far"] = s.far_plane;
            d["max_level"] = s.max_level;
            d["textures"] = s.textures;
            d["loading"] = s.loading;
            d["build_ms"] = s.build_ms;
            return d;
        });
    bind_view_calls(view);

    // ----------------------------------------------------------------- OffscreenGlobe
    py::class_<mq::OffscreenGlobe>(m, "OffscreenGlobe",
                                   "A GlobeView drawn off the screen by a QRhi of its own.")
        .def(py::init([](int width, int height, double pixel_ratio, const std::string& tiles_dir,
                         const std::string& tile_set_name) {
                 return std::make_unique<mq::OffscreenGlobe>(width, height, pixel_ratio,
                                                             QString::fromStdString(tiles_dir),
                                                             QString::fromStdString(tile_set_name));
             }),
             py::arg("width"), py::arg("height"), py::arg("pixel_ratio") = 1.0,
             py::arg("tiles_dir") = "", py::arg("tile_set_name") = "")
        .def_property_readonly(
            "view", [](mq::OffscreenGlobe& g) -> mq::GlobeView& { return g.view(); },
            py::return_value_policy::reference_internal)
        .def("is_valid", &mq::OffscreenGlobe::is_valid)
        .def("error", &mq::OffscreenGlobe::error)
        .def("set_size", &mq::OffscreenGlobe::set_size, py::arg("width"), py::arg("height"),
             py::arg("pixel_ratio") = 1.0)
        .def("width", &mq::OffscreenGlobe::width)
        .def("height", &mq::OffscreenGlobe::height)
        .def("pixel_ratio", &mq::OffscreenGlobe::pixel_ratio)
        .def("settle", &mq::OffscreenGlobe::settle, py::arg("timeout_ms") = 30000)
        .def(
            "render",
            [](mq::OffscreenGlobe& g, bool ranges) {
                // (rgba: height x width x 4 uint8, ranges: height x width float32 or None)
                mq::OffscreenFrame frame = g.render(ranges);
                const auto h = static_cast<py::ssize_t>(frame.height);
                const auto w = static_cast<py::ssize_t>(frame.width);
                py::array_t<std::uint8_t> rgba({h, w, py::ssize_t{4}});
                std::copy(frame.rgba.begin(), frame.rgba.end(), rgba.mutable_data());
                py::object distances = py::none();
                if (!frame.ranges.empty()) {
                    py::array_t<float> out({h, w});
                    std::copy(frame.ranges.begin(), frame.ranges.end(), out.mutable_data());
                    distances = std::move(out);
                }
                return py::make_tuple(rgba, distances);
            },
            py::arg("ranges") = true);
}
