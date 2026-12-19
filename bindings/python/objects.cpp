// The object items, their frames and moves, the outlines a 2D map draws and the star
// catalogue, in mapglobe._core (no Qt).

#include "helpers.hpp"

#include <mapglobe/core/globe_grids.hpp>
#include <mapglobe/core/globe_models.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_outlines.hpp>
#include <mapglobe/core/globe_stars.hpp>

#include <pybind11/numpy.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace gg = mapglobe::globe_grids;
namespace gm = mapglobe::globe_models;
namespace gol = mapglobe::globe_outlines;
namespace gst = mapglobe::globe_stars;

namespace mapglobe_python {

namespace {

using Floats = py::array_t<float, py::array::c_style | py::array::forcecast>;

/// A grid's levels, rows x cols: a 2D array or a list of rows (None or NaN: no level).
void set_levels(go::GridItem& item, const Floats& levels) {
    if (levels.ndim() != 2) {
        throw py::value_error("a grid's levels are rows x cols: a 2D array or a list of rows");
    }
    item.rows = static_cast<int>(levels.shape(0));
    item.cols = static_cast<int>(levels.shape(1));
    item.levels.assign(levels.data(), levels.data() + levels.size());
}

/// A 3D grid's levels, layers x rows x cols: a 3D array or nested lists (NaN: no level).
void set_levels(go::Grid3DItem& item, const Floats& levels) {
    if (levels.ndim() != 3) {
        throw py::value_error("a 3D grid's levels are layers x rows x cols: a 3D array or "
                              "nested lists");
    }
    item.rows = static_cast<int>(levels.shape(1));
    item.cols = static_cast<int>(levels.shape(2));
    item.levels.assign(levels.data(), levels.data() + levels.size());
}

/// A 3D grid's layers as its levels hold them.
py::ssize_t layers_of(const go::Grid3DItem& item) {
    const std::size_t cells = static_cast<std::size_t>(item.rows) * item.cols;
    return cells > 0 ? static_cast<py::ssize_t>(item.levels.size() / cells) : 0;
}

/// A node's move: a NodeMove, or a dict of some of heading, pitch, roll and offset.
gm::NodeMove node_move_of(const py::handle& move) {
    if (py::isinstance<gm::NodeMove>(move)) {
        return move.cast<gm::NodeMove>();
    }
    if (!py::isinstance<py::dict>(move)) {
        throw py::type_error(
            "a node's move is a NodeMove or a dict of heading, pitch, roll and offset");
    }
    gm::NodeMove out;
    for (const auto& [key, value] : py::reinterpret_borrow<py::dict>(move)) {
        const std::string name = py::str(key);
        if (name == "heading") {
            out.heading = value.cast<double>();
        } else if (name == "pitch") {
            out.pitch = value.cast<double>();
        } else if (name == "roll") {
            out.roll = value.cast<double>();
        } else if (name == "offset") {
            out.offset = numbers_of<3>(value, "offset");
        } else {
            throw py::value_error("a node's move has no " + name +
                                  " (heading, pitch, roll and offset)");
        }
    }
    return out;
}

/// A model's node moves: None, or a dict of node names and their moves.
gm::NodeMoves node_moves_of(const py::handle& nodes) {
    gm::NodeMoves out;
    if (nodes.is_none()) {
        return out;
    }
    if (!py::isinstance<py::dict>(nodes)) {
        throw py::type_error("a model's nodes are a dict of node names and their moves");
    }
    for (const auto& [name, move] : py::reinterpret_borrow<py::dict>(nodes)) {
        out[name.cast<std::string>()] = node_move_of(move);
    }
    return out;
}

} // namespace

void bind_objects(py::module_& m) {
    // ----------------------------------------------------------------- stars
    // The catalogue as data: its own values; frames are the user's.
    py::class_<gst::Star>(m, "Star", "One star of a star catalogue, as the catalogue gives it.")
        .def_readonly("hr", &gst::Star::hr, "The catalogue's number (HR).")
        .def_readonly("name", &gst::Star::name,
                      "Flamsteed number, Bayer letter and constellation (\"58 Alp Ori\"), or \"\".")
        .def_readonly("ra", &gst::Star::ra, "J2000 right ascension, degrees (FK5).")
        .def_readonly("dec", &gst::Star::dec, "J2000 declination, degrees (FK5).")
        .def_readonly("pm_ra", &gst::Star::pm_ra,
                      "Proper motion on the sky, cos(dec) d(ra)/dt, arcseconds per year.")
        .def_readonly("pm_dec", &gst::Star::pm_dec,
                      "Proper motion in declination, arcseconds per year.")
        .def_readonly("vmag", &gst::Star::vmag, "Visual magnitude.")
        .def_property_readonly(
            "b_v",
            [](const gst::Star& s) -> std::optional<double> {
                if (std::isnan(s.b_v)) {
                    return std::nullopt;
                }
                return s.b_v;
            },
            "B-V colour index, or None when the catalogue has none.")
        .def("__repr__", [](const gst::Star& s) {
            return "<Star HR " + std::to_string(s.hr) + (s.name.empty() ? "" : " " + s.name) + ">";
        });
    py::class_<gst::Catalogue>(m, "StarCatalogue", "A star catalogue: its notes and its stars.")
        .def_readonly("notes", &gst::Catalogue::notes,
                      "The file's notes: the source and its credit, one per line.")
        .def_readonly("stars", &gst::Catalogue::stars, "The stars, in the file's order.")
        .def("__len__", [](const gst::Catalogue& c) { return c.stars.size(); });
    m.def("read_star_catalogue", &gst::read_catalogue, py::arg("text"),
          "A star catalogue from the text of a star file in its format (tools/make_stars.py, "
          "the bundled one's); RuntimeError when it is not one (use "
          "mapglobe.star_catalogue).");

    // ----------------------------------------------------------------- object items
    py::class_<go::PointSetItem>(m, "PointSetItem",
                                 "Many points with one symbol or icon (GeoPointSetItem).")
        .def(py::init([](const py::object& points, const std::string& colour, double size,
                         const std::string& outline_colour, double outline_width,
                         const std::string& symbol, const std::string& icon,
                         const py::object& icon_anchor, bool drop_lines,
                         const std::string& drop_line_colour, double icon_size,
                         const std::string& altitude_mode) {
                 go::PointSetItem item;
                 item.points = points_of(points);
                 item.colour = colour;
                 item.size = size;
                 item.outline_colour = outline_colour;
                 item.outline_width = outline_width;
                 item.symbol = symbol;
                 item.icon = icon;
                 item.icon_anchor = pair_of(icon_anchor);
                 item.drop_lines = drop_lines;
                 item.drop_line_colour = drop_line_colour;
                 item.icon_size = icon_size;
                 item.altitude_mode = altitude_mode;
                 go::validate(item);
                 return item;
             }),
             py::arg("points"), py::arg("colour") = "#ff0000", py::arg("size") = 8.0,
             py::arg("outline_colour") = "#ffffff", py::arg("outline_width") = 1.0,
             py::arg("symbol") = "circle", py::arg("icon") = "",
             py::arg("icon_anchor") = py::make_tuple(0.5, 0.5), py::arg("drop_lines") = false,
             py::arg("drop_line_colour") = "#a0303030", py::arg("icon_size") = 0.0,
             py::arg("altitude_mode") = "auto")
        .def_readwrite("colour", &go::PointSetItem::colour)
        .def_readwrite("size", &go::PointSetItem::size)
        .def_readwrite("symbol", &go::PointSetItem::symbol)
        .def_readwrite("icon", &go::PointSetItem::icon)
        .def_readwrite("drop_lines", &go::PointSetItem::drop_lines)
        .def_readwrite("altitude_mode", &go::PointSetItem::altitude_mode);

    py::class_<go::LabelItem>(m, "LabelItem", "Text at a point (LabelItem).")
        .def(py::init([](double lon, double lat, const std::string& text, double alt,
                         const std::string& colour, double font_size, const std::string& background,
                         double padding, const py::object& anchor, const py::object& offset,
                         const std::string& altitude_mode) {
                 go::LabelItem item;
                 item.lon = lon;
                 item.lat = lat;
                 item.text = text;
                 item.alt = alt;
                 item.colour = colour;
                 item.font_size = font_size;
                 item.background = background;
                 item.padding = padding;
                 item.anchor = pair_of(anchor);
                 item.offset = pair_of(offset);
                 item.altitude_mode = altitude_mode;
                 go::validate(item);
                 return item;
             }),
             py::arg("lon"), py::arg("lat"), py::arg("text"), py::arg("alt") = 0.0,
             py::arg("colour") = "#000000", py::arg("font_size") = 12.0,
             py::arg("background") = "#c0ffffff", py::arg("padding") = 3.0,
             py::arg("anchor") = py::make_tuple(0.5, 0.5),
             py::arg("offset") = py::make_tuple(0.0, 0.0), py::arg("altitude_mode") = "auto")
        .def_readwrite("lon", &go::LabelItem::lon)
        .def_readwrite("lat", &go::LabelItem::lat)
        .def_readwrite("text", &go::LabelItem::text)
        .def_readwrite("altitude_mode", &go::LabelItem::altitude_mode)
        .def_property_readonly("anchor", [](const go::LabelItem& i) { return tuple_of(i.anchor); })
        .def_property_readonly("offset", [](const go::LabelItem& i) { return tuple_of(i.offset); });

    py::class_<go::ShapeItem>(
        m, "ShapeItem",
        "Rings of points, open (lines) or closed (polygons), like GeoShapeItem. corridor_width "
        "above 0 (metres) makes open paths a corridor: a band that wide, its corners \"round\", "
        "\"mitre\" or \"bevel\". measures (open lines only): a value at each point of the "
        "rings in order, rising along each ring (a time, a distance); only the part whose "
        "measures lie in shown (start, end) is drawn, cut between points too. line_colours "
        "(open lines only): a colour for each ring's line. transform (rotation, translation): "
        "a shape in the air moved as a whole, its points p drawn at rotation @ p + "
        "translation (ECEF).")
        .def(py::init([](const py::object& rings, bool closed, const std::string& interpolation,
                         const std::string& colour, double width, double dash, double gap,
                         const std::string& fill_colour, bool extrude,
                         const std::string& wall_colour, std::optional<double> top_altitude,
                         bool vertical_edges, double dash2, double gap2,
                         const std::string& altitude_mode, const std::string& top_altitude_mode,
                         double corridor_width, const std::string& corners,
                         const std::optional<Doubles>& measures, const py::object& shown,
                         const py::object& line_colours, const py::object& transform) {
                 go::ShapeItem item;
                 item.rings = rings_of(rings);
                 item.closed = closed;
                 item.interpolation = interpolation;
                 item.colour = colour;
                 item.width = width;
                 item.dash = dash;
                 item.gap = gap;
                 item.fill_colour = fill_colour;
                 item.extrude = extrude;
                 item.wall_colour = wall_colour;
                 item.top_altitude = top_altitude;
                 item.vertical_edges = vertical_edges;
                 item.dash2 = dash2;
                 item.gap2 = gap2;
                 item.altitude_mode = altitude_mode;
                 item.top_altitude_mode = top_altitude_mode;
                 item.corridor_width = corridor_width;
                 item.corners = corners;
                 if (measures) {
                     item.measures.assign(measures->data(), measures->data() + measures->size());
                 }
                 if (!shown.is_none()) {
                     item.shown = numbers_of<2>(shown, "shown");
                 }
                 if (!line_colours.is_none()) {
                     item.line_colours = strings_of(line_colours);
                 }
                 item.transform = transform_of(transform);
                 go::validate(item);
                 return item;
             }),
             py::arg("rings"), py::arg("closed") = false, py::arg("interpolation") = "geodesic",
             py::arg("colour") = "#000000", py::arg("width") = 2.0, py::arg("dash") = 0.0,
             py::arg("gap") = 0.0, py::arg("fill_colour") = "", py::arg("extrude") = false,
             py::arg("wall_colour") = "#40000000", py::arg("top_altitude") = py::none(),
             py::arg("vertical_edges") = false, py::arg("dash2") = 0.0, py::arg("gap2") = 0.0,
             py::arg("altitude_mode") = "auto", py::arg("top_altitude_mode") = "",
             py::arg("corridor_width") = 0.0, py::arg("corners") = "round",
             py::arg("measures") = py::none(), py::arg("shown") = py::none(),
             py::arg("line_colours") = py::none(), py::arg("transform") = py::none())
        .def_readwrite("closed", &go::ShapeItem::closed)
        .def_readwrite("interpolation", &go::ShapeItem::interpolation)
        .def_readwrite("colour", &go::ShapeItem::colour)
        .def_readwrite("width", &go::ShapeItem::width)
        .def_readwrite("fill_colour", &go::ShapeItem::fill_colour)
        .def_readwrite("top_altitude", &go::ShapeItem::top_altitude)
        .def_readwrite("altitude_mode", &go::ShapeItem::altitude_mode)
        .def_readwrite("top_altitude_mode", &go::ShapeItem::top_altitude_mode)
        .def_readwrite("corridor_width", &go::ShapeItem::corridor_width)
        .def_readwrite("corners", &go::ShapeItem::corners)
        .def_property(
            "measures",
            [](const go::ShapeItem& i) { return Doubles(i.measures.size(), i.measures.data()); },
            [](go::ShapeItem& i, const Doubles& measures) {
                i.measures.assign(measures.data(), measures.data() + measures.size());
            },
            "A value at each point (a copy); empty for none.")
        .def_property(
            "shown", [](const go::ShapeItem& i) { return tuple_of(i.shown); },
            [](go::ShapeItem& i, const py::object& shown) {
                i.shown = numbers_of<2>(shown, "shown");
            },
            "The measures drawn: (start, end). map_outline gives the part they draw.")
        .def_readwrite("line_colours", &go::ShapeItem::line_colours)
        .def_property(
            "transform", [](const go::ShapeItem& i) { return transform_tuple(i.transform); },
            [](go::ShapeItem& i, const py::object& t) { i.transform = transform_of(t); },
            "(rotation, translation), or None.");

    py::class_<go::MeshItem>(m, "MeshItem",
                             "Triangles between points, in one colour or one per point. "
                             "transform (rotation, translation): a mesh in the air moved as a "
                             "whole, its points p drawn at rotation @ p + translation (ECEF).")
        .def(py::init([](const py::object& points, const py::object& triangles,
                         const py::object& colours, bool lit, const std::string& altitude_mode,
                         const py::object& transform) {
                 go::MeshItem item;
                 item.points = points_of(points);
                 for (py::handle t : triangles) {
                     const py::sequence s = py::reinterpret_borrow<py::sequence>(t);
                     item.triangles.push_back({py::int_(s[0]).cast<std::uint32_t>(),
                                               py::int_(s[1]).cast<std::uint32_t>(),
                                               py::int_(s[2]).cast<std::uint32_t>()});
                 }
                 item.colours.clear();
                 if (py::isinstance<py::str>(colours)) {
                     item.colours.push_back(colours.cast<std::string>());
                 } else {
                     for (py::handle c : colours) {
                         item.colours.push_back(c.cast<std::string>());
                     }
                 }
                 item.lit = lit;
                 item.altitude_mode = altitude_mode;
                 item.transform = transform_of(transform);
                 go::validate(item);
                 return item;
             }),
             py::arg("points"), py::arg("triangles"), py::arg("colours") = "#808080",
             py::arg("lit") = true, py::arg("altitude_mode") = "auto",
             py::arg("transform") = py::none())
        .def_readwrite("lit", &go::MeshItem::lit)
        .def_readwrite("altitude_mode", &go::MeshItem::altitude_mode)
        .def_property(
            "transform", [](const go::MeshItem& i) { return transform_tuple(i.transform); },
            [](go::MeshItem& i, const py::object& t) { i.transform = transform_of(t); },
            "(rotation, translation), or None.");

    py::class_<go::SphereItem>(
        m, "SphereItem",
        "A sphere, or with radii (right, front, up: metres) an ellipsoid turned by heading, "
        "pitch and roll, its centre at lon, lat, alt. fill_colour (\"\" for none); an outline "
        "in colour, width pixels: rings round it and meridians over its top. image: a file "
        "drawn over it in place of the fill colour (a body: the Moon), an equirectangular map "
        "round its up axis, longitude 0 at its front, 90 east at its left, latitude 90 at its "
        "top; opaque, lit unless lit is False (the Sun).")
        .def(py::init([](double lon, double lat, double alt, double radius, const py::object& radii,
                         double heading, double pitch, double roll, const std::string& fill_colour,
                         const std::string& colour, double width, int rings, int meridians,
                         bool lit, const std::string& altitude_mode, const std::string& image) {
                 go::SphereItem item;
                 item.lon = lon;
                 item.lat = lat;
                 item.alt = alt;
                 item.radius = radius;
                 item.radii = maybe_numbers_of<3>(radii, "radii");
                 item.heading = heading;
                 item.pitch = pitch;
                 item.roll = roll;
                 item.fill_colour = fill_colour;
                 item.colour = colour;
                 item.width = width;
                 item.rings = rings;
                 item.meridians = meridians;
                 item.lit = lit;
                 item.altitude_mode = altitude_mode;
                 item.image = image;
                 go::validate(item);
                 return item;
             }),
             py::arg("lon"), py::arg("lat"), py::arg("alt") = 0.0, py::arg("radius") = 1000.0,
             py::arg("radii") = py::none(), py::arg("heading") = 0.0, py::arg("pitch") = 0.0,
             py::arg("roll") = 0.0, py::arg("fill_colour") = "#602060ff",
             py::arg("colour") = "#ff2060ff", py::arg("width") = 1.0, py::arg("rings") = 1,
             py::arg("meridians") = 0, py::arg("lit") = true, py::arg("altitude_mode") = "auto",
             py::arg("image") = "")
        .def_readwrite("lon", &go::SphereItem::lon)
        .def_readwrite("lat", &go::SphereItem::lat)
        .def_readwrite("alt", &go::SphereItem::alt)
        .def_readwrite("radius", &go::SphereItem::radius)
        .def_readwrite("radii", &go::SphereItem::radii)
        .def_readwrite("heading", &go::SphereItem::heading)
        .def_readwrite("pitch", &go::SphereItem::pitch)
        .def_readwrite("roll", &go::SphereItem::roll)
        .def_readwrite("fill_colour", &go::SphereItem::fill_colour)
        .def_readwrite("colour", &go::SphereItem::colour)
        .def_readwrite("width", &go::SphereItem::width)
        .def_readwrite("rings", &go::SphereItem::rings)
        .def_readwrite("meridians", &go::SphereItem::meridians)
        .def_readwrite("lit", &go::SphereItem::lit)
        .def_readwrite("altitude_mode", &go::SphereItem::altitude_mode)
        .def_readwrite("image", &go::SphereItem::image);

    py::class_<go::ConeItem>(
        m, "ConeItem",
        "A cone or a sensor's volume, its apex at lon, lat, alt, from min_range to range metres. "
        "shape: \"circle\" (half_angle), \"ellipse\" or \"rectangle\" (half_angles across and "
        "up) or \"sector\" (sector_azimuths and sector_elevations). Aimed by azimuth, "
        "elevation and roll, or at target (lon, lat[, alt]), or along direction (ECEF), one of "
        "these. footprint: where it meets the Earth, drawn on the ground.")
        .def(py::init([](double lon, double lat, double alt, const std::string& shape,
                         double half_angle, const py::object& half_angles,
                         const py::object& sector_azimuths, const py::object& sector_elevations,
                         double range, double min_range, double azimuth, double elevation,
                         double roll, const py::object& target, const py::object& direction,
                         const std::string& fill_colour, const std::string& colour, double width,
                         int side_lines, bool footprint, const std::string& footprint_colour,
                         const std::string& footprint_fill_colour, bool lit,
                         const std::string& altitude_mode) {
                 go::ConeItem item;
                 item.lon = lon;
                 item.lat = lat;
                 item.alt = alt;
                 item.shape = shape;
                 item.half_angle = half_angle;
                 item.half_angles = maybe_numbers_of<2>(half_angles, "half_angles");
                 item.sector_azimuths = numbers_of<2>(sector_azimuths, "sector_azimuths");
                 item.sector_elevations = numbers_of<2>(sector_elevations, "sector_elevations");
                 item.range = range;
                 item.min_range = min_range;
                 item.azimuth = azimuth;
                 item.elevation = elevation;
                 item.roll = roll;
                 if (!target.is_none()) {
                     const std::vector<go::GeoPoint> point = points_of(py::make_tuple(target));
                     item.target = point[0];
                 }
                 item.direction = maybe_numbers_of<3>(direction, "direction");
                 item.fill_colour = fill_colour;
                 item.colour = colour;
                 item.width = width;
                 item.side_lines = side_lines;
                 item.footprint = footprint;
                 item.footprint_colour = footprint_colour;
                 item.footprint_fill_colour = footprint_fill_colour;
                 item.lit = lit;
                 item.altitude_mode = altitude_mode;
                 go::validate(item);
                 return item;
             }),
             py::arg("lon"), py::arg("lat"), py::arg("alt") = 0.0, py::arg("shape") = "circle",
             py::arg("half_angle") = 10.0, py::arg("half_angles") = py::none(),
             py::arg("sector_azimuths") = py::make_tuple(-30.0, 30.0),
             py::arg("sector_elevations") = py::make_tuple(0.0, 30.0), py::arg("range") = 10000.0,
             py::arg("min_range") = 0.0, py::arg("azimuth") = 0.0, py::arg("elevation") = 0.0,
             py::arg("roll") = 0.0, py::arg("target") = py::none(),
             py::arg("direction") = py::none(), py::arg("fill_colour") = "#60ff8020",
             py::arg("colour") = "#ffff8020", py::arg("width") = 1.0, py::arg("side_lines") = 4,
             py::arg("footprint") = false, py::arg("footprint_colour") = "#ffff8020",
             py::arg("footprint_fill_colour") = "#50ff8020", py::arg("lit") = true,
             py::arg("altitude_mode") = "auto")
        .def_readwrite("lon", &go::ConeItem::lon)
        .def_readwrite("lat", &go::ConeItem::lat)
        .def_readwrite("alt", &go::ConeItem::alt)
        .def_readwrite("shape", &go::ConeItem::shape)
        .def_readwrite("half_angle", &go::ConeItem::half_angle)
        .def_readwrite("half_angles", &go::ConeItem::half_angles)
        .def_readwrite("sector_azimuths", &go::ConeItem::sector_azimuths)
        .def_readwrite("sector_elevations", &go::ConeItem::sector_elevations)
        .def_readwrite("range", &go::ConeItem::range)
        .def_readwrite("min_range", &go::ConeItem::min_range)
        .def_readwrite("azimuth", &go::ConeItem::azimuth)
        .def_readwrite("elevation", &go::ConeItem::elevation)
        .def_readwrite("roll", &go::ConeItem::roll)
        .def_readwrite("target", &go::ConeItem::target)
        .def_readwrite("direction", &go::ConeItem::direction)
        .def_readwrite("fill_colour", &go::ConeItem::fill_colour)
        .def_readwrite("colour", &go::ConeItem::colour)
        .def_readwrite("width", &go::ConeItem::width)
        .def_readwrite("side_lines", &go::ConeItem::side_lines)
        .def_readwrite("footprint", &go::ConeItem::footprint)
        .def_readwrite("footprint_colour", &go::ConeItem::footprint_colour)
        .def_readwrite("footprint_fill_colour", &go::ConeItem::footprint_fill_colour)
        .def_readwrite("lit", &go::ConeItem::lit)
        .def_readwrite("altitude_mode", &go::ConeItem::altitude_mode);

    py::class_<go::ImageItem>(
        m, "ImageItem",
        "A picture file (PNG, JPEG and others) on a box (west, south, east, north) or on four "
        "corners (lon, lat of its top left, top right, bottom right and bottom left), one of "
        "the two. On the ground (alt 0) or at alt metres; opacity 0 to 1.")
        .def(py::init([](const py::object& image, const py::object& box, const py::object& corners,
                         double alt, double opacity, const std::string& altitude_mode) {
                 go::ImageItem item;
                 item.image = path_of(image);
                 item.box = maybe_numbers_of<4>(box, "box");
                 if (!corners.is_none()) {
                     const py::sequence s = py::reinterpret_borrow<py::sequence>(corners);
                     if (py::len(s) != 4) {
                         throw py::value_error("corners has 4 points");
                     }
                     std::array<std::array<double, 2>, 4> points{};
                     for (std::size_t i = 0; i < 4; ++i) {
                         points[i] = numbers_of<2>(s[i], "a corner");
                     }
                     item.corners = points;
                 }
                 item.alt = alt;
                 item.opacity = opacity;
                 item.altitude_mode = altitude_mode;
                 go::validate(item);
                 return item;
             }),
             py::arg("image"), py::arg("box") = py::none(), py::arg("corners") = py::none(),
             py::arg("alt") = 0.0, py::arg("opacity") = 1.0, py::arg("altitude_mode") = "auto")
        .def_readwrite("image", &go::ImageItem::image)
        .def_readwrite("box", &go::ImageItem::box)
        .def_readwrite("corners", &go::ImageItem::corners)
        .def_readwrite("alt", &go::ImageItem::alt)
        .def_readwrite("opacity", &go::ImageItem::opacity)
        .def_readwrite("altitude_mode", &go::ImageItem::altitude_mode);

    // A grid's frames (globe_grids): where its cells are
    py::class_<gg::LonLatFrame>(
        m, "LonLatFrame",
        "A grid's cells regular in longitude and latitude, north up: cell (col, row) centred on "
        "lon0 + col * dlon, lat0 + row * dlat (spacings may be negative).")
        .def(py::init([](double lon0, double lat0, double dlon, double dlat) {
                 return gg::LonLatFrame{lon0, lat0, dlon, dlat};
             }),
             py::arg("lon0"), py::arg("lat0"), py::arg("dlon") = 1.0, py::arg("dlat") = -1.0)
        .def_readwrite("lon0", &gg::LonLatFrame::lon0)
        .def_readwrite("lat0", &gg::LonLatFrame::lat0)
        .def_readwrite("dlon", &gg::LonLatFrame::dlon)
        .def_readwrite("dlat", &gg::LonLatFrame::dlat);
    py::class_<gg::LocalFrame>(
        m, "LocalFrame",
        "A grid's cells regular in metres of a local frame round the origin: +x along azimuth, "
        "+y to its right (y_sign 1) or left (-1); cell (col, row) centred on x0 + col * dx, "
        "y0 + row * dy.")
        .def(py::init([](double origin_lon, double origin_lat, double azimuth, double y_sign,
                         double x0, double y0, double dx, double dy) {
                 return gg::LocalFrame{origin_lon, origin_lat, azimuth, y_sign, x0, y0, dx, dy};
             }),
             py::arg("origin_lon"), py::arg("origin_lat"), py::arg("azimuth") = 0.0,
             py::arg("y_sign") = 1.0, py::arg("x0") = 0.0, py::arg("y0") = 0.0,
             py::arg("dx") = 1000.0, py::arg("dy") = 1000.0)
        .def_readwrite("origin_lon", &gg::LocalFrame::origin_lon)
        .def_readwrite("origin_lat", &gg::LocalFrame::origin_lat)
        .def_readwrite("azimuth", &gg::LocalFrame::azimuth)
        .def_readwrite("y_sign", &gg::LocalFrame::y_sign)
        .def_readwrite("x0", &gg::LocalFrame::x0)
        .def_readwrite("y0", &gg::LocalFrame::y0)
        .def_readwrite("dx", &gg::LocalFrame::dx)
        .def_readwrite("dy", &gg::LocalFrame::dy);
    py::class_<gg::PolarFrame>(
        m, "PolarFrame",
        "A grid's cells by range and azimuth from a centre (radar data, levels[ray][gate]): "
        "column col the range bin centred on range0 + col * drange metres, row the ray centred "
        "on azimuth0 + row * dazimuth degrees.")
        .def(py::init([](double center_lon, double center_lat, double range0, double drange,
                         double azimuth0, double dazimuth) {
                 return gg::PolarFrame{center_lon, center_lat, range0, drange, azimuth0, dazimuth};
             }),
             py::arg("center_lon"), py::arg("center_lat"), py::arg("range0") = 500.0,
             py::arg("drange") = 1000.0, py::arg("azimuth0") = 0.5, py::arg("dazimuth") = 1.0)
        .def_readwrite("center_lon", &gg::PolarFrame::center_lon)
        .def_readwrite("center_lat", &gg::PolarFrame::center_lat)
        .def_readwrite("range0", &gg::PolarFrame::range0)
        .def_readwrite("drange", &gg::PolarFrame::drange)
        .def_readwrite("azimuth0", &gg::PolarFrame::azimuth0)
        .def_readwrite("dazimuth", &gg::PolarFrame::dazimuth);
    py::class_<gg::CornerFrame>(
        m, "CornerFrame",
        "A grid's cells given by their corners: (rows + 1) x (cols + 1) longitudes and "
        "latitudes (2D arrays, or flat row by row), NaN where a corner is null.")
        .def(py::init([](const Doubles& lons, const Doubles& lats) {
                 gg::CornerFrame frame;
                 frame.lons.assign(lons.data(), lons.data() + lons.size());
                 frame.lats.assign(lats.data(), lats.data() + lats.size());
                 return frame;
             }),
             py::arg("lons"), py::arg("lats"))
        .def_property_readonly(
            "lons", [](const gg::CornerFrame& f) { return Doubles(f.lons.size(), f.lons.data()); })
        .def_property_readonly(
            "lats", [](const gg::CornerFrame& f) { return Doubles(f.lats.size(), f.lats.data()); });

    py::class_<go::GridItem>(
        m, "GridItem",
        "Coloured cells placed by frame (a LonLatFrame, LocalFrame, PolarFrame or CornerFrame), "
        "their levels rows x cols (a 2D array; NaN or None: no level). A level of 0 to 1 takes "
        "colours[floor(level * n)] of the n colours, the last above 1; one below 0 "
        "below_colour (\"\" for none). On the ground (alt 0) or at alt metres; opacity 0 to "
        "1. Picked, its index is the cell's (row * cols + col).")
        .def(py::init([](const gg::Frame& frame, const Floats& levels, const py::object& colours,
                         const std::string& below_colour, bool smooth, double alt, double opacity,
                         const std::string& altitude_mode) {
                 go::GridItem item;
                 item.frame = frame;
                 set_levels(item, levels);
                 item.colours = strings_of(colours);
                 item.below_colour = below_colour;
                 item.smooth = smooth;
                 item.alt = alt;
                 item.opacity = opacity;
                 item.altitude_mode = altitude_mode;
                 go::validate(item);
                 return item;
             }),
             py::arg("frame"), py::arg("levels"), py::arg("colours"), py::arg("below_colour") = "",
             py::arg("smooth") = false, py::arg("alt") = 0.0, py::arg("opacity") = 1.0,
             py::arg("altitude_mode") = "auto")
        .def_readwrite("frame", &go::GridItem::frame)
        .def_readonly("rows", &go::GridItem::rows)
        .def_readonly("cols", &go::GridItem::cols)
        .def_property(
            "levels",
            [](const go::GridItem& i) {
                Floats out({static_cast<py::ssize_t>(i.rows), static_cast<py::ssize_t>(i.cols)});
                std::copy_n(i.levels.data(), std::min(i.levels.size(), std::size_t(out.size())),
                            out.mutable_data());
                return out;
            },
            [](go::GridItem& i, const Floats& levels) { set_levels(i, levels); },
            "The levels, rows x cols (a copy; setting them sets rows and cols too).")
        .def_readwrite("colours", &go::GridItem::colours)
        .def_readwrite("below_colour", &go::GridItem::below_colour)
        .def_readwrite("smooth", &go::GridItem::smooth)
        .def_readwrite("alt", &go::GridItem::alt)
        .def_readwrite("opacity", &go::GridItem::opacity)
        .def_readwrite("altitude_mode", &go::GridItem::altitude_mode);

    py::class_<go::Grid3DItem>(
        m, "Grid3DItem",
        "A 3D grid of values seen through as a cloud: a LonLatFrame, LocalFrame or PolarFrame "
        "with a vertical axis, its levels layers x rows x cols (a 3D array; NaN or None: no "
        "level). Lon/lat and local frames: layer k at heights[k] metres (increasing, at least "
        "two). A PolarFrame (a radar volume, levels[sweep][ray][gate]): sweep k at "
        "elevations[k] degrees above the horizon (increasing, at least one), beam_width degrees "
        "wide, from the antenna at alt metres; the beams bend with the 4/3 Earth. Heights count "
        "from sea level (altitude_mode \"auto\" or \"msl\") or the ellipsoid (\"ellipsoid\"). "
        "A level of 0 to 1 takes colours[floor(level * n)] of the n colours, the last above 1; "
        "one below 0 below_colour (\"\" for none). A colour's opacity is that of "
        "opacity_distance metres of it. smooth: the levels blended between the cells' centres. "
        "Picked where a ray gathers half its opacity; its index is that cell's, (layer * rows "
        "+ row) * cols + col. On a 2D map: its footprint (map_outline).")
        .def(py::init([](const gg::Frame& frame, const Floats& levels, const py::object& colours,
                         const std::vector<double>& heights, const std::vector<double>& elevations,
                         double beam_width, double alt, const std::string& below_colour,
                         bool smooth, double opacity_distance, const std::string& altitude_mode) {
                 go::Grid3DItem item;
                 item.frame = frame;
                 set_levels(item, levels);
                 item.colours = strings_of(colours);
                 item.heights = heights;
                 item.elevations = elevations;
                 item.beam_width = beam_width;
                 item.alt = alt;
                 item.below_colour = below_colour;
                 item.smooth = smooth;
                 item.opacity_distance = opacity_distance;
                 item.altitude_mode = altitude_mode;
                 go::validate(item);
                 return item;
             }),
             py::arg("frame"), py::arg("levels"), py::arg("colours"),
             py::arg("heights") = std::vector<double>{},
             py::arg("elevations") = std::vector<double>{}, py::arg("beam_width") = 1.0,
             py::arg("alt") = 0.0, py::arg("below_colour") = "", py::arg("smooth") = true,
             py::arg("opacity_distance") = 1000.0, py::arg("altitude_mode") = "auto")
        .def_readwrite("frame", &go::Grid3DItem::frame)
        .def_property_readonly("layers", &layers_of)
        .def_readonly("rows", &go::Grid3DItem::rows)
        .def_readonly("cols", &go::Grid3DItem::cols)
        .def_property(
            "levels",
            [](const go::Grid3DItem& i) {
                Floats out({layers_of(i), static_cast<py::ssize_t>(i.rows),
                            static_cast<py::ssize_t>(i.cols)});
                std::copy_n(i.levels.data(), static_cast<std::size_t>(out.size()),
                            out.mutable_data());
                return out;
            },
            [](go::Grid3DItem& i, const Floats& levels) { set_levels(i, levels); },
            "The levels, layers x rows x cols (a copy; setting them sets rows and cols too).")
        .def_readwrite("heights", &go::Grid3DItem::heights)
        .def_readwrite("elevations", &go::Grid3DItem::elevations)
        .def_readwrite("beam_width", &go::Grid3DItem::beam_width)
        .def_readwrite("alt", &go::Grid3DItem::alt)
        .def_readwrite("colours", &go::Grid3DItem::colours)
        .def_readwrite("below_colour", &go::Grid3DItem::below_colour)
        .def_readwrite("smooth", &go::Grid3DItem::smooth)
        .def_readwrite("opacity_distance", &go::Grid3DItem::opacity_distance)
        .def_readwrite("altitude_mode", &go::Grid3DItem::altitude_mode);

    py::class_<gm::NodeMove>(
        m, "NodeMove",
        "A model's named node turned and moved (an articulation): heading, pitch and roll in "
        "degrees about the node's own up, left and front axes, after its own rotation; offset "
        "added to its translation, in its parent's axes and units.")
        .def(py::init([](double heading, double pitch, double roll, const py::object& offset) {
                 gm::NodeMove move;
                 move.heading = heading;
                 move.pitch = pitch;
                 move.roll = roll;
                 move.offset = numbers_of<3>(offset, "offset");
                 return move;
             }),
             py::arg("heading") = 0.0, py::arg("pitch") = 0.0, py::arg("roll") = 0.0,
             py::arg("offset") = py::make_tuple(0.0, 0.0, 0.0))
        .def_readwrite("heading", &gm::NodeMove::heading)
        .def_readwrite("pitch", &gm::NodeMove::pitch)
        .def_readwrite("roll", &gm::NodeMove::roll)
        .def_readwrite("offset", &gm::NodeMove::offset);

    py::class_<go::ModelItem>(
        m, "ModelItem",
        "A copy of a glTF 2.0 model (.glb, or .gltf with its files beside it), its origin at "
        "lon, lat, alt, turned by heading (its front, glTF's +Z, clockwise from north), pitch "
        "and roll; scale times its own size, but drawn at least minimum_pixel_size pixels "
        "across (at most maximum_scale times its size; 0: no limit). tint (\"\" for none) "
        "multiplies its colours. nodes: {name: NodeMove or dict} turns or moves named nodes. "
        "Picked, its index is the glTF node hit.")
        .def(py::init([](const py::object& model, double lon, double lat, double alt,
                         double heading, double pitch, double roll, double scale,
                         double minimum_pixel_size, double maximum_scale, const std::string& tint,
                         const py::object& nodes, const std::string& altitude_mode) {
                 go::ModelItem item;
                 item.model = path_of(model);
                 item.lon = lon;
                 item.lat = lat;
                 item.alt = alt;
                 item.heading = heading;
                 item.pitch = pitch;
                 item.roll = roll;
                 item.scale = scale;
                 item.minimum_pixel_size = minimum_pixel_size;
                 item.maximum_scale = maximum_scale;
                 item.tint = tint;
                 item.nodes = node_moves_of(nodes);
                 item.altitude_mode = altitude_mode;
                 go::validate(item);
                 return item;
             }),
             py::arg("model"), py::arg("lon"), py::arg("lat"), py::arg("alt") = 0.0,
             py::arg("heading") = 0.0, py::arg("pitch") = 0.0, py::arg("roll") = 0.0,
             py::arg("scale") = 1.0, py::arg("minimum_pixel_size") = 0.0,
             py::arg("maximum_scale") = 0.0, py::arg("tint") = "", py::arg("nodes") = py::none(),
             py::arg("altitude_mode") = "auto")
        .def_readwrite("model", &go::ModelItem::model)
        .def_readwrite("lon", &go::ModelItem::lon)
        .def_readwrite("lat", &go::ModelItem::lat)
        .def_readwrite("alt", &go::ModelItem::alt)
        .def_readwrite("heading", &go::ModelItem::heading)
        .def_readwrite("pitch", &go::ModelItem::pitch)
        .def_readwrite("roll", &go::ModelItem::roll)
        .def_readwrite("scale", &go::ModelItem::scale)
        .def_readwrite("minimum_pixel_size", &go::ModelItem::minimum_pixel_size)
        .def_readwrite("maximum_scale", &go::ModelItem::maximum_scale)
        .def_readwrite("tint", &go::ModelItem::tint)
        .def_property(
            "nodes", [](const go::ModelItem& i) { return py::cast(i.nodes); },
            [](go::ModelItem& i, const py::object& nodes) { i.nodes = node_moves_of(nodes); },
            "The node moves, {name: NodeMove} (a copy: set the whole dict to change them).")
        .def_readwrite("altitude_mode", &go::ModelItem::altitude_mode);

    // ----------------------------------------------------------------- outlines
    m.def(
        "map_outline",
        [](const go::Item& item) {
            go::validate(item);
            return go::map_outline(item);
        },
        py::arg("item"),
        "What a 2D map draws for an object, as rings of [lon, lat, alt]: a shape's own (a "
        "corridor's bands; a track's part in its shown range, cut where the globe cuts it), a "
        "sphere's outline seen from above, a cone's footprint (if it has "
        "one and it reaches the Earth) or else its outline seen from above, an image's "
        "outline, a 3D grid's footprint (its frame's outer edge; a radar's ground under its "
        "beams). Points, labels, meshes, grids and models: none. Heights on the ground count "
        "from 0 (the ground's heights are not read).");
    m.def("circle", &gol::circle, py::arg("lon"), py::arg("lat"), py::arg("radius"),
          py::arg("alt") = 0.0, py::arg("step") = gol::ARC_STEP,
          "A closed ring of points radius metres from (lon, lat) along geodesics, every step "
          "degrees round from north.");
    m.def("ellipse", &gol::ellipse, py::arg("lon"), py::arg("lat"), py::arg("semi_major"),
          py::arg("semi_minor"), py::arg("azimuth"), py::arg("alt") = 0.0,
          py::arg("step") = gol::ARC_STEP,
          "A closed ring round (lon, lat) with semi-axes in metres, the first along azimuth.");
    m.def("sector", &gol::sector, py::arg("lon"), py::arg("lat"), py::arg("radius"),
          py::arg("from_azimuth"), py::arg("to_azimuth"), py::arg("inner_radius") = 0.0,
          py::arg("alt") = 0.0, py::arg("step") = gol::ARC_STEP,
          "A closed ring: a pie from the centre out to radius, clockwise from from_azimuth to "
          "to_azimuth; with inner_radius, the part of a ring between the two radii.");
    m.def("annulus", &gol::annulus, py::arg("lon"), py::arg("lat"), py::arg("radius"),
          py::arg("inner_radius"), py::arg("alt") = 0.0, py::arg("step") = gol::ARC_STEP,
          "A ring with a hole: the outer and the inner circle (closed: the inner one the hole).");
    m.def(
        "corridor",
        [](const py::object& paths, double width, const std::string& corners,
           const std::string& path) {
            const std::vector<go::Ring> rings = rings_of(paths);
            return gol::corridor(rings, width, corners, path);
        },
        py::arg("paths"), py::arg("width"), py::arg("corners") = "round",
        py::arg("path") = "geodesic",
        "The band width metres wide along each path (lists of [lon, lat(, alt)]), joined into "
        "closed rings (holes where the bands go round a space). corners: \"round\", \"mitre\" "
        "or \"bevel\".");
}

} // namespace mapglobe_python
