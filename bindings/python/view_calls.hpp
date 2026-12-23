// The globe's calls for Python, the same for every globe that has them: the Qt globe
// (mapglobe.qt._qt.GlobeView), where they are made at once, and the one shown in a page
// (mapglobe._core.RemoteGlobe), where they travel there as well.

#pragma once

#include "helpers.hpp"

#include <mapglobe/core/globe_heights.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_remote.hpp>
#include <mapglobe/core/globe_stars.hpp>
#include <mapglobe/core/globe_view.hpp>

#include <pybind11/numpy.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

namespace mapglobe_python {

namespace gh = mapglobe::globe_heights;
namespace gs = mapglobe::globe_scene;
using mapglobe::globe_view::GlobeView;

template <auto F, typename M>
struct Caller;
template <auto F, typename R, typename... A>
struct Caller<F, R (GlobeView::*)(A...)> {
    template <typename View>
    R operator()(View& view, A... args) const {
        if constexpr (std::is_same_v<View, mapglobe::globe_remote::RemoteGlobe>) {
            return view.template call<F>(args...);
        } else {
            return (static_cast<GlobeView&>(view).*F)(args...);
        }
    }
    template <typename View>
    static R run(View& view, A... args) {
        return Caller{}(view, args...);
    }
};
/// One of the globe's calls, on either globe: call<&GlobeView::set_time>(view, seconds).
template <auto F>
inline constexpr Caller<F, decltype(F)> call{};
/// The same as a function, with the arguments it has in C++.
template <typename View, auto F>
constexpr auto passed_on() {
    return &Caller<F, decltype(F)>::template run<View>;
}

/// Height sources: mapglobe.heights' HeightSource objects, or paths of store files (a
/// package as a source of its own, as mapglobe.heights.package_source makes one).
inline std::vector<gh::HeightSource> height_sources_of(const py::iterable& sources) {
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

inline py::dict view_state_dict(const gs::SavedView& v) {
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

inline gs::ViewState view_state_of(const py::dict& d) {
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

template <typename View>
void bind_view_calls(py::class_<View>& c) {
    c.def("available_tile_sets", &GlobeView::available_tile_sets)
        .def("tile_set_title", &GlobeView::tile_set_title)
        .def("set_layers", passed_on<View, &GlobeView::set_layers>())
        .def("layer_names", &GlobeView::layer_names)
        .def("set_layer_visible", passed_on<View, &GlobeView::set_layer_visible>())
        .def("set_layer_opacity", passed_on<View, &GlobeView::set_layer_opacity>())
        .def("set_layer_shading", passed_on<View, &GlobeView::set_layer_shading>())
        .def("set_pole_feather", passed_on<View, &GlobeView::set_pole_feather>())
        .def("attribution", &GlobeView::attribution)
        // lines and points
        .def(
            "add_lines",
            [](View& v, const std::string& name, const Doubles& lons, const Doubles& lats,
               const Int64s& starts, const std::string& colour, double width, double dash,
               double gap, double height, double densify) {
                call<&GlobeView::add_lines>(v, name, span_of(lons), span_of(lats), span_of(starts),
                                            colour, width, dash, gap, height, densify);
            },
            py::arg("name"), py::arg("lons"), py::arg("lats"), py::arg("starts"), py::arg("colour"),
            py::arg("width"), py::arg("dash"), py::arg("gap"), py::arg("height"),
            py::arg("densify"))
        .def("remove_lines", passed_on<View, &GlobeView::remove_lines>())
        .def("set_lines_visible", passed_on<View, &GlobeView::set_lines_visible>())
        .def("add_points",
             [](View& v, const std::string& name, const Doubles& lons, const Doubles& lats,
                const Doubles& heights, const std::string& colour, double size,
                const std::string& outline_colour, double outline_width) {
                 call<&GlobeView::add_points>(v, name, span_of(lons), span_of(lats),
                                              span_of(heights), colour, size, outline_colour,
                                              outline_width);
             })
        .def("remove_points", passed_on<View, &GlobeView::remove_points>())
        .def("set_points_visible", passed_on<View, &GlobeView::set_points_visible>())
        .def("set_coastlines", passed_on<View, &GlobeView::set_coastlines>(), py::arg("on"),
             py::arg("colour") = "#c0304050", py::arg("width") = 1.0)
        .def("set_graticule", passed_on<View, &GlobeView::set_graticule>())
        // objects
        // checked again: an item's fields may have changed since it was made
        .def(
            "add_object",
            [](View& v, const go::Item& item, const std::string& object_id) {
                go::validate(item);
                call<&GlobeView::add_object>(v, item, object_id);
            },
            py::arg("item"), py::arg("object_id"))
        .def("remove_object_id", passed_on<View, &GlobeView::remove_object_id>())
        .def("set_object_visible", passed_on<View, &GlobeView::set_object_visible>())
        .def("set_object_z", passed_on<View, &GlobeView::set_object_z>())
        .def("set_object_highlighted", passed_on<View, &GlobeView::set_object_highlighted>())
        .def(
            "set_object_pose",
            [](View& v, const std::string& object_id, double lon, double lat, double alt,
               double heading, double pitch, double roll) {
                call<&GlobeView::set_object_pose>(v, object_id,
                                                  {lon, lat, alt, heading, pitch, roll});
            },
            py::arg("object_id"), py::arg("lon"), py::arg("lat"), py::arg("alt") = 0.0,
            py::arg("heading") = 0.0, py::arg("pitch") = 0.0, py::arg("roll") = 0.0)
        .def(
            "set_object_poses",
            [](View& v, const std::vector<std::string>& object_ids, const Doubles& lons,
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
                call<&GlobeView::set_object_poses>(v, object_ids, poses);
            },
            py::arg("object_ids"), py::arg("lons"), py::arg("lats"), py::arg("alts") = py::none(),
            py::arg("headings") = py::none(), py::arg("pitches") = py::none(),
            py::arg("rolls") = py::none())
        .def("set_object_range", passed_on<View, &GlobeView::set_object_range>(),
             py::arg("object_id"), py::arg("start"), py::arg("end"))
        .def(
            "set_object_ranges",
            [](View& v, const std::vector<std::string>& object_ids, const Doubles& starts,
               const Doubles& ends) {
                const auto n = static_cast<py::ssize_t>(object_ids.size());
                for (const Doubles* values : {&starts, &ends}) {
                    if (values->ndim() != 1 || values->shape(0) != n) {
                        throw std::invalid_argument(
                            "set_object_ranges needs one value for each object");
                    }
                }
                call<&GlobeView::set_object_ranges>(
                    v, object_ids, std::span<const double>(starts.data(), object_ids.size()),
                    std::span<const double>(ends.data(), object_ids.size()));
            },
            py::arg("object_ids"), py::arg("starts"), py::arg("ends"))
        .def(
            "set_object_transform",
            [](View& v, const std::string& object_id, const py::object& rotation,
               const py::object& translation) {
                if (rotation.is_none() && translation.is_none()) {
                    call<&GlobeView::set_object_transform>(v, object_id, std::nullopt);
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
                call<&GlobeView::set_object_transform>(v, object_id, t);
            },
            py::arg("object_id"), py::arg("rotation") = py::none(),
            py::arg("translation") = py::none())
        .def(
            "set_object_transforms",
            [](View& v, const std::vector<std::string>& object_ids, const Doubles& rotations,
               const std::optional<Doubles>& translations) {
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
                call<&GlobeView::set_object_transforms>(v, object_ids, transforms);
            },
            py::arg("object_ids"), py::arg("rotations"), py::arg("translations") = py::none())
        .def(
            "set_segments",
            [](View& v, const std::string& object_id, const Doubles& starts, const Doubles& ends,
               const py::object& colours, double width) {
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
                call<&GlobeView::set_segments>(v, object_id, points(starts), points(ends),
                                               strings_of(colours), width);
            },
            py::arg("object_id"), py::arg("starts"), py::arg("ends"), py::arg("colours"),
            py::arg("width") = 2.0)
        .def(
            "set_object_points",
            [](View& v, const std::string& object_id, const Doubles& lons, const Doubles& lats,
               const std::optional<Doubles>& alts) {
                call<&GlobeView::set_object_points>(v, object_id, span_of(lons), span_of(lats),
                                                    alts ? span_of(*alts)
                                                         : std::span<const double>{});
            },
            py::arg("object_id"), py::arg("lons"), py::arg("lats"), py::arg("alts") = py::none())
        .def(
            "set_grid_values",
            [](View& v, const std::string& object_id,
               const py::array_t<float, py::array::c_style | py::array::forcecast>& levels) {
                if (levels.ndim() != 2) {
                    throw py::value_error(
                        "a grid's levels are rows x cols: a 2D array or a list of rows");
                }
                call<&GlobeView::set_grid_values>(
                    v, object_id,
                    std::span<const float>(levels.data(), static_cast<std::size_t>(levels.size())));
            },
            py::arg("object_id"), py::arg("levels"))
        .def("object_ids", &GlobeView::object_ids)
        .def("set_tile_download_enabled", passed_on<View, &GlobeView::set_tile_download_enabled>())
        .def("tile_download_enabled", &GlobeView::tile_download_enabled)
        // editing
        .def("set_handles", passed_on<View, &GlobeView::set_handles>())
        .def("set_selected_handle", passed_on<View, &GlobeView::set_selected_handle>())
        .def("set_fixed_handles", passed_on<View, &GlobeView::set_fixed_handles>())
        .def("move_handle", passed_on<View, &GlobeView::move_handle>())
        .def("clear_handles", passed_on<View, &GlobeView::clear_handles>())
        .def("handle_ids", &GlobeView::handle_ids)
        .def("cancel_handle_drag", passed_on<View, &GlobeView::cancel_handle_drag>())
        .def("set_handle_guides", passed_on<View, &GlobeView::set_handle_guides>())
        .def("set_ruler_enabled", passed_on<View, &GlobeView::set_ruler_enabled>())
        .def("ruler_enabled", &GlobeView::ruler_enabled)
        .def("set_ruler", passed_on<View, &GlobeView::set_ruler>(), py::arg("lon1"),
             py::arg("lat1"), py::arg("lon2"), py::arg("lat2"), py::arg("measuring") = false)
        .def("start_ruler", passed_on<View, &GlobeView::start_ruler>())
        .def("clear_ruler", passed_on<View, &GlobeView::clear_ruler>())
        .def("ruler",
             [](const View& v) -> py::object {
                 const auto r = v.ruler();
                 if (!r) {
                     return py::none();
                 }
                 return py::make_tuple(r->lon1, r->lat1, r->lon2, r->lat2, r->distance, r->azimuth);
             })
        .def("ruler_measuring", &GlobeView::ruler_measuring)
        .def("ruler_escape", passed_on<View, &GlobeView::ruler_escape>())
        // overlays
        .def(
            "set_overlay_rgba",
            [](View& v, const std::string& name, int width, int height, const py::bytes& rgba,
               const std::string& corner, double margin) {
                const std::string_view bytes = rgba;
                if (bytes.size() != static_cast<std::size_t>(width) * height * 4) {
                    throw py::value_error("rgba must hold width x height x 4 bytes");
                }
                call<&GlobeView::set_overlay_rgba>(
                    v, name, width, height,
                    std::span<const std::uint8_t>(
                        reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()),
                    corner, margin);
            },
            py::arg("name"), py::arg("width"), py::arg("height"), py::arg("rgba"),
            py::arg("corner") = "bottom-right", py::arg("margin") = 8.0)
        .def("remove_overlay", passed_on<View, &GlobeView::remove_overlay>())
        .def("set_attribution_overlay", passed_on<View, &GlobeView::set_attribution_overlay>())
        // the view
        .def("center_on", passed_on<View, &GlobeView::center_on>())
        .def("set_sky", passed_on<View, &GlobeView::set_sky>(), py::arg("on"),
             py::arg("zenith") = py::none(), py::arg("horizon") = py::none(),
             py::arg("height_scale") = py::none())
        .def("fly_to", passed_on<View, &GlobeView::fly_to>(), py::arg("lon"), py::arg("lat"),
             py::arg("range_m"), py::arg("heading") = 0.0, py::arg("tilt") = 0.0,
             py::arg("duration") = -1.0)
        .def("zoom_to_bbox", passed_on<View, &GlobeView::zoom_to_bbox>())
        .def("follow_object", passed_on<View, &GlobeView::follow_object>(), py::arg("object_id"),
             py::arg("range_m") = py::none(), py::arg("heading") = py::none(),
             py::arg("tilt") = py::none(), py::arg("turn") = false, py::arg("duration") = -1.0)
        .def("stop_following", passed_on<View, &GlobeView::stop_following>())
        .def("followed_object", &GlobeView::followed_object)
        .def("view_state", [](const View& v) { return view_state_dict(v.view_state()); })
        .def("apply_view_state",
             [](View& v, const py::dict& state) {
                 call<&GlobeView::apply_view_state>(v, view_state_of(state));
             })
        .def("set_lighting", passed_on<View, &GlobeView::set_lighting>())
        .def("lighting", &GlobeView::lighting)
        .def("set_night_brightness", passed_on<View, &GlobeView::set_night_brightness>())
        .def("night_brightness", &GlobeView::night_brightness)
        .def("set_sun_follows_camera", passed_on<View, &GlobeView::set_sun_follows_camera>())
        .def("sun_follows_camera", &GlobeView::sun_follows_camera)
        .def("set_shadows", passed_on<View, &GlobeView::set_shadows>())
        .def("shadows", &GlobeView::shadows)
        .def("set_shadow_distance", passed_on<View, &GlobeView::set_shadow_distance>())
        .def("shadow_distance", &GlobeView::shadow_distance)
        .def("set_stars", passed_on<View, &GlobeView::set_stars>(), py::arg("on"),
             py::arg("brightness") = py::none())
        .def("stars", &GlobeView::stars)
        .def("star_brightness", &GlobeView::star_brightness)
        .def("set_star_catalogue", passed_on<View, &GlobeView::set_star_catalogue>())
        .def("set_time", passed_on<View, &GlobeView::set_time>(),
             py::arg("unix_seconds") = py::none())
        .def("time", &GlobeView::time)
        // terrain and vertical exaggeration
        .def("set_terrain", passed_on<View, &GlobeView::set_terrain>())
        .def("terrain", &GlobeView::terrain)
        .def(
            "set_height_sources",
            [](View& v, const py::iterable& sources, const py::object& root) {
                call<&GlobeView::set_height_sources>(
                    v, height_sources_of(sources), root.is_none() ? std::string() : path_of(root));
            },
            py::arg("sources"), py::arg("root") = "")
        .def("height_sources", &GlobeView::height_sources)
        .def("set_vertical_exaggeration", passed_on<View, &GlobeView::set_vertical_exaggeration>())
        .def("vertical_exaggeration", &GlobeView::vertical_exaggeration)
        .def("set_field_of_view", passed_on<View, &GlobeView::set_field_of_view>())
        .def("field_of_view", &GlobeView::field_of_view)
        .def(
            "set_camera_pose",
            [](View& v, std::array<double, 3> eye, std::array<double, 3> forward,
               std::array<double, 3> up) {
                call<&GlobeView::set_camera_pose>(v, {eye[0], eye[1], eye[2]},
                                                  {forward[0], forward[1], forward[2]},
                                                  {up[0], up[1], up[2]});
            },
            py::arg("eye"), py::arg("forward"), py::arg("up"))
        .def("camera_pose",
             [](const View& v) {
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
        .def("set_camera_input", passed_on<View, &GlobeView::set_camera_input>())
        .def("camera_input", &GlobeView::camera_input)
        .def("set_max_distance", passed_on<View, &GlobeView::set_max_distance>())
        .def("max_distance", &GlobeView::max_distance)
        .def(
            "set_star_rotation",
            [](View& v, std::optional<std::array<std::array<double, 3>, 3>> rows) {
                if (!rows) {
                    call<&GlobeView::set_star_rotation>(v, std::nullopt);
                    return;
                }
                mapglobe::Mat3 m;
                for (int r = 0; r < 3; ++r) {
                    for (int c = 0; c < 3; ++c) {
                        m.m[r][c] =
                            (*rows)[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)];
                    }
                }
                call<&GlobeView::set_star_rotation>(v, m);
            },
            py::arg("j2000_to_ecef"))
        .def("set_double_click_zoom", passed_on<View, &GlobeView::set_double_click_zoom>())
        .def("set_inertia", passed_on<View, &GlobeView::set_inertia>())
        .def("set_keep_north", passed_on<View, &GlobeView::set_keep_north>())
        .def("keep_north", &GlobeView::keep_north)
        .def("set_depth_slicing", passed_on<View, &GlobeView::set_depth_slicing>())
        .def("set_tile_edges", passed_on<View, &GlobeView::set_tile_edges>());
}

} // namespace mapglobe_python
