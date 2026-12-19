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

#include "helpers.hpp"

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

namespace gh = mapglobe::globe_heights;
namespace gs = mapglobe::globe_scene;
namespace mq = mapglobe::qt;

using namespace mapglobe_python;

namespace {

/// Height sources: mapglobe.heights' HeightSource objects, or paths of store files (a
/// package as a source of its own, as mapglobe.heights.package_source makes one).
std::vector<gh::HeightSource> height_sources_of(const py::iterable& sources) {
    std::vector<gh::HeightSource> out;
    for (py::handle s : sources) {
        if (py::isinstance<gh::HeightSource>(s)) {
            out.push_back(s.cast<gh::HeightSource>());
        } else if (py::isinstance<py::str>(s) || py::isinstance<py::bytes>(s) ||
                   py::hasattr(s, "__fspath__")) {
            out.push_back(gh::package_source(path_of(s)));
        } else {
            throw py::type_error("a height source is a mapglobe.heights.HeightSource or the "
                                 "path of a store file");
        }
    }
    return out;
}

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

py::dict view_state_dict(const gs::SavedView& v) {
    py::dict d;
    d["lon"] = v.camera.lon;
    d["lat"] = v.camera.lat;
    d["height"] = v.camera.height;
    d["heading"] = v.camera.heading;
    d["tilt"] = v.camera.tilt;
    if (v.camera.roll != 0.0) {
        d["roll"] = v.camera.roll; // only a camera placed from outside has one
    }
    d["lit"] = v.lit;
    return d;
}

gs::ViewState view_state_of(const py::dict& d) {
    gs::ViewState state;
    auto field = [&](const char* key, std::optional<double>& value) {
        if (d.contains(key)) {
            value = py::float_(d[key]);
        }
    };
    field("lon", state.lon);
    field("lat", state.lat);
    field("height", state.height);
    field("heading", state.heading);
    field("tilt", state.tilt);
    field("roll", state.roll);
    if (d.contains("lit")) {
        state.lit = py::bool_(d["lit"]);
    }
    return state;
}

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

