#include <mapglobe/core/globe_atlas.hpp>
#include <mapglobe/core/globe_images.hpp>
#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_outlines.hpp>
#include <mapglobe/core/globe_points.hpp>
#include <mapglobe/core/globe_polygons.hpp>
#include <mapglobe/core/globe_tiles.hpp>
#include <mapglobe/core/globe_volumes.hpp>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <map>
#include <stdexcept>
#include <string_view>
#include <type_traits>

namespace mapglobe::globe_objects {

namespace ga = globe_atlas;
namespace gc = globe_chunks;
namespace gd = globe_device;
namespace gimg = globe_images;
namespace gl = globe_lines;
namespace gm = globe_math;
namespace gmesh = globe_meshes;
namespace gpts = globe_points;
namespace gpoly = globe_polygons;
namespace gvol = globe_volumes;

namespace {

gc::SetId part_id(const std::string& object_id, const std::string& role) {
    return {object_id, role, true};
}

template <std::size_t N>
bool one_of(const std::string& value, const char* const (&names)[N]) {
    return std::any_of(std::begin(names), std::end(names),
                       [&](const char* name) { return value == name; });
}

template <std::size_t N>
std::string joined(const char* const (&names)[N]) {
    std::string out;
    for (std::size_t i = 0; i < N; ++i) {
        out += (i ? ", " : "") + std::string(names[i]);
    }
    return out;
}

bool all_zero(std::span<const GeoPoint> points) {
    return std::all_of(points.begin(), points.end(), [](const GeoPoint& p) { return p[2] == 0.0; });
}

bool finite(std::initializer_list<double> values) {
    return std::all_of(values.begin(), values.end(), [](double v) { return std::isfinite(v); });
}

std::array<double, 3> radii_of(const SphereItem& sphere) {
    return sphere.radii.value_or(
        std::array<double, 3>{sphere.radius, sphere.radius, sphere.radius});
}

gvol::Cone cone_of(const ConeItem& item) {
    gvol::Cone cone;
    cone.shape = item.shape;
    const std::array<double, 2> both = {item.half_angle, item.half_angle};
    cone.half_angles = item.shape == "circle" ? both : item.half_angles.value_or(both);
    cone.azimuths = item.sector_azimuths;
    cone.elevations = item.sector_elevations;
    cone.range = item.range;
    cone.min_range = item.min_range;
    return cone;
}

/// Where an image lies (throws for one that is not as described).
gimg::ImagePlace place_of(const ImageItem& image) {
    if (image.box.has_value() == image.corners.has_value()) {
        throw std::invalid_argument("an image lies on a box or on four corners: one of the two");
    }
    return image.box ? gimg::box_place(*image.box) : gimg::corners_place(*image.corners);
}

/// A 3D grid's volume without its levels (volume_of adds them), checked but for them.
globe_grids3d::Volume volume_shape(const Grid3DItem& item,
                                   const globe_terrain::HeightStore* store) {
    for (const std::string& colour : item.colours) {
        if (!globe_tiles::parse_colour(colour)) {
            throw std::invalid_argument("a 3D grid's colours must be #rrggbb or #aarrggbb");
        }
    }
    if (!item.below_colour.empty() && !globe_tiles::parse_colour(item.below_colour)) {
        throw std::invalid_argument("a 3D grid's below_colour must be #rrggbb, #aarrggbb or "
                                    "empty");
    }
    if (item.altitude_mode != "auto" && item.altitude_mode != "msl" &&
        item.altitude_mode != "ellipsoid") {
        throw std::invalid_argument("a 3D grid's altitude_mode must be auto, msl or ellipsoid");
    }
    globe_grids3d::Volume v;
    v.frame = item.frame;
    v.rows = item.rows;
    v.cols = item.cols;
    v.heights = item.heights;
    v.elevations = item.elevations;
    v.beam_width = item.beam_width;
    v.antenna = item.alt;
    for (const std::string& colour : item.colours) {
        v.colours.push_back(colour_or(colour, {0.0, 0.0, 0.0, 0.0}));
    }
    v.below = colour_or(item.below_colour, {0.0, 0.0, 0.0, 0.0});
    v.smooth = item.smooth;
    v.opacity_distance = item.opacity_distance;
    globe_grids3d::check(v, item.levels.size());
    // Drawn as objects' heights are: times the exaggeration, above sea level (msl), or
    // moved with it as drawn about it (ellipsoid); sea level at the grid's middle
    const double factor = store != nullptr ? store->exaggeration() : 1.0;
    double sea = 0.0;
    if (store != nullptr && store->layer()) {
        double lon = 0.0;
        double lat = 0.0;
        if (const auto* p = std::get_if<globe_grids::PolarFrame>(&item.frame)) {
            lon = p->center_lon;
            lat = p->center_lat;
        } else {
            const globe_grids::GridFrame frame(item.frame, item.rows, item.cols);
            const auto middle = frame.cell_lonlat(0.5 * (item.cols - 1), 0.5 * (item.rows - 1));
            lon = middle[0];
            lat = middle[1];
        }
        const double lons[1] = {lon};
        const double lats[1] = {lat};
        double seas[1] = {0.0};
        store->sea_level(lons, lats, seas);
        sea = seas[0];
    }
    v.height_scale = factor;
    v.height_offset = item.altitude_mode == "ellipsoid" ? (1.0 - factor) * sea : sea;
    return v;
}

/// The item's heights are all 0.
bool heights_zero(const Item& item) {
    if (const auto* points = std::get_if<PointSetItem>(&item)) {
        return all_zero(points->points);
    }
    if (const auto* label = std::get_if<LabelItem>(&item)) {
        return label->alt == 0.0;
    }
    if (const auto* shape = std::get_if<ShapeItem>(&item)) {
        return std::all_of(shape->rings.begin(), shape->rings.end(),
                           [](const Ring& ring) { return all_zero(ring); });
    }
    if (const auto* sphere = std::get_if<SphereItem>(&item)) {
        return sphere->alt == 0.0;
    }
    if (const auto* cone = std::get_if<ConeItem>(&item)) {
        return cone->alt == 0.0 && (!cone->target || (*cone->target)[2] == 0.0);
    }
    if (const auto* image = std::get_if<ImageItem>(&item)) {
        return image->alt == 0.0;
    }
    if (const auto* grid = std::get_if<GridItem>(&item)) {
        return grid->alt == 0.0;
    }
    if (const auto* model = std::get_if<ModelItem>(&item)) {
        return model->alt == 0.0;
    }
    if (std::holds_alternative<Grid3DItem>(item)) {
        return false; // never on the ground
    }
    return all_zero(std::get<MeshItem>(item).points);
}

/// What heights in a mode count from, added at points; nothing for the ellipsoid, and
/// without terrain (the ground and the sea are the ellipsoid then). The heights are the
/// item's times the vertical exaggeration (scaled), so heights above the ellipsoid move
/// with sea level by (1 - factor) x sea level, as drawn about it; not those of an item whose
/// heights are all 0 (zero), which lies on the ground as without exaggeration.
gl::HeightBase base_of(const std::string& mode, const globe_terrain::HeightStore* store,
                       bool zero = false) {
    if (store == nullptr || !store->layer()) {
        return {};
    }
    if (mode == "ellipsoid" && store->exaggeration() != 1.0 && !zero) {
        const double shift = 1.0 - store->exaggeration();
        return [store, shift](std::span<const double> lons, std::span<const double> lats,
                              std::span<double> heights) {
            std::vector<double> sea(heights.size());
            store->sea_level(lons, lats, sea);
            for (std::size_t i = 0; i < heights.size(); ++i) {
                heights[i] += shift * sea[i];
            }
        };
    }
    if (mode == "msl") {
        return [store](std::span<const double> lons, std::span<const double> lats,
                       std::span<double> heights) {
            std::vector<double> sea(heights.size());
            store->sea_level(lons, lats, sea);
            for (std::size_t i = 0; i < heights.size(); ++i) {
                heights[i] += sea[i];
            }
        };
    }
    if (mode == "relative") {
        return [store](std::span<const double> lons, std::span<const double> lats,
                       std::span<double> heights) {
            std::vector<double> ground(heights.size());
            store->ground_heights(lons, lats, ground);
            for (std::size_t i = 0; i < heights.size(); ++i) {
                heights[i] += ground[i];
            }
        };
    }
    return {};
}

/// The densify step of a line: finer above the ground, to follow it, within RELATIVE_POINTS.
double line_step(const std::string& mode, const gl::HeightBase& base, const RingArrays& r) {
    if (!base || mode != "relative") {
        return DENSIFY_STEP;
    }
    double total = 0.0;
    for (std::size_t i = 0; i + 1 < r.lons.size(); ++i) {
        total += std::max(std::abs(gl::wrap_difference(r.lons[i + 1] - r.lons[i])),
                          std::abs(r.lats[i + 1] - r.lats[i]));
    }
    return std::clamp(total / RELATIVE_POINTS, RELATIVE_STEP, DENSIFY_STEP);
}

/// Points (ECEF) moved up by what their heights count from, at each point's longitude and
/// latitude; heights (if given) with them.
void raise(std::vector<Vec3>& points, std::vector<double>* heights, const gl::HeightBase& base) {
    if (!base || points.empty()) {
        return;
    }
    std::vector<double> lons;
    std::vector<double> lats;
    std::vector<double> h;
    for (const gm::Geodetic& g : gm::ecef_to_geodetic(points)) {
        lons.push_back(g.lon);
        lats.push_back(g.lat);
        h.push_back(g.height);
    }
    std::vector<double> added(points.size(), 0.0);
    base(lons, lats, added);
    for (std::size_t i = 0; i < points.size(); ++i) {
        h[i] += added[i];
        if (heights != nullptr) {
            (*heights)[i] += added[i];
        }
    }
    points = gm::geodetic_to_ecef(lons, lats, h);
}

/// One height at each point, what it counts from added.
std::vector<double> based(std::span<const double> lons, std::span<const double> lats,
                          double height, const gl::HeightBase& base) {
    std::vector<double> out(lons.size(), height);
    if (base) {
        base(lons, lats, out);
    }
    return out;
}

/// A cone's frame as drawn: its apex (and its target) counted as the item's altitude mode
/// says (zero: its heights are all 0), and the level of the ground under the apex.
struct PlacedCone {
    gvol::Frame frame;
    double level = 0.0;
    double apex = 0.0; // its height above the ellipsoid
};

PlacedCone placed(const ConeItem& cone, const std::string& mode,
                  const globe_terrain::HeightStore* store, bool zero) {
    const bool on_ground = mode == "ground";
    const gl::HeightBase ground = base_of("relative", store);
    const gl::HeightBase from = on_ground ? ground : base_of(mode, store, zero);
    const auto height = [](double lon, double lat, double alt, const gl::HeightBase& base) {
        const double lons[1] = {lon};
        const double lats[1] = {lat};
        double alts[1] = {alt};
        if (base) {
            base(lons, lats, alts);
        }
        return alts[0];
    };
    const double apex = height(cone.lon, cone.lat, on_ground ? 0.0 : cone.alt, from);
    const Vec3 origin = gm::geodetic_point(cone.lon, cone.lat, apex);
    std::optional<Vec3> along;
    if (cone.target) {
        const GeoPoint& t = *cone.target;
        along = gm::geodetic_point(t[0], t[1], height(t[0], t[1], on_ground ? 0.0 : t[2], from)) -
                origin;
    } else if (cone.direction) {
        const std::array<double, 3>& d = *cone.direction;
        along = Vec3{d[0], d[1], d[2]};
    }
    PlacedCone out;
    // A target at the apex: as turned by azimuth, elevation and roll
    out.frame =
        along && norm(*along) > 0.0
            ? gvol::frame_along(origin, *along, cone.roll)
            : gvol::local_frame(cone.lon, cone.lat, apex, cone.azimuth, cone.elevation, cone.roll);
    out.level = height(cone.lon, cone.lat, 0.0, ground);
    out.apex = apex;
    return out;
}

/// Where an item with a pose stands as drawn (placement_of), from the item as build_parts
/// draws it (its heights exaggerated) and what its heights count from (base, of mode).
std::optional<Placement> placed_item(const Item& item, const std::string& mode,
                                     const gl::HeightBase& base,
                                     const globe_terrain::HeightStore* store) {
    const bool on_ground = mode == "ground";
    // The origin as it counts: on the ground, or above it, from the ground under it
    const auto origin_height = [&](double lon, double lat, double alt) {
        const double lons[1] = {lon};
        const double lats[1] = {lat};
        double alts[1] = {on_ground ? 0.0 : alt};
        const gl::HeightBase from = on_ground ? base_of("relative", store) : base;
        if (from) {
            from(lons, lats, alts);
        }
        return alts[0];
    };
    Placement out;
    if (const auto* sphere = std::get_if<SphereItem>(&item)) {
        out.height = origin_height(sphere->lon, sphere->lat, sphere->alt);
        out.frame = gvol::local_frame(sphere->lon, sphere->lat, out.height, sphere->heading,
                                      sphere->pitch, sphere->roll);
    } else if (const auto* model = std::get_if<ModelItem>(&item)) {
        out.height = origin_height(model->lon, model->lat, model->alt);
        out.frame = gvol::local_frame(model->lon, model->lat, out.height, model->heading,
                                      model->pitch, model->roll);
    } else if (const auto* cone = std::get_if<ConeItem>(&item)) {
        const PlacedCone at = placed(*cone, mode, store, heights_zero(item));
        out.frame = at.frame;
        out.height = at.apex;
        out.level = at.level;
    } else if (const auto* label = std::get_if<LabelItem>(&item)) {
        // On the ground at 0 (the points follow the terrain drawn); else as counted
        const double lons[1] = {label->lon};
        const double lats[1] = {label->lat};
        double alts[1] = {on_ground ? 0.0 : label->alt};
        if (base && !on_ground) {
            base(lons, lats, alts);
        }
        out.height = alts[0];
        out.frame.origin = gm::geodetic_point(label->lon, label->lat, out.height);
        out.frame.right = {1.0, 0.0, 0.0};
        out.frame.front = {0.0, 1.0, 0.0};
        out.frame.up = {0.0, 0.0, 1.0};
    } else {
        return std::nullopt;
    }
    return out;
}

/// Rings of ECEF points as rings on the ground (lon, lat, 0).
std::vector<Ring> ground_rings(const std::vector<std::vector<Vec3>>& rings) {
    std::vector<Ring> out;
    for (const std::vector<Vec3>& ring : rings) {
        Ring r;
        for (const gm::Geodetic& g : gm::ecef_to_geodetic(ring)) {
            r.push_back({g.lon, g.lat, 0.0});
        }
        out.push_back(std::move(r));
    }
    return out;
}

/// The footprint of a cone as build_parts draws it (the item exaggerated, placed at `at`).
std::vector<Part> cone_footprint_parts(const ConeItem& cone, const PlacedCone& at,
                                       const std::string& object_id, double floor,
                                       const globe_terrain::HeightStore* store) {
    std::vector<Part> parts;
    if (!cone.footprint) {
        return parts;
    }
    // A shape on the ground, its parts' roles "footprint fill" and "footprint line"
    ShapeItem foot;
    foot.rings = ground_rings(gvol::cone_footprint(at.frame, cone_of(cone), at.level));
    foot.closed = true;
    foot.colour = cone.footprint_colour;
    foot.width = cone.width;
    foot.fill_colour = cone.footprint_fill_colour;
    foot.altitude_mode = "ground";
    if (!foot.rings.empty()) {
        for (Part& p : build_parts(foot, object_id, floor, store)) {
            p.set->set_id.second = "footprint " + p.set->set_id.second;
            parts.push_back(std::move(p));
        }
    }
    return parts;
}

/// A closed volume's surface as a mesh, its far side drawn before its near side when it is
/// seen through.
std::shared_ptr<gmesh::MeshPart> closed_fill(gc::SetId id, const gvol::Surface& surface,
                                             const std::string& colour, bool lit) {
    std::vector<double> heights;
    for (const gm::Geodetic& g : gm::ecef_to_geodetic(surface.points)) {
        heights.push_back(g.height);
    }
    const gd::Rgba rgba[1] = {colour_or(colour, {0.5, 0.5, 0.5, 0.5})};
    auto fill = std::make_shared<gmesh::MeshPart>(std::move(id), surface.points, surface.triangles,
                                                  rgba, heights, false, lit, surface.normals);
    fill->closed = true;
    return fill;
}

/// Lines through ECEF points, straight between them; null for none.
std::shared_ptr<gl::LineSet> straight_lines(gc::SetId id,
                                            const std::vector<std::vector<Vec3>>& lines,
                                            const std::string& colour, double width) {
    std::vector<double> lons;
    std::vector<double> lats;
    std::vector<double> heights;
    std::vector<std::int64_t> starts;
    for (const std::vector<Vec3>& line : lines) {
        starts.push_back(static_cast<std::int64_t>(lons.size()));
        for (const gm::Geodetic& g : gm::ecef_to_geodetic(line)) {
            lons.push_back(g.lon);
            lats.push_back(g.lat);
            heights.push_back(g.height);
        }
    }
    if (starts.empty()) {
        return nullptr;
    }
    const gl::LineStyle style = {
        colour_or(colour, {0.0, 0.0, 0.0, 1.0}), width, 0.0, 0.0, 0.0, 0.0};
    return std::make_shared<gl::LineSet>(std::move(id), lons, lats, starts, style, heights,
                                         DENSIFY_STEP, "straight");
}

} // namespace

PointArrays point_array(std::span<const GeoPoint> points) {
    PointArrays out;
    for (const GeoPoint& p : points) {
        out.lons.push_back(p[0]);
        out.lats.push_back(p[1]);
        out.alts.push_back(p[2]);
    }
    return out;
}

RingArrays ring_arrays(std::span<const Ring> rings, bool close) {
    RingArrays out;
    for (const Ring& ring : rings) {
        if (ring.empty()) {
            continue;
        }
        PointArrays p = point_array(ring);
        if (close && (p.lons.front() != p.lons.back() || p.lats.front() != p.lats.back() ||
                      p.alts.front() != p.alts.back())) {
            p.lons.push_back(p.lons.front());
            p.lats.push_back(p.lats.front());
            p.alts.push_back(p.alts.front());
        }
        out.starts.push_back(static_cast<std::int64_t>(out.lons.size()));
        out.lons.insert(out.lons.end(), p.lons.begin(), p.lons.end());
        out.lats.insert(out.lats.end(), p.lats.begin(), p.lats.end());
        out.alts.insert(out.alts.end(), p.alts.begin(), p.alts.end());
    }
    return out;
}

gd::Rgba colour_or(const std::string& text, const gd::Rgba& fallback) {
    if (text.empty()) {
        return fallback;
    }
    return globe_tiles::parse_colour(text).value_or(fallback);
}

void validate(const Item& item) {
    const std::string mode = std::visit([](const auto& i) { return i.altitude_mode; }, item);
    if (!one_of(mode, ALTITUDE_MODES)) {
        throw std::invalid_argument("altitude_mode must be one of " + joined(ALTITUDE_MODES));
    }
    if (const auto* points = std::get_if<PointSetItem>(&item)) {
        if (!one_of(points->symbol, SYMBOLS)) {
            throw std::invalid_argument("symbol must be one of " + joined(SYMBOLS));
        }
    } else if (const auto* shape = std::get_if<ShapeItem>(&item)) {
        if (!one_of(shape->interpolation, gl::PATHS)) {
            throw std::invalid_argument("interpolation must be one of " + joined(gl::PATHS));
        }
        const bool corridor = shape->corridor_width != 0.0;
        if (corridor) {
            if (!std::isfinite(shape->corridor_width) || shape->corridor_width < 0.0) {
                throw std::invalid_argument("corridor_width must be 0 (none) or above");
            }
            if (shape->closed) {
                throw std::invalid_argument("a corridor is along a line: the shape must be open");
            }
            if (shape->interpolation == "straight") {
                throw std::invalid_argument("a corridor follows the globe: not a straight line");
            }
            if (!one_of(shape->corners, globe_outlines::CORNERS)) {
                throw std::invalid_argument("corners must be one of " +
                                            joined(globe_outlines::CORNERS));
            }
        }
        if (shape->top_altitude && !shape->closed && !corridor) {
            throw std::invalid_argument(
                "top_altitude makes a prism: the shape must be closed, or a corridor");
        }
        if (!shape->measures.empty()) {
            if (shape->closed || corridor) {
                throw std::invalid_argument(
                    "measures are for open lines: not a closed shape or a corridor");
            }
            std::size_t count = 0;
            for (const Ring& ring : shape->rings) {
                count += ring.size();
            }
            if (shape->measures.size() != count) {
                throw std::invalid_argument("measures need one value for each point");
            }
            std::size_t at = 0;
            for (const Ring& ring : shape->rings) {
                for (std::size_t i = 0; i < ring.size(); ++i, ++at) {
                    const double m = shape->measures[at];
                    if (!(std::abs(m) <= MAX_MEASURE) || (i > 0 && m < shape->measures[at - 1])) {
                        throw std::invalid_argument(
                            "measures must be numbers (at most 1e30 in size), rising along "
                            "each line");
                    }
                }
            }
        }
        if (std::isnan(shape->shown[0]) || std::isnan(shape->shown[1])) {
            throw std::invalid_argument("shown must be two numbers, from and to");
        }
        if (!shape->top_altitude_mode.empty() &&
            !one_of(shape->top_altitude_mode, ALTITUDE_MODES)) {
            throw std::invalid_argument("top_altitude_mode must be empty or one of " +
                                        joined(ALTITUDE_MODES));
        }
        if (!shape->line_colours.empty()) {
            if (shape->closed || corridor) {
                throw std::invalid_argument(
                    "line_colours are for open lines: not a closed shape or a corridor");
            }
            if (shape->line_colours.size() != shape->rings.size()) {
                throw std::invalid_argument("line_colours need one colour for each ring");
            }
        }
    } else if (const auto* sphere = std::get_if<SphereItem>(&item)) {
        if (!finite({sphere->lon, sphere->lat, sphere->alt, sphere->heading, sphere->pitch,
                     sphere->roll, sphere->width}) ||
            sphere->lat < -90.0 || sphere->lat > 90.0) {
            throw std::invalid_argument("a sphere's place and turns must be numbers, its "
                                        "latitude -90 to 90");
        }
        const std::array<double, 3> radii = radii_of(*sphere);
        if (!std::all_of(radii.begin(), radii.end(),
                         [](double r) { return std::isfinite(r) && r > 0.0; })) {
            throw std::invalid_argument("a sphere's radius (or radii) must be above 0");
        }
        if (sphere->rings < 0 || sphere->rings > globe_volumes::MAX_RINGS ||
            sphere->meridians < 0 || sphere->meridians > globe_volumes::MAX_RINGS) {
            throw std::invalid_argument("a sphere's rings and meridians must be 0 to " +
                                        std::to_string(globe_volumes::MAX_RINGS));
        }
    } else if (const auto* cone = std::get_if<ConeItem>(&item)) {
        if (!finite({cone->lon, cone->lat, cone->alt, cone->half_angle, cone->azimuth,
                     cone->elevation, cone->roll, cone->width}) ||
            cone->lat < -90.0 || cone->lat > 90.0) {
            throw std::invalid_argument("a cone's place, angles and turns must be numbers, its "
                                        "latitude -90 to 90");
        }
        gvol::check_cone(cone_of(*cone));
        if (cone->target && cone->direction) {
            throw std::invalid_argument("a cone's centre line is set by a target or by a "
                                        "direction, not both");
        }
        if (cone->target) {
            const GeoPoint& t = *cone->target;
            if (!finite({t[0], t[1], t[2]}) || t[1] < -90.0 || t[1] > 90.0) {
                throw std::invalid_argument("a cone's target must be a longitude, a latitude "
                                            "(-90 to 90) and an altitude");
            }
        }
        if (cone->direction) {
            const std::array<double, 3>& d = *cone->direction;
            if (!finite({d[0], d[1], d[2]}) || (d[0] == 0.0 && d[1] == 0.0 && d[2] == 0.0)) {
                throw std::invalid_argument("a cone's direction must be three numbers, not all 0");
            }
        }
        if (cone->side_lines < 0 || cone->side_lines > globe_volumes::MAX_RINGS) {
            throw std::invalid_argument("a cone's side_lines must be 0 to " +
                                        std::to_string(globe_volumes::MAX_RINGS));
        }
    } else if (const auto* image = std::get_if<ImageItem>(&item)) {
        if (image->image.empty()) {
            throw std::invalid_argument("an image needs its file");
        }
        if (!finite({image->alt}) || !(image->opacity >= 0.0 && image->opacity <= 1.0)) {
            throw std::invalid_argument("an image's alt must be a number, its opacity 0 to 1");
        }
        place_of(*image);
    } else if (const auto* grid = std::get_if<GridItem>(&item)) {
        const globe_grids::GridFrame frame(grid->frame, grid->rows, grid->cols);
        if (static_cast<long long>(grid->levels.size()) != frame.cells()) {
            throw std::invalid_argument("a grid needs rows x cols levels");
        }
        if (grid->colours.empty() ||
            grid->colours.size() > static_cast<std::size_t>(globe_grids::MAX_COLOURS)) {
            throw std::invalid_argument("a grid needs 1 to " +
                                        std::to_string(globe_grids::MAX_COLOURS) + " colours");
        }
        for (const std::string& colour : grid->colours) {
            if (!globe_tiles::parse_colour(colour)) {
                throw std::invalid_argument("a grid's colours must be #rrggbb or #aarrggbb");
            }
        }
        if (!grid->below_colour.empty() && !globe_tiles::parse_colour(grid->below_colour)) {
            throw std::invalid_argument("a grid's below_colour must be #rrggbb, #aarrggbb or "
                                        "empty");
        }
        if (!finite({grid->alt}) || !(grid->opacity >= 0.0 && grid->opacity <= 1.0)) {
            throw std::invalid_argument("a grid's alt must be a number, its opacity 0 to 1");
        }
    } else if (const auto* grid3d = std::get_if<Grid3DItem>(&item)) {
        volume_shape(*grid3d, nullptr);
    } else if (const auto* model = std::get_if<ModelItem>(&item)) {
        if (model->model.empty()) {
            throw std::invalid_argument("a model needs its file");
        }
        if (!finite(
                {model->lon, model->lat, model->alt, model->heading, model->pitch, model->roll}) ||
            model->lat < -90.0 || model->lat > 90.0) {
            throw std::invalid_argument("a model's place and turns must be numbers, its "
                                        "latitude -90 to 90");
        }
        if (!(std::isfinite(model->scale) && model->scale > 0.0) ||
            !(std::isfinite(model->minimum_pixel_size) && model->minimum_pixel_size >= 0.0) ||
            !(std::isfinite(model->maximum_scale) && model->maximum_scale >= 0.0)) {
            throw std::invalid_argument("a model's scale must be above 0, its minimum_pixel_size "
                                        "and maximum_scale 0 or more");
        }
        if (!model->tint.empty() && !globe_tiles::parse_colour(model->tint)) {
            throw std::invalid_argument("a model's tint must be #rrggbb, #aarrggbb or empty");
        }
        for (const auto& [name, move] : model->nodes) {
            if (!finite({move.heading, move.pitch, move.roll, move.offset[0], move.offset[1],
                         move.offset[2]})) {
                throw std::invalid_argument("a model's node moves must be numbers (" + name + ")");
            }
        }
    }
    if (const std::optional<Transform> transform = transform_of(item)) {
        check_transform(item, *transform);
    }
}

std::optional<Transform> transform_of(const Item& item) {
    if (const auto* shape = std::get_if<ShapeItem>(&item)) {
        return shape->transform;
    }
    if (const auto* mesh = std::get_if<MeshItem>(&item)) {
        return mesh->transform;
    }
    return std::nullopt;
}

void check_transform(const Transform& transform) {
    const Vec3& t = transform.translation;
    if (!finite({t.x, t.y, t.z}) || !is_rotation(transform.rotation)) {
        throw std::invalid_argument(
            "a transform must be a rotation matrix (within 1e-6) and a shift of numbers");
    }
}

void check_transform(const Item& item, const Transform& transform) {
    check_transform(transform);
    const auto* shape = std::get_if<ShapeItem>(&item);
    if (shape == nullptr && !std::holds_alternative<MeshItem>(item)) {
        throw std::invalid_argument("only a shape or a mesh takes a transform");
    }
    const std::string mode = altitude_mode_of(item);
    if (mode == "ground" || mode == "relative" ||
        (shape != nullptr &&
         (shape->extrude || (shape->top_altitude && top_altitude_mode_of(*shape) == "relative")))) {
        throw std::invalid_argument(
            "a transform moves an item wholly in the air: its heights from sea level or the "
            "ellipsoid, not on the ground or from it, and no wall down to the ground");
    }
}

Motion motion_of(const Transform& transform) {
    return {Vec3{}, transform.translation, transform.rotation};
}

ShapeItem as_drawn(const ShapeItem& item) {
    if (item.corridor_width <= 0.0) {
        return item;
    }
    ShapeItem band = item;
    band.rings =
        globe_outlines::corridor(item.rings, item.corridor_width, item.corners, item.interpolation);
    band.closed = true;
    band.interpolation = "geodesic"; // between the band's points, which are close together
    band.corridor_width = 0.0;
    return band;
}

namespace {

/// The point a fraction t (0 to 1) of the way from a to b, as a line along `path` is drawn:
/// on the path as densify_path places its points ("straight": on the chord), its height
/// linear between theirs.
GeoPoint along(const GeoPoint& a, const GeoPoint& b, double t, const std::string& path) {
    const double height = a[2] + (b[2] - a[2]) * t;
    if (path == "straight") {
        const Vec3 pa = gm::geodetic_point(a[0], a[1], a[2]);
        const Vec3 pb = gm::geodetic_point(b[0], b[1], b[2]);
        const gm::Geodetic g = gm::point_to_geodetic(pa + (pb - pa) * t);
        return {g.lon, g.lat, height};
    }
    const std::array<double, 2> p = gl::PathSegment(a[0], a[1], b[0], b[1], path).at(t);
    return {p[0], p[1], height};
}

/// A track's rings for its shown range, as the globe draws them (globe_lines::cut_segments):
/// the segments whose measures reach into the range, cut where it starts and ends.
std::vector<Ring> shown_rings(const ShapeItem& shape) {
    const double from = shape.shown[0];
    const double to = shape.shown[1];
    std::vector<Ring> out;
    Ring part;
    const auto end_part = [&] {
        if (!part.empty()) {
            out.push_back(std::move(part));
            part.clear();
        }
    };
    std::size_t first = 0; // the ring's first point among the measures
    for (const Ring& ring : shape.rings) {
        const double* m = shape.measures.data() + first;
        first += ring.size();
        for (std::size_t k = 0; k + 1 < ring.size(); ++k) {
            const double ma = m[k];
            const double mb = m[k + 1];
            if (!(from < to && mb > from && ma < to)) {
                end_part();
                continue;
            }
            double t0 = 0.0;
            double t1 = 1.0;
            if (mb > ma) {
                t0 = std::max(0.0, (from - ma) / (mb - ma));
                t1 = std::min(1.0, (to - ma) / (mb - ma));
            }
            if (t0 > 0.0) {
                end_part();
            }
            if (part.empty()) {
                part.push_back(t0 > 0.0 ? along(ring[k], ring[k + 1], t0, shape.interpolation)
                                        : ring[k]);
            }
            part.push_back(t1 < 1.0 ? along(ring[k], ring[k + 1], t1, shape.interpolation)
                                    : ring[k + 1]);
            if (t1 < 1.0) {
                end_part();
            }
        }
        end_part();
    }
    return out;
}

} // namespace

std::vector<Ring> map_outline(const Item& item, const globe_terrain::HeightStore* store) {
    if (const auto* shape = std::get_if<ShapeItem>(&item)) {
        std::size_t count = 0;
        for (const Ring& ring : shape->rings) {
            count += ring.size();
        }
        std::vector<Ring> rings = !shape->measures.empty() && shape->measures.size() == count
                                      ? shown_rings(*shape) // a track: an open line
                                      : as_drawn(*shape).rings;
        if (shape->transform) {
            // Where its points are drawn
            const Transform& t = *shape->transform;
            for (Ring& ring : rings) {
                for (GeoPoint& p : ring) {
                    const gm::Geodetic g = gm::point_to_geodetic(
                        t.rotation * gm::geodetic_point(p[0], p[1], p[2]) + t.translation);
                    p = {g.lon, g.lat, g.height};
                }
            }
        }
        return rings;
    }
    if (const auto* sphere = std::get_if<SphereItem>(&item)) {
        const gvol::FlatEllipse e =
            gvol::seen_from_above(radii_of(*sphere), sphere->heading, sphere->pitch, sphere->roll);
        if (e.semi_major - e.semi_minor <= 1e-9 * e.semi_major) {
            return {globe_outlines::circle(sphere->lon, sphere->lat, e.semi_major)};
        }
        return {globe_outlines::ellipse(sphere->lon, sphere->lat, e.semi_major, e.semi_minor,
                                        e.azimuth)};
    }
    if (std::holds_alternative<ConeItem>(item)) {
        // As on the globe: exaggerated, its heights counted as they are there
        const double factor = store != nullptr ? store->exaggeration() : 1.0;
        const Item drawn = factor != 1.0 ? scaled(item, factor) : item;
        const ConeItem& cone = std::get<ConeItem>(drawn);
        const PlacedCone at = placed(cone, altitude_mode_of(drawn), store, heights_zero(drawn));
        std::vector<std::vector<Vec3>> rings;
        if (cone.footprint) {
            rings = gvol::cone_footprint(at.frame, cone_of(cone), at.level);
        }
        if (rings.empty()) {
            rings = gvol::outline_from_above(gvol::cone_surface(at.frame, cone_of(cone)));
        }
        return ground_rings(rings);
    }
    if (const auto* image = std::get_if<ImageItem>(&item)) {
        Ring ring;
        for (const std::array<double, 2>& p : place_of(*image).outline(DENSIFY_STEP)) {
            ring.push_back({p[0], p[1], 0.0});
        }
        return {ring};
    }
    if (const auto* grid3d = std::get_if<Grid3DItem>(&item)) {
        return globe_grids3d::footprint(volume_shape(*grid3d, nullptr));
    }
    return {};
}

std::string altitude_mode_of(const Item& item) {
    const std::string mode = std::visit([](const auto& i) { return i.altitude_mode; }, item);
    const bool zero = heights_zero(item);
    if (mode == "auto") {
        return zero ? "ground" : "msl";
    }
    // 0 above the ground is on it: draped there, as the ground is drawn (a mesh keeps its
    // shape, its heights from the ground under its centre)
    if (mode == "relative" && zero && !std::holds_alternative<MeshItem>(item)) {
        return "ground";
    }
    return mode;
}

std::string top_altitude_mode_of(const ShapeItem& item) {
    const std::string mode =
        item.top_altitude_mode.empty() ? item.altitude_mode : item.top_altitude_mode;
    if (mode == "auto") {
        return "msl";
    }
    if (mode == "ground") {
        return "relative";
    }
    return mode;
}

bool follows_ground(const Item& item) {
    const std::string mode = altitude_mode_of(item);
    if (std::holds_alternative<MeshItem>(item) || std::holds_alternative<SphereItem>(item) ||
        std::holds_alternative<ConeItem>(item) || std::holds_alternative<ModelItem>(item)) {
        const auto* cone = std::get_if<ConeItem>(&item);
        return mode == "ground" || mode == "relative" || (cone != nullptr && cone->footprint);
    }
    const auto* shape = std::get_if<ShapeItem>(&item);
    return mode == "relative" ||
           (shape != nullptr && shape->top_altitude && top_altitude_mode_of(*shape) == "relative");
}

bool follows_sea(const Item& item) {
    const auto* shape = std::get_if<ShapeItem>(&item);
    return altitude_mode_of(item) == "msl" ||
           (shape != nullptr && shape->top_altitude && top_altitude_mode_of(*shape) == "msl");
}

// ----------------------------------------------------------------- parts

std::shared_ptr<gmesh::MeshPart> wall_under(const gl::LineSet& line_set, const gd::Rgba& colour,
                                            gc::SetId id, double floor) {
    std::vector<Vec3> points = line_set.points;
    std::vector<std::int64_t> starts = line_set.point_starts;
    std::vector<double> measures = line_set.point_measures;
    if (points.size() < 2) {
        return nullptr;
    }
    if (line_set.path == "straight") {
        // A chord in space: the wall follows the ground under it in small pieces.
        const std::vector<double> t = globe_tiles::linspace(0.0, 1.0, STRAIGHT_WALL_PIECES + 1);
        std::vector<Vec3> pieces;
        std::vector<double> piece_measures;
        std::vector<std::int64_t> new_starts;
        for (std::size_t p = 0; p < starts.size(); ++p) {
            const auto start = static_cast<std::size_t>(starts[p]);
            const std::size_t end =
                p + 1 < starts.size() ? static_cast<std::size_t>(starts[p + 1]) : points.size();
            new_starts.push_back(static_cast<std::int64_t>(pieces.size()));
            for (std::size_t i = start; i + 1 < end; ++i) {
                const Vec3 step = points[i + 1] - points[i];
                for (int j = 0; j < STRAIGHT_WALL_PIECES; ++j) {
                    const double f = t[static_cast<std::size_t>(j)];
                    pieces.push_back(points[i] + step * f);
                    if (!measures.empty()) {
                        piece_measures.push_back(measures[i] + (measures[i + 1] - measures[i]) * f);
                    }
                }
            }
            pieces.push_back(points[end - 1]);
            if (!measures.empty()) {
                piece_measures.push_back(measures[end - 1]);
            }
        }
        points = std::move(pieces);
        starts = std::move(new_starts);
        measures = std::move(piece_measures);
    }
    std::vector<double> lons;
    std::vector<double> lats;
    std::vector<double> heights;
    for (const gm::Geodetic& g : gm::ecef_to_geodetic(points)) {
        lons.push_back(g.lon);
        lats.push_back(g.lat);
        heights.push_back(g.height);
    }
    const double bottom[1] = {floor};
    const std::vector<Vec3> ground = gm::geodetic_to_ecef(lons, lats, bottom);
    const gmesh::Mesh mesh = gmesh::wall_mesh(points, ground, starts);
    heights.resize(2 * heights.size(), floor);
    const gd::Rgba colours[1] = {colour};
    // A measured line's: each point's measure at its top and its foot
    const std::size_t count = measures.size();
    measures.resize(2 * count);
    std::copy_n(measures.begin(), count, measures.begin() + static_cast<std::ptrdiff_t>(count));
    auto wall =
        std::make_shared<gmesh::MeshPart>(std::move(id), mesh.points, mesh.triangles, colours,
                                          heights, false, true, std::span<const Vec3>{}, measures);
    wall->range = line_set.range;
    return wall;
}

std::vector<Part> shape_fill(const ShapeItem& item, const std::string& object_id, RingArrays r,
                             double floor, const globe_terrain::HeightStore* store) {
    // Closed: three corners and the first again.
    RingArrays kept;
    for (std::size_t k = 0; k < r.starts.size(); ++k) {
        const auto start = static_cast<std::size_t>(r.starts[k]);
        const std::size_t end =
            k + 1 < r.starts.size() ? static_cast<std::size_t>(r.starts[k + 1]) : r.lons.size();
        if (end - start >= 4) {
            kept.starts.push_back(static_cast<std::int64_t>(kept.lons.size()));
            kept.lons.insert(kept.lons.end(), r.lons.begin() + start, r.lons.begin() + end);
            kept.lats.insert(kept.lats.end(), r.lats.begin() + start, r.lats.begin() + end);
            kept.alts.insert(kept.alts.end(), r.alts.begin() + start, r.alts.begin() + end);
        }
    }
    if (kept.starts.empty()) {
        return {};
    }
    const gd::Rgba colour[1] = {colour_or(item.fill_colour, {0.5, 0.5, 0.5, 0.5})};
    const std::optional<double> top = item.top_altitude;
    const std::string mode = altitude_mode_of(item);
    if (mode == "ground") {
        std::fill(kept.alts.begin(), kept.alts.end(), 0.0);
    }
    const bool zero =
        std::all_of(kept.alts.begin(), kept.alts.end(), [](double a) { return a == 0.0; });
    const gl::HeightBase base = base_of(mode, store, zero);
    const std::string top_mode = top_altitude_mode_of(item);
    const gl::HeightBase top_base = top ? base_of(top_mode, store) : gl::HeightBase{};
    // Above the ground: cut finer, to follow it (polygon_mesh keeps to its triangle budget)
    const bool relative = (base && mode == "relative") || (top_base && top_mode == "relative");
    gpoly::PolygonMesh mesh =
        gpoly::polygon_mesh(kept.lons, kept.lats, kept.alts, kept.starts, item.interpolation,
                            relative ? RELATIVE_STEP : DENSIFY_STEP, top);
    const bool ground =
        !base && item.interpolation != "straight" &&
        std::all_of(kept.alts.begin(), kept.alts.end(), [](double a) { return a == 0.0; });
    raise(mesh.points, &mesh.heights, base);
    std::vector<Part> parts;
    parts.push_back({PartKind::meshes, std::make_shared<gmesh::MeshPart>(
                                           part_id(object_id, "fill"), mesh.points, mesh.triangles,
                                           colour, mesh.heights, ground, true)});
    if (top) {
        std::vector<double> top_heights(mesh.top_points->size(), *top);
        raise(*mesh.top_points, &top_heights, top_base);
        parts.push_back({PartKind::meshes, std::make_shared<gmesh::MeshPart>(
                                               part_id(object_id, "top"), *mesh.top_points,
                                               mesh.triangles, colour, top_heights, false, true)});
        // Walls on the fill's own ring points, so that they meet the bottom and top exactly
        // (from the floor under a fill on the ground).
        std::vector<Vec3> tops;
        std::vector<Vec3> bottoms;
        std::vector<double> heights;
        for (gpoly::Index i : mesh.ring_points) {
            tops.push_back((*mesh.top_points)[static_cast<std::size_t>(i)]);
            bottoms.push_back(mesh.points[static_cast<std::size_t>(i)]);
            heights.push_back(top_heights[static_cast<std::size_t>(i)]);
        }
        for (gpoly::Index i : mesh.ring_points) {
            heights.push_back(ground ? floor : mesh.heights[static_cast<std::size_t>(i)]);
        }
        if (ground && floor != 0.0) {
            for (Vec3& b : bottoms) {
                const gm::Geodetic g = gm::ecef_to_geodetic_scalar(b.x, b.y, b.z);
                b = gm::geodetic_to_ecef_scalar(g.lon, g.lat, floor);
            }
        }
        const gmesh::Mesh walls = gmesh::wall_mesh(tops, bottoms, mesh.rings.starts);
        parts.push_back({PartKind::meshes, std::make_shared<gmesh::MeshPart>(
                                               part_id(object_id, "walls"), walls.points,
                                               walls.triangles, colour, heights, false, true)});
    }
    return parts;
}

globe_grids3d::Volume volume_of(const Grid3DItem& item, const globe_terrain::HeightStore* store) {
    globe_grids3d::Volume v = volume_shape(item, store);
    v.levels = item.levels;
    return v;
}

bool reaches_floor(const Item& item) {
    if (const auto* shape = std::get_if<ShapeItem>(&item)) {
        return shape->extrude || shape->top_altitude.has_value();
    }
    if (const auto* points = std::get_if<PointSetItem>(&item)) {
        return points->drop_lines;
    }
    return false;
}

void set_range(Item& item, double from, double to, bool check) {
    auto* shape = std::get_if<ShapeItem>(&item);
    if (shape == nullptr || shape->measures.empty()) {
        throw std::invalid_argument("only a shape with measures has a range shown");
    }
    if (std::isnan(from) || std::isnan(to)) {
        throw std::invalid_argument("shown must be two numbers, from and to");
    }
    if (!check) {
        shape->shown = {from, to};
    }
}

Item scaled(const Item& item, double factor) {
    Item out = item;
    const auto scale = [factor](std::vector<GeoPoint>& points) {
        for (GeoPoint& p : points) {
            p[2] *= factor;
        }
    };
    std::visit(
        [&](auto& i) {
            using T = std::decay_t<decltype(i)>;
            if constexpr (std::is_same_v<T, LabelItem> || std::is_same_v<T, SphereItem> ||
                          std::is_same_v<T, ImageItem> || std::is_same_v<T, GridItem> ||
                          std::is_same_v<T, ModelItem>) {
                i.alt *= factor; // a sphere keeps its shape
            } else if constexpr (std::is_same_v<T, ConeItem>) {
                i.alt *= factor; // and so does a cone
                if (i.target) {
                    (*i.target)[2] *= factor;
                }
            } else if constexpr (std::is_same_v<T, ShapeItem>) {
                for (Ring& ring : i.rings) {
                    scale(ring);
                }
                if (i.top_altitude) {
                    *i.top_altitude *= factor;
                }
            } else if constexpr (std::is_same_v<T, Grid3DItem>) {
                // as it is: volume_of draws it exaggerated
            } else {
                scale(i.points);
            }
        },
        out);
    return out;
}

namespace {

/// A shape with line colours as one shape for each colour (in the order they first come),
/// each with its rings and their measures.
std::vector<Item> by_colour(const ShapeItem& shape) {
    ShapeItem blank = shape;
    blank.rings.clear();
    blank.measures.clear();
    blank.line_colours.clear();
    std::vector<ShapeItem> out;
    std::map<std::string, std::size_t> index;
    std::size_t at = 0; // the ring's first measure
    for (std::size_t k = 0; k < shape.rings.size(); ++k) {
        const std::string& colour = shape.line_colours[k];
        const auto [it, added] = index.try_emplace(colour, out.size());
        if (added) {
            out.push_back(blank);
            out.back().colour = colour;
        }
        ShapeItem& group = out[it->second];
        const Ring& ring = shape.rings[k];
        group.rings.push_back(ring);
        if (!shape.measures.empty()) {
            const auto first = shape.measures.begin() + static_cast<std::ptrdiff_t>(at);
            group.measures.insert(group.measures.end(), first,
                                  first + static_cast<std::ptrdiff_t>(ring.size()));
        }
        at += ring.size();
    }
    return {out.begin(), out.end()};
}

} // namespace

std::vector<Part> build_parts(const Item& given, const std::string& object_id, double floor,
                              const globe_terrain::HeightStore* store) {
    validate(given);
    if (const auto* shape = std::get_if<ShapeItem>(&given);
        shape != nullptr && !shape->line_colours.empty()) {
        // A set for each colour: "line", "line 2", ... (and their walls)
        std::vector<Part> parts;
        const std::vector<Item> groups = by_colour(*shape);
        for (std::size_t g = 0; g < groups.size(); ++g) {
            for (Part& part : build_parts(groups[g], object_id, floor, store)) {
                if (g > 0) {
                    part.set->set_id.second += " " + std::to_string(g + 1);
                }
                parts.push_back(std::move(part));
            }
        }
        return parts;
    }
    if (std::holds_alternative<Grid3DItem>(given)) {
        return {}; // the scene's volumes draw it (volume_of)
    }
    // Exaggerated: the heights times the factor, then what they count from
    // added as drawn (the store's ground; sea level, which stays where it is)
    const double factor = store != nullptr ? store->exaggeration() : 1.0;
    const Item exaggerated = factor != 1.0 ? scaled(given, factor) : Item{};
    const Item& item = factor != 1.0 ? exaggerated : given;
    std::vector<Part> parts;
    const std::string mode = altitude_mode_of(item);
    const bool on_ground = mode == "ground";
    const gl::HeightBase base = base_of(mode, store, heights_zero(item));
    if (const auto* given_shape = std::get_if<ShapeItem>(&item)) {
        const ShapeItem drawn = as_drawn(*given_shape);
        const ShapeItem* shape = &drawn;
        RingArrays r = ring_arrays(shape->rings, shape->closed);
        if (on_ground) {
            std::fill(r.alts.begin(), r.alts.end(), 0.0);
        }
        const std::string top_mode = top_altitude_mode_of(*shape);
        const gl::HeightBase top_base =
            shape->top_altitude ? base_of(top_mode, store) : gl::HeightBase{};
        const gl::LineStyle style = {colour_or(shape->colour, {0.0, 0.0, 0.0, 1.0}),
                                     shape->width,
                                     shape->dash,
                                     shape->gap,
                                     shape->dash2,
                                     shape->gap2};
        const bool whole = shape->transform.has_value(); // moved as a whole: few chunks
        auto line_set = std::make_shared<gl::LineSet>(
            part_id(object_id, "line"), r.lons, r.lats, r.starts, style, r.alts,
            line_step(mode, base, r), shape->interpolation, base, shape->measures, whole);
        if (!shape->measures.empty()) {
            line_set->range = gc::MeasureRange{shape->shown[0], shape->shown[1]};
        }
        const bool outline = !shape->colour.empty() && shape->width > 0.0;
        if (shape->closed && !shape->fill_colour.empty() && !r.lons.empty()) {
            for (Part& p : shape_fill(*shape, object_id, r, floor, store)) {
                parts.push_back(std::move(p));
            }
        }
        if (outline) {
            parts.push_back({PartKind::lines, line_set});
        }
        if (shape->top_altitude && !r.lons.empty() && outline) {
            const double top = *shape->top_altitude;
            const std::vector<double> tops(r.lons.size(), top);
            parts.push_back({PartKind::lines,
                             std::make_shared<gl::LineSet>(
                                 part_id(object_id, "top line"), r.lons, r.lats, r.starts, style,
                                 tops, line_step(top_mode, top_base, r), shape->interpolation,
                                 top_base, std::span<const double>{}, whole)});
            if (shape->vertical_edges) {
                // One line up each corner (a ring's closing point repeats its first).
                std::vector<std::uint8_t> corner(r.lons.size(), 1);
                for (std::size_t k = 0; k < r.starts.size(); ++k) {
                    const std::size_t end = k + 1 < r.starts.size()
                                                ? static_cast<std::size_t>(r.starts[k + 1])
                                                : r.lons.size();
                    corner[end - 1] = 0;
                }
                // Each end as it counts: from the floor under a corner on the ground
                const std::vector<double> bottoms = based(r.lons, r.lats, 0.0, base);
                const std::vector<double> top_ends = based(r.lons, r.lats, top, top_base);
                std::vector<double> lons;
                std::vector<double> lats;
                std::vector<double> alts;
                std::vector<std::int64_t> starts;
                for (std::size_t i = 0; i < r.lons.size(); ++i) {
                    if (corner[i]) {
                        const double bottom =
                            r.alts[i] == 0.0 && !base ? floor : r.alts[i] + bottoms[i];
                        starts.push_back(static_cast<std::int64_t>(lons.size()));
                        lons.insert(lons.end(), {r.lons[i], r.lons[i]});
                        lats.insert(lats.end(), {r.lats[i], r.lats[i]});
                        alts.insert(alts.end(), {bottom, top_ends[i]});
                    }
                }
                parts.push_back(
                    {PartKind::lines,
                     std::make_shared<gl::LineSet>(
                         part_id(object_id, "edges"), lons, lats, starts, style, alts, DENSIFY_STEP,
                         "straight", gl::HeightBase{}, std::span<const double>{}, whole)});
            }
        }
        if (shape->extrude) {
            auto wall = wall_under(*line_set, colour_or(shape->wall_colour, {0.0, 0.0, 0.0, 0.25}),
                                   part_id(object_id, "wall"), floor);
            if (wall) {
                parts.push_back({PartKind::meshes, std::move(wall)});
            }
        }
    } else if (const auto* points = std::get_if<PointSetItem>(&item)) {
        PointArrays p = point_array(points->points);
        if (on_ground) {
            std::fill(p.alts.begin(), p.alts.end(), 0.0);
        } else if (base) {
            base(p.lons, p.lats, p.alts);
        }
        ga::AtlasKey key;
        std::array<double, 2> anchor = {0.5, 0.5};
        if (!points->icon.empty()) {
            key = ga::icon_key(points->icon, points->icon_size > 0.0 ? points->icon_size : 0.0);
            anchor = points->icon_anchor;
        } else {
            key = ga::symbol_key(
                points->symbol, points->size, colour_or(points->colour, {1.0, 0.0, 0.0, 1.0}),
                colour_or(points->outline_colour, {0.0, 0.0, 0.0, 0.0}), points->outline_width);
        }
        parts.push_back({PartKind::points,
                         std::make_shared<gpts::PointSet>(part_id(object_id, "points"), p.lons,
                                                          p.lats, p.alts, key, anchor)});
        if (points->drop_lines) {
            std::vector<double> lons;
            std::vector<double> lats;
            std::vector<double> alts;
            std::vector<std::int64_t> starts;
            for (std::size_t i = 0; i < p.lons.size(); ++i) {
                if (p.alts[i] != 0.0) {
                    starts.push_back(static_cast<std::int64_t>(lons.size()));
                    lons.insert(lons.end(), {p.lons[i], p.lons[i]});
                    lats.insert(lats.end(), {p.lats[i], p.lats[i]});
                    alts.insert(alts.end(), {p.alts[i], floor});
                }
            }
            if (!starts.empty()) {
                const gl::LineStyle drop_style = {
                    colour_or(points->drop_line_colour, {0.2, 0.2, 0.2, 0.6}),
                    1.0,
                    0.0,
                    0.0,
                    0.0,
                    0.0};
                parts.push_back(
                    {PartKind::lines,
                     std::make_shared<gl::LineSet>(part_id(object_id, "drop"), lons, lats, starts,
                                                   drop_style, alts, DENSIFY_STEP, "straight")});
            }
        }
    } else if (const auto* label = std::get_if<LabelItem>(&item)) {
        const ga::AtlasKey key = ga::label_key(
            label->text, label->font_size, colour_or(label->colour, {0.0, 0.0, 0.0, 1.0}),
            colour_or(label->background, {0.0, 0.0, 0.0, 0.0}), label->padding);
        const double lon[1] = {label->lon};
        const double lat[1] = {label->lat};
        double alt[1] = {on_ground ? 0.0 : label->alt};
        if (base && !on_ground) {
            base(lon, lat, alt);
        }
        parts.push_back({PartKind::points,
                         std::make_shared<gpts::PointSet>(part_id(object_id, "label"), lon, lat,
                                                          alt, key, label->anchor, label->offset)});
    } else if (const auto* mesh = std::get_if<MeshItem>(&item)) {
        PointArrays p = point_array(mesh->points);
        if ((on_ground || mode == "relative") && !p.lons.empty()) {
            // Keeps its shape: its heights from the ground under its centre
            const gl::HeightBase ground = base_of("relative", store);
            if (ground) {
                const double zero[1] = {0.0};
                Vec3 sum;
                for (const Vec3& q : gm::geodetic_to_ecef(p.lons, p.lats, zero)) {
                    sum = sum + q;
                }
                const Vec3 mean = sum * (1.0 / static_cast<double>(p.lons.size()));
                const gm::Geodetic g = gm::ecef_to_geodetic_scalar(mean.x, mean.y, mean.z);
                const double lon[1] = {g.lon};
                const double lat[1] = {g.lat};
                double at[1] = {0.0};
                ground(lon, lat, at);
                for (double& a : p.alts) {
                    a += at[0];
                }
            }
        } else if (base) {
            base(p.lons, p.lats, p.alts);
        }
        const std::vector<Vec3> ecef = gm::geodetic_to_ecef(p.lons, p.lats, p.alts);
        std::vector<gd::Rgba> colours;
        for (const std::string& c : mesh->colours) {
            colours.push_back(colour_or(c, {0.5, 0.5, 0.5, 1.0}));
        }
        parts.push_back({PartKind::meshes, std::make_shared<gmesh::MeshPart>(
                                               part_id(object_id, "mesh"), ecef, mesh->triangles,
                                               colours, p.alts, false, mesh->lit)});
    } else if (const auto* sphere = std::get_if<SphereItem>(&item)) {
        const std::array<double, 3> radii = radii_of(*sphere);
        const Placement at = *placed_item(item, mode, base, store);
        const gvol::Frame& frame = at.frame;
        if (!sphere->image.empty()) {
            // A model made here, its image read as a model's
            auto body = std::make_shared<globe_models::ModelPart>(
                part_id(object_id, "image"),
                globe_models::sphere_model_key(radii, sphere->image, sphere->lit), frame, at.height,
                1.0, 0.0, 0.0, gd::Rgba{1.0, 1.0, 1.0, 1.0}, globe_models::NodeMoves{});
            body->made = std::make_shared<const globe_models::ModelAsset>(
                globe_models::sphere_model(radii, sphere->image, sphere->lit));
            parts.push_back({PartKind::models, std::move(body)});
        } else if (!sphere->fill_colour.empty()) {
            parts.push_back({PartKind::meshes, closed_fill(part_id(object_id, "fill"),
                                                           gvol::ellipsoid_surface(frame, radii),
                                                           sphere->fill_colour, sphere->lit)});
        }
        if (!sphere->colour.empty() && sphere->width > 0.0) {
            auto outline = straight_lines(
                part_id(object_id, "outline"),
                gvol::ellipsoid_rings(frame, radii, sphere->rings, sphere->meridians),
                sphere->colour, sphere->width);
            if (outline) {
                parts.push_back({PartKind::lines, std::move(outline)});
            }
        }
    } else if (const auto* cone = std::get_if<ConeItem>(&item)) {
        const PlacedCone at = placed(*cone, mode, store, heights_zero(item));
        const gvol::Cone shape = cone_of(*cone);
        if (!cone->fill_colour.empty()) {
            parts.push_back({PartKind::meshes, closed_fill(part_id(object_id, "fill"),
                                                           gvol::cone_surface(at.frame, shape),
                                                           cone->fill_colour, cone->lit)});
        }
        if (!cone->colour.empty() && cone->width > 0.0) {
            auto outline = straight_lines(part_id(object_id, "outline"),
                                          gvol::cone_edges(at.frame, shape, cone->side_lines),
                                          cone->colour, cone->width);
            if (outline) {
                parts.push_back({PartKind::lines, std::move(outline)});
            }
        }
        for (Part& p : cone_footprint_parts(*cone, at, object_id, floor, store)) {
            parts.push_back(std::move(p));
        }
    } else if (const auto* image = std::get_if<ImageItem>(&item)) {
        // On the ground the surface drapes it; else at its height above what that counts
        // from, at each point of its grid
        const gimg::ImagePlace place = place_of(*image);
        const int cells = gimg::grid_cells(place);
        const auto [lons, lats] = gimg::grid_lonlat(place, cells);
        std::vector<double> heights(lons.size(), on_ground ? 0.0 : image->alt);
        if (!on_ground && base) {
            base(lons, lats, heights);
        }
        parts.push_back({PartKind::images,
                         std::make_shared<gimg::ImagePart>(part_id(object_id, "image"),
                                                           image->image, place, image->opacity,
                                                           cells, lons, lats, heights, on_ground)});
    } else if (const auto* grid = std::get_if<GridItem>(&item)) {
        // As an image: on the ground the surface drapes it; else its mesh at its height
        // above what that counts from
        globe_grids::GridFrame frame(grid->frame, grid->rows, grid->cols);
        const globe_grids::GridMesh lattice = globe_grids::grid_mesh(frame);
        std::vector<double> heights(lattice.lons.size(), on_ground ? 0.0 : grid->alt);
        if (!on_ground && base) {
            // the points that are none keep their height (they are not drawn)
            std::vector<double> lons = lattice.lons;
            std::vector<double> lats = lattice.lats;
            for (std::size_t k = 0; k < lons.size(); ++k) {
                if (std::isnan(lons[k])) {
                    lons[k] = 0.0;
                    lats[k] = 0.0;
                }
            }
            base(lons, lats, heights);
        }
        std::vector<gd::Rgba> colours;
        for (const std::string& colour : grid->colours) {
            colours.push_back(colour_or(colour, {0.0, 0.0, 0.0, 0.0}));
        }
        const gd::Rgba below = colour_or(grid->below_colour, {0.0, 0.0, 0.0, 0.0});
        auto part = std::make_shared<globe_grids::GridPart>(
            part_id(object_id, "grid"), std::move(frame), grid->levels, colours, below,
            grid->smooth, grid->opacity, lattice, heights, on_ground);
        if (!part->chunks.empty()) {
            parts.push_back({PartKind::grids, std::move(part)});
        }
    } else if (const auto* model = std::get_if<ModelItem>(&item)) {
        const Placement at = *placed_item(item, mode, base, store);
        parts.push_back(
            {PartKind::models, std::make_shared<globe_models::ModelPart>(
                                   part_id(object_id, "model"), model->model, at.frame, at.height,
                                   model->scale, model->minimum_pixel_size, model->maximum_scale,
                                   colour_or(model->tint, {1.0, 1.0, 1.0, 1.0}), model->nodes)});
    }
    if (const std::optional<Transform> transform = transform_of(given)) {
        const Motion motion = motion_of(*transform);
        for (Part& part : parts) {
            part.set->set_motion(motion);
        }
    }
    return parts;
}

// ----------------------------------------------------------------- poses

bool heights_all_zero(const Item& item) {
    return heights_zero(item);
}

bool has_pose(const Item& item) {
    return std::holds_alternative<ModelItem>(item) || std::holds_alternative<SphereItem>(item) ||
           std::holds_alternative<ConeItem>(item) || std::holds_alternative<LabelItem>(item);
}

Item with_pose(const Item& item, const Pose& pose) {
    if (!has_pose(item)) {
        throw std::invalid_argument("only a model, a sphere, a cone or a label has a pose");
    }
    if (!finite({pose.lon, pose.lat, pose.alt, pose.heading, pose.pitch, pose.roll}) ||
        pose.lat < -90.0 || pose.lat > 90.0) {
        throw std::invalid_argument("a pose's values must be numbers, its latitude -90 to 90");
    }
    Item out = item;
    std::visit(
        [&](auto& i) {
            using T = std::decay_t<decltype(i)>;
            if constexpr (std::is_same_v<T, ModelItem> || std::is_same_v<T, SphereItem>) {
                i.lon = pose.lon;
                i.lat = pose.lat;
                i.alt = pose.alt;
                i.heading = pose.heading;
                i.pitch = pose.pitch;
                i.roll = pose.roll;
            } else if constexpr (std::is_same_v<T, ConeItem>) {
                i.lon = pose.lon;
                i.lat = pose.lat;
                i.alt = pose.alt;
                i.azimuth = pose.heading;
                i.elevation = pose.pitch;
                i.roll = pose.roll;
            } else if constexpr (std::is_same_v<T, LabelItem>) {
                i.lon = pose.lon;
                i.lat = pose.lat;
                i.alt = pose.alt;
            }
        },
        out);
    return out;
}

std::optional<Placement> placement_of(const Item& given, const globe_terrain::HeightStore* store) {
    if (!has_pose(given)) {
        return std::nullopt;
    }
    // As build_parts: the heights exaggerated, then what they count from
    const double factor = store != nullptr ? store->exaggeration() : 1.0;
    const Item exaggerated = factor != 1.0 ? scaled(given, factor) : Item{};
    const Item& item = factor != 1.0 ? exaggerated : given;
    const std::string mode = altitude_mode_of(item);
    return placed_item(item, mode, base_of(mode, store, heights_zero(item)), store);
}

Motion motion_between(const Placement& built, const Placement& now) {
    const auto columns = [](const gvol::Frame& f) {
        return transpose(Mat3::rows(f.right, f.front, f.up));
    };
    return {built.frame.origin, now.frame.origin,
            columns(now.frame) * transpose(columns(built.frame))};
}

std::vector<Part> footprint_parts(const ConeItem& given, const std::string& object_id, double floor,
                                  const globe_terrain::HeightStore* store) {
    if (!given.footprint) {
        return {};
    }
    const double factor = store != nullptr ? store->exaggeration() : 1.0;
    const Item item = factor != 1.0 ? scaled(Item{given}, factor) : Item{given};
    const std::string mode = altitude_mode_of(item);
    const ConeItem& cone = std::get<ConeItem>(item);
    return cone_footprint_parts(cone, placed(cone, mode, store, heights_zero(item)), object_id,
                                floor, store);
}

} // namespace mapglobe::globe_objects