    py::class_<mq::GlobeView>(m, "GlobeView", "All of the globe but the widget.")
        .def(py::init([](const std::string& tiles_dir, const std::string& tile_set_name) {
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
        .def("available_tile_sets", &mq::GlobeView::available_tile_sets)
        .def("tile_set_title", &mq::GlobeView::tile_set_title)
        .def("set_layers", &mq::GlobeView::set_layers)
        .def("layer_names", &mq::GlobeView::layer_names)
        .def("set_layer_visible", &mq::GlobeView::set_layer_visible)
        .def("set_layer_opacity", &mq::GlobeView::set_layer_opacity)
        .def("set_layer_shading", &mq::GlobeView::set_layer_shading)
        .def("set_pole_feather", &mq::GlobeView::set_pole_feather)
        .def("set_user_agent", &mq::GlobeView::set_user_agent)
        .def("attribution", &mq::GlobeView::attribution)
        // lines and points
        .def(
            "add_lines",
            [](mq::GlobeView& v, const std::string& name, const Doubles& lons, const Doubles& lats,
               const Int64s& starts, const std::string& colour, double width, double dash,
               double gap, double height, double densify) {
                v.add_lines(name, span_of(lons), span_of(lats), span_of(starts), colour, width,
                            dash, gap, height, densify);
            },
            py::arg("name"), py::arg("lons"), py::arg("lats"), py::arg("starts"), py::arg("colour"),
            py::arg("width"), py::arg("dash"), py::arg("gap"), py::arg("height"),
            py::arg("densify"))
        .def("remove_lines", &mq::GlobeView::remove_lines)
        .def("set_lines_visible", &mq::GlobeView::set_lines_visible)
        .def("add_points",
             [](mq::GlobeView& v, const std::string& name, const Doubles& lons, const Doubles& lats,
                const Doubles& heights, const std::string& colour, double size,
                const std::string& outline_colour, double outline_width) {
                 v.add_points(name, span_of(lons), span_of(lats), span_of(heights), colour, size,
                              outline_colour, outline_width);
             })
        .def("remove_points", &mq::GlobeView::remove_points)
        .def("set_points_visible", &mq::GlobeView::set_points_visible)
        .def("set_coastlines", &mq::GlobeView::set_coastlines, py::arg("on"),
             py::arg("colour") = "#c0304050", py::arg("width") = 1.0)
        .def("set_graticule", &mq::GlobeView::set_graticule)
        // objects
        // checked again: an item's fields may have changed since it was made
        .def(
            "add_object",
            [](mq::GlobeView& v, const go::Item& item, const std::string& object_id) {
                go::validate(item);
                v.add_object(item, object_id);
            },
            py::arg("item"), py::arg("object_id"))
        .def("remove_object_id", &mq::GlobeView::remove_object_id)
        .def("set_object_visible", &mq::GlobeView::set_object_visible)
        .def("set_object_z", &mq::GlobeView::set_object_z)
        .def("set_object_highlighted", &mq::GlobeView::set_object_highlighted)
        .def(
            "set_object_pose",
            [](mq::GlobeView& v, const std::string& object_id, double lon, double lat, double alt,
               double heading, double pitch, double roll) {
                v.set_object_pose(object_id, {lon, lat, alt, heading, pitch, roll});
            },
            py::arg("object_id"), py::arg("lon"), py::arg("lat"), py::arg("alt") = 0.0,
            py::arg("heading") = 0.0, py::arg("pitch") = 0.0, py::arg("roll") = 0.0)
        .def(
            "set_object_poses",
            [](mq::GlobeView& v, const std::vector<std::string>& object_ids, const Doubles& lons,
               const Doubles& lats, const std::optional<Doubles>& alts,
               const std::optional<Doubles>& headings, const std::optional<Doubles>& pitches,
               const std::optional<Doubles>& rolls) {
                const auto n = static_cast<py::ssize_t>(object_ids.size());
                const auto one_each = [&](const std::optional<Doubles>& values) {
                    if (values && (values->ndim() != 1 || values->shape(0) != n)) {
                        throw std::invalid_argument(
                            "set_object_poses needs one value for each object");
                    }
                    return values ? values->data() : nullptr;
                };
                const double* lon = one_each(lons);
                const double* lat = one_each(lats);
                const double* alt = one_each(alts);
                const double* heading = one_each(headings);
                const double* pitch = one_each(pitches);
                const double* roll = one_each(rolls);
                std::vector<go::Pose> poses(object_ids.size());
                for (std::size_t i = 0; i < poses.size(); ++i) {
                    poses[i] = {lon[i],
                                lat[i],
                                alt ? alt[i] : 0.0,
                                heading ? heading[i] : 0.0,
                                pitch ? pitch[i] : 0.0,
                                roll ? roll[i] : 0.0};
                }
                v.set_object_poses(object_ids, poses);
            },
            py::arg("object_ids"), py::arg("lons"), py::arg("lats"), py::arg("alts") = py::none(),
            py::arg("headings") = py::none(), py::arg("pitches") = py::none(),
            py::arg("rolls") = py::none())
        .def("set_object_range", &mq::GlobeView::set_object_range, py::arg("object_id"),
             py::arg("start"), py::arg("end"))
        .def(
            "set_object_ranges",
            [](mq::GlobeView& v, const std::vector<std::string>& object_ids, const Doubles& starts,
               const Doubles& ends) {
                const auto n = static_cast<py::ssize_t>(object_ids.size());
                for (const Doubles* values : {&starts, &ends}) {
                    if (values->ndim() != 1 || values->shape(0) != n) {
                        throw std::invalid_argument(
                            "set_object_ranges needs one value for each object");
                    }
                }
                v.set_object_ranges(object_ids,
                                    std::span<const double>(starts.data(), object_ids.size()),
                                    std::span<const double>(ends.data(), object_ids.size()));
            },
            py::arg("object_ids"), py::arg("starts"), py::arg("ends"))
        .def(
            "set_object_transform",
            [](mq::GlobeView& v, const std::string& object_id, const py::object& rotation,
               const py::object& translation) {
                if (rotation.is_none() && translation.is_none()) {
                    v.set_object_transform(object_id, std::nullopt);
                    return;
                }
                go::Transform t;
                if (!rotation.is_none()) {
                    t = *transform_of(py::make_tuple(rotation, py::make_tuple(0.0, 0.0, 0.0)));
                }
                if (!translation.is_none()) {
                    const std::array<double, 3> s = numbers_of<3>(translation, "a translation");
                    t.translation = {s[0], s[1], s[2]};
                }
                v.set_object_transform(object_id, t);
            },
            py::arg("object_id"), py::arg("rotation") = py::none(),
            py::arg("translation") = py::none())
        .def(
            "set_object_transforms",
            [](mq::GlobeView& v, const std::vector<std::string>& object_ids,
               const Doubles& rotations, const std::optional<Doubles>& translations) {
                const auto n = static_cast<py::ssize_t>(object_ids.size());
                if (rotations.ndim() != 3 || rotations.shape(0) != n || rotations.shape(1) != 3 ||
                    rotations.shape(2) != 3) {
                    throw std::invalid_argument(
                        "set_object_transforms needs a 3 x 3 rotation for each object");
                }
                if (translations && (translations->ndim() != 2 || translations->shape(0) != n ||
                                     translations->shape(1) != 3)) {
                    throw std::invalid_argument(
                        "set_object_transforms needs a translation of 3 numbers for each object");
                }
                const double* r = rotations.data();
                const double* t = translations ? translations->data() : nullptr;
                std::vector<go::Transform> transforms(object_ids.size());
                for (std::size_t i = 0; i < transforms.size(); ++i) {
                    for (std::size_t k = 0; k < 9; ++k) {
                        transforms[i].rotation.m[k / 3][k % 3] = r[i * 9 + k];
                    }
                    if (t != nullptr) {
                        transforms[i].translation = {t[i * 3], t[i * 3 + 1], t[i * 3 + 2]};
                    }
                }
                v.set_object_transforms(object_ids, transforms);
            },
            py::arg("object_ids"), py::arg("rotations"), py::arg("translations") = py::none())
        .def(
            "set_segments",
            [](mq::GlobeView& v, const std::string& object_id, const Doubles& starts,
               const Doubles& ends, const py::object& colours, double width) {
                const auto points = [](const Doubles& a) {
                    std::vector<go::GeoPoint> out;
                    if (a.size() == 0) {
                        return out;
                    }
                    if (a.ndim() != 2 || a.shape(1) != 3) {
                        throw std::invalid_argument(
                            "set_segments needs (lon, lat, height) for each end");
                    }
                    out.resize(static_cast<std::size_t>(a.shape(0)));
                    const double* d = a.data();
                    for (std::size_t i = 0; i < out.size(); ++i) {
                        out[i] = {d[i * 3], d[i * 3 + 1], d[i * 3 + 2]};
                    }
                    return out;
                };
                v.set_segments(object_id, points(starts), points(ends), strings_of(colours), width);
            },
            py::arg("object_id"), py::arg("starts"), py::arg("ends"), py::arg("colours"),
            py::arg("width") = 2.0)
        .def(
            "set_object_points",
            [](mq::GlobeView& v, const std::string& object_id, const Doubles& lons,
               const Doubles& lats, const std::optional<Doubles>& alts) {
                v.set_object_points(object_id, span_of(lons), span_of(lats),
                                    alts ? span_of(*alts) : std::span<const double>{});
            },
            py::arg("object_id"), py::arg("lons"), py::arg("lats"), py::arg("alts") = py::none())
        .def(
            "set_grid_values",
            [](mq::GlobeView& v, const std::string& object_id,
               const py::array_t<float, py::array::c_style | py::array::forcecast>& levels) {
                if (levels.ndim() != 2) {
                    throw py::value_error(
                        "a grid's levels are rows x cols: a 2D array or a list of rows");
                }
                v.set_grid_values(
                    object_id,
                    std::span<const float>(levels.data(), static_cast<std::size_t>(levels.size())));
            },
            py::arg("object_id"), py::arg("levels"))
        .def("object_ids", &mq::GlobeView::object_ids)
        .def("object_at", &mq::GlobeView::object_at)
        .def("set_tile_download_enabled", &mq::GlobeView::set_tile_download_enabled)
        .def("tile_download_enabled", &mq::GlobeView::tile_download_enabled)
        // editing
        .def("set_handles", &mq::GlobeView::set_handles)
        .def("set_selected_handle", &mq::GlobeView::set_selected_handle)
        .def("set_fixed_handles", &mq::GlobeView::set_fixed_handles)
        .def("move_handle", &mq::GlobeView::move_handle)
        .def("clear_handles", &mq::GlobeView::clear_handles)
        .def("handle_ids", &mq::GlobeView::handle_ids)
        .def("handle_drag_active", &mq::GlobeView::handle_drag_active)
        .def("cancel_handle_drag", &mq::GlobeView::cancel_handle_drag)
        .def("set_handle_guides", &mq::GlobeView::set_handle_guides)
        .def("set_ruler_enabled", &mq::GlobeView::set_ruler_enabled)
        .def("ruler_enabled", &mq::GlobeView::ruler_enabled)
        .def("set_ruler", &mq::GlobeView::set_ruler, py::arg("lon1"), py::arg("lat1"),
             py::arg("lon2"), py::arg("lat2"), py::arg("measuring") = false)
        .def("start_ruler", &mq::GlobeView::start_ruler)
        .def("clear_ruler", &mq::GlobeView::clear_ruler)
        .def("ruler",
             [](const mq::GlobeView& v) -> py::object {
                 const auto r = v.ruler();
                 if (!r) {
                     return py::none();
                 }
                 return py::make_tuple(r->lon1, r->lat1, r->lon2, r->lat2, r->distance, r->azimuth);
             })
        .def("ruler_measuring", &mq::GlobeView::ruler_measuring)
        .def("ruler_escape", &mq::GlobeView::ruler_escape)
        // overlays
        .def(
            "set_overlay_rgba",
            [](mq::GlobeView& v, const std::string& name, int width, int height,
               const py::bytes& rgba, const std::string& corner, double margin) {
                const std::string_view bytes = rgba;
                if (bytes.size() != static_cast<std::size_t>(width) * height * 4) {
                    throw py::value_error("rgba must hold width x height x 4 bytes");
                }
                v.set_overlay_rgba(
                    name, width, height,
                    std::span<const std::uint8_t>(
                        reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()),
                    corner, margin);
            },
            py::arg("name"), py::arg("width"), py::arg("height"), py::arg("rgba"),
            py::arg("corner") = "bottom-right", py::arg("margin") = 8.0)
        .def("remove_overlay", &mq::GlobeView::remove_overlay)
        .def("set_attribution_overlay", &mq::GlobeView::set_attribution_overlay)
        .def("set_device_pixel_ratio", &mq::GlobeView::set_device_pixel_ratio)
        // the view
        .def("center_on", &mq::GlobeView::center_on)
        .def("set_sky", &mq::GlobeView::set_sky, py::arg("on"), py::arg("zenith") = py::none(),
             py::arg("horizon") = py::none(), py::arg("height_scale") = py::none())
        .def("fly_to", &mq::GlobeView::fly_to, py::arg("lon"), py::arg("lat"), py::arg("range_m"),
             py::arg("heading") = 0.0, py::arg("tilt") = 0.0, py::arg("duration") = -1.0)
        .def("zoom_to_bbox", &mq::GlobeView::zoom_to_bbox)
        .def("follow_object", &mq::GlobeView::follow_object, py::arg("object_id"),
             py::arg("range_m") = py::none(), py::arg("heading") = py::none(),
             py::arg("tilt") = py::none(), py::arg("turn") = false, py::arg("duration") = -1.0)
        .def("stop_following", &mq::GlobeView::stop_following)
        .def("followed_object", &mq::GlobeView::followed_object)
        .def("view_state", [](const mq::GlobeView& v) { return view_state_dict(v.view_state()); })
        .def("apply_view_state",
             [](mq::GlobeView& v, const py::dict& state) {
                 v.apply_view_state(view_state_of(state));
             })
        .def("set_lighting", &mq::GlobeView::set_lighting)
        .def("lighting", &mq::GlobeView::lighting)
        .def("set_night_brightness", &mq::GlobeView::set_night_brightness)
        .def("night_brightness", &mq::GlobeView::night_brightness)
        .def("set_sun_follows_camera", &mq::GlobeView::set_sun_follows_camera)
        .def("sun_follows_camera", &mq::GlobeView::sun_follows_camera)
        .def("set_shadows", &mq::GlobeView::set_shadows)
        .def("shadows", &mq::GlobeView::shadows)
        .def("set_shadow_distance", &mq::GlobeView::set_shadow_distance)
        .def("shadow_distance", &mq::GlobeView::shadow_distance)
        .def("set_stars", &mq::GlobeView::set_stars, py::arg("on"),
             py::arg("brightness") = py::none())
        .def("stars", &mq::GlobeView::stars)
        .def("star_brightness", &mq::GlobeView::star_brightness)
        .def("set_star_catalogue", &mq::GlobeView::set_star_catalogue)
        .def("set_time", &mq::GlobeView::set_time, py::arg("unix_seconds") = py::none())
        .def("time", &mq::GlobeView::time)
        // terrain and vertical exaggeration
        .def("set_terrain", &mq::GlobeView::set_terrain)
        .def("terrain", &mq::GlobeView::terrain)
        .def(
            "load_heights",
            [](mq::GlobeView& v, const py::object& tiles_dir, const py::object& heights_file) {
                const auto qpath = [](const py::object& path) {
                    return path.is_none() ? QString() : QString::fromStdString(path_of(path));
                };
                return v.load_heights(qpath(tiles_dir), qpath(heights_file));
            },
            py::arg("tiles_dir") = "", py::arg("heights_file") = "")
        .def(
            "set_height_sources",
            [](mq::GlobeView& v, const py::iterable& sources, const py::object& root) {
                v.set_height_sources(height_sources_of(sources),
                                     root.is_none() ? std::string() : path_of(root));
            },
            py::arg("sources"), py::arg("root") = "")
        .def("height_sources", &mq::GlobeView::height_sources)
        .def("heights_root", &mq::GlobeView::heights_root)
        .def("set_vertical_exaggeration", &mq::GlobeView::set_vertical_exaggeration)
        .def("vertical_exaggeration", &mq::GlobeView::vertical_exaggeration)
        .def("set_field_of_view", &mq::GlobeView::set_field_of_view)
        .def("field_of_view", &mq::GlobeView::field_of_view)
        .def(
            "set_camera_pose",
            [](mq::GlobeView& v, std::array<double, 3> eye, std::array<double, 3> forward,
               std::array<double, 3> up) {
                v.set_camera_pose({eye[0], eye[1], eye[2]}, {forward[0], forward[1], forward[2]},
                                  {up[0], up[1], up[2]});
            },
            py::arg("eye"), py::arg("forward"), py::arg("up"))
        .def("camera_pose",
             [](const mq::GlobeView& v) {
                 const auto pose = v.camera_pose();
                 const auto t = [](mapglobe::Vec3 p) {
                     return py::make_tuple(p.x, p.y, p.z);
                 };
                 py::dict d;
                 d["eye"] = t(pose.eye);
                 d["forward"] = t(pose.forward);
                 d["up"] = t(pose.cam_up);
                 return d;
             })
        .def("set_camera_input", &mq::GlobeView::set_camera_input)
        .def("camera_input", &mq::GlobeView::camera_input)
        .def("set_max_distance", &mq::GlobeView::set_max_distance)
        .def("max_distance", &mq::GlobeView::max_distance)
        .def(
            "set_star_rotation",
            [](mq::GlobeView& v, std::optional<std::array<std::array<double, 3>, 3>> rows) {
                if (!rows) {
                    v.set_star_rotation(std::nullopt);
                    return;
                }
                mapglobe::Mat3 m;
                for (int r = 0; r < 3; ++r) {
                    for (int c = 0; c < 3; ++c) {
                        m.m[r][c] =
                            (*rows)[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)];
                    }
                }
                v.set_star_rotation(m);
            },
            py::arg("j2000_to_ecef"))
        .def("set_double_click_zoom", &mq::GlobeView::set_double_click_zoom)
        .def("set_inertia", &mq::GlobeView::set_inertia)
        .def("set_keep_north", &mq::GlobeView::set_keep_north)
        .def("keep_north", &mq::GlobeView::keep_north)
        .def("set_depth_slicing", &mq::GlobeView::set_depth_slicing)
        .def("set_tile_edges", &mq::GlobeView::set_tile_edges)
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
