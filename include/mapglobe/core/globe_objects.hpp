// GlobeObjects: the globe's objects, the counterparts of the 2D map's items, as plain
// data, and how each becomes the parts that the line, point and mesh sets draw.
//
// Conventions as on the 2D map: a point is lon, lat and alt (alt in
// metres, 0 when left out, counted as the item's altitude_mode says); colours are
// "#rrggbb" or "#aarrggbb" (an empty string: none); widths and sizes are in screen pixels.
//
// altitude_mode: what the heights count from.
// | Mode | Heights |
// |---|---|
// | "auto" (the default) | "ground" when all the item's heights are 0, else "msl" |
// | "ground" | on the ground: the heights are ignored |
// | "relative" | metres above the ground |
// | "msl" | metres above mean sea level (the geoid) |
// | "ellipsoid" | metres above the WGS84 ellipsoid |
// Without terrain the ground and the sea are the ellipsoid, so "relative" and "msl" are
// "ellipsoid" then. A MeshItem keeps its shape: on the ground, or relative, its heights
// count from the ground under its centre.
//
// | Item | 2D counterpart | Parts |
// |---|---|---|
// | PointSetItem | GeoPointSetItem | a symbol or icon at each point; drop lines |
// | LabelItem | LabelItem | text in a box at a point |
// | ShapeItem, open | GeoShapeItem, open | a polyline; a wall down to the ground |
// | ShapeItem, closed | GeoShapeItem, closed | the outline and the fill; a prism; a wall |
// | ShapeItem, a corridor | a band (the same rings) | as a closed shape |
// | MeshItem | (new) | a mesh from given triangles |
// | SphereItem | its outline seen from above | a closed mesh; outline rings |
// | ConeItem | its footprint, or its outline from above | a closed mesh; edges; a footprint |
// | ImageItem | its outline (an image overlay) | an image on the ground or in the air |
// | GridItem | none (its own GeoGridItem) | coloured cells on the ground or in the air |
// | ModelItem | none (a symbol at its place) | a copy of a glTF model |
// | Grid3DItem | none | a 3D grid seen through as a cloud (globe_grids3d) |

#pragma once

#include <mapglobe/core/globe_chunks.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_grids.hpp>
#include <mapglobe/core/globe_grids3d.hpp>
#include <mapglobe/core/globe_meshes.hpp>
#include <mapglobe/core/globe_models.hpp>
#include <mapglobe/core/globe_terrain.hpp>
#include <mapglobe/core/vec.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace mapglobe::globe_lines {
class LineSet;
}

namespace mapglobe::globe_objects {

constexpr double DENSIFY_STEP = 0.1;     // degrees along a path between densified points
constexpr int STRAIGHT_WALL_PIECES = 64; // a straight line's wall follows the ground so
// The symbols, as a 2D map draws them: cross is a +, x a ×.
constexpr const char* SYMBOLS[] = {"circle", "square", "triangle", "diamond", "cross", "x", "star"};
/// What an item's heights count from (above).
constexpr const char* ALTITUDE_MODES[] = {"auto", "ground", "relative", "msl", "ellipsoid"};
// Above the ground ("relative"): lines and fills are cut this fine (degrees; geodesic: x 111
// km), so that they follow the terrain; a line into at most RELATIVE_POINTS points
constexpr double RELATIVE_STEP = 0.002;
constexpr double RELATIVE_POINTS = 20000.0;
constexpr double MAX_MEASURE = 1e30; // a shape's measures: float32 high parts in the shaders

/// lon, lat, alt.
using GeoPoint = std::array<double, 3>;
using Ring = std::vector<GeoPoint>;

struct PointArrays {
    std::vector<double> lons;
    std::vector<double> lats;
    std::vector<double> alts;
};
/// Points -> lons, lats, alts.
PointArrays point_array(std::span<const GeoPoint> points);

struct RingArrays {
    std::vector<double> lons;
    std::vector<double> lats;
    std::vector<double> alts;
    std::vector<std::int64_t> starts;
};
/// Rings (point lists) -> lons, lats, alts, starts. Empty rings are left out. close:
/// repeat each ring's first point at its end (a closed outline), unless it is there.
RingArrays ring_arrays(std::span<const Ring> rings, bool close);

/// The colour of a text, or `fallback` for an empty or unreadable one.
globe_device::Rgba colour_or(const std::string& text, const globe_device::Rgba& fallback);

/// Many points with one symbol or icon (GeoPointSetItem). symbol: one of SYMBOLS, size
/// (pixels) across, in colour with an outline. icon: an image file drawn instead, at its
/// own size (or, with icon_size, scaled so that its longer side is icon_size pixels), with
/// icon_anchor the place in the image that sits on the point (fractions from the top
/// left). drop_lines: a line from each point above the ground down to it.
struct PointSetItem {
    std::vector<GeoPoint> points;
    std::string colour = "#ff0000";
    double size = 8.0;
    std::string outline_colour = "#ffffff";
    double outline_width = 1.0;
    std::string symbol = "circle";
    std::string icon;
    std::array<double, 2> icon_anchor = {0.5, 0.5};
    bool drop_lines = false;
    std::string drop_line_colour = "#a0303030";
    double icon_size = 0.0;
    std::string altitude_mode = "auto";
};

/// Text at a point (LabelItem): lines split at newlines, in a box of `background` (""
/// for none). anchor: the place in the label that sits on the point (fractions from the
/// top left); offset: pixels from there (x right, y down).
struct LabelItem {
    double lon = 0.0;
    double lat = 0.0;
    std::string text;
    double alt = 0.0;
    std::string colour = "#000000";
    double font_size = 12.0;
    std::string background = "#c0ffffff";
    double padding = 3.0;
    std::array<double, 2> anchor = {0.5, 0.5};
    std::array<double, 2> offset = {0.0, 0.0};
    std::string altitude_mode = "auto";
};

/// A rigid motion in ECEF (a ShapeItem's or a MeshItem's `transform`): a point as given (its
/// lon, lat and alt, where it would be drawn without one) is drawn at rotation * p +
/// translation. An orbit drawn in an inertial frame is its points turned about the Earth's
/// axis at each tick (GlobeScene::set_object_transform). Only for an item wholly in the
/// air (check_transform): what is on the ground, counted from it or reaches down to it
/// cannot move as a whole.
struct Transform {
    Mat3 rotation = Mat3::identity();
    Vec3 translation;
};

/// Rings of points, open (lines) or closed (polygons), like GeoShapeItem. interpolation:
/// how the edges run between the points (globe_lines::PATHS). Closed shapes are filled in
/// fill_colour ("" for none), even-odd. top_altitude: a prism from the rings up to there,
/// with a top, walls and an outline at the bottom and the top; vertical_edges: a line up
/// each corner. extrude: a wall from the outline down to the ground, in wall_colour.
/// top_altitude_mode: what the top counts from ("": as altitude_mode; "auto" is then "msl"
/// and "ground" "relative", since the top has a height).
/// corridor_width (metres, above 0; open shapes only): each line becomes a band that wide,
/// its corners turned as `corners` says (globe_outlines::CORNERS), and the bands are drawn
/// as a closed shape is: filled, at an altitude, as a prism with top_altitude, with a wall
/// (globe_outlines::corridor; a 2D map draws the same rings). Not for "straight" lines.
/// measures (open lines only, not corridors): a value at each point of the rings, in
/// order, rising along each ring: what the application measures a track by (a time, a
/// distance), or none. Only the part whose measures lie in `shown` (from, to; either may be
/// infinite) is drawn, the line and its wall cut where it starts and ends, between points
/// too; GlobeScene::set_object_range changes it without building anything again. A 2D map
/// draws the same part (map_outline).
/// line_colours (open shapes only, not corridors): a colour for each ring's line, in place
/// of colour (rings of one colour are drawn as one set; GlobeScene::set_segments).
/// transform: the shape moved as a whole (Transform); a 2D map draws it moved too.
struct ShapeItem {
    std::vector<Ring> rings;
    bool closed = false;
    std::string interpolation = "geodesic";
    std::string colour = "#000000";
    double width = 2.0;
    double dash = 0.0;
    double gap = 0.0;
    std::string fill_colour;
    bool extrude = false;
    std::string wall_colour = "#40000000";
    std::optional<double> top_altitude;
    bool vertical_edges = false;
    double dash2 = 0.0;
    double gap2 = 0.0;
    std::string altitude_mode = "auto";
    std::string top_altitude_mode;
    double corridor_width = 0.0;
    std::string corners = "round";
    std::vector<double> measures;
    std::array<double, 2> shown = {-std::numeric_limits<double>::infinity(),
                                   std::numeric_limits<double>::infinity()};
    std::vector<std::string> line_colours;
    std::optional<Transform> transform;
};

/// Triangles between points, in one colour (colours of one) or one per point. lit: shaded
/// in the lit look. transform: the mesh moved as a whole (Transform).
struct MeshItem {
    std::vector<GeoPoint> points;
    std::vector<globe_meshes::Triangle> triangles;
    std::vector<std::string> colours = {"#808080"};
    bool lit = true;
    std::string altitude_mode = "auto";
    std::optional<Transform> transform;
};

/// A sphere or an ellipsoid: its centre at lon, lat, alt (alt
/// counted as altitude_mode says; on the ground or relative, from the ground under the
/// centre), and `radius` metres, or `radii` (right, front, up: east, north and up before it
/// is turned by heading, pitch and roll; globe_volumes). It keeps its shape: vertical
/// exaggeration raises its centre, not its size. fill_colour ("" for none), lit as a mesh;
/// seen through, its far side is drawn before its near side. `image` ("" for none): a
/// picture over it in place of the fill colour (a body: the Moon), the file as the Host
/// reads it, an equirectangular map round its up axis: longitude 0 at its front, 90 east at
/// its left (as on the Earth seen from outside), latitude 90 at its top (pitch -90 turns
/// its front down, to the Earth, its top to the north); drawn as a model is
/// (globe_models::sphere_model): opaque, lit unless lit is false (the Sun), casting and
/// receiving shadows; picked with the index -1. An outline in colour, width pixels:
/// `rings` round it (1: round the middle) and `meridians` over its top (each 0 to
/// globe_volumes::MAX_RINGS). On a 2D map: its outline seen from above (map_outline).
struct SphereItem {
    double lon = 0.0;
    double lat = 0.0;
    double alt = 0.0;
    double radius = 1000.0;
    std::optional<std::array<double, 3>> radii;
    double heading = 0.0;
    double pitch = 0.0;
    double roll = 0.0;
    std::string fill_colour = "#602060ff";
    std::string colour = "#ff2060ff";
    double width = 1.0;
    int rings = 1;
    int meridians = 0;
    bool lit = true;
    std::string altitude_mode = "auto";
    std::string image;
};

/// A cone or a sensor's volume: its apex at lon, lat, alt
/// (counted as altitude_mode says; on the ground, or relative, from the ground under it);
/// from min_range metres (0: the apex) to range, the far end a spherical cap; its shape
/// (globe_volumes::CONE_SHAPES, globe_volumes::Cone): "circle", half_angle degrees round its
/// centre line; "ellipse" or "rectangle", half_angles across and up (both half_angle when
/// left out); "sector", sector_azimuths from and to (clockwise from the front; equal: all
/// round) and sector_elevations from and to, about the local horizon when its frame is not
/// turned (a radar's coverage). Its frame, and so its centre line (the front), set in one
/// of three ways: turned by azimuth (clockwise from north), elevation (above the horizon)
/// and roll, as a sphere is by heading, pitch and roll; or towards `target` (lon, lat, alt,
/// counted as the apex), or along `direction` (ECEF), its
/// right side level and then turned by roll (globe_volumes::frame_along). It keeps its
/// shape: vertical exaggeration raises the apex and the target, not the cone. fill_colour
/// ("" for none), lit as a mesh, seen through far side first; an outline in colour, width
/// pixels: the rims of its ends and lines along its sides (at a rectangle's or a sector's
/// corners, else side_lines evenly round, 0 to globe_volumes::MAX_RINGS). footprint: where
/// it meets the Earth as seen from the apex, as drawn (globe_volumes::cone_footprint), on
/// the ground in footprint_colour (its outline) and footprint_fill_colour; on the level of
/// the ground under the apex, not cut by the terrain's relief. On a 2D map: the footprint,
/// or else its outline seen from above (map_outline).
struct ConeItem {
    double lon = 0.0;
    double lat = 0.0;
    double alt = 0.0;
    std::string shape = "circle";
    double half_angle = 10.0;
    std::optional<std::array<double, 2>> half_angles;
    std::array<double, 2> sector_azimuths = {-30.0, 30.0};
    std::array<double, 2> sector_elevations = {0.0, 30.0};
    double range = 10000.0;
    double min_range = 0.0;
    double azimuth = 0.0;
    double elevation = 0.0;
    double roll = 0.0;
    std::optional<GeoPoint> target;
    std::optional<std::array<double, 3>> direction;
    std::string fill_colour = "#60ff8020";
    std::string colour = "#ffff8020";
    double width = 1.0;
    int side_lines = 4;
    bool footprint = false;
    std::string footprint_colour = "#ffff8020";
    std::string footprint_fill_colour = "#50ff8020";
    bool lit = true;
    std::string altitude_mode = "auto";
};

/// A picture on the globe (globe_images): the file `image`
/// (as the Host reads it: PNG, JPEG and others), on a longitude/latitude `box` (west, south,
/// east, north; east at or below west crosses 180) or on four `corners` (lon, lat of its top
/// left, top right, bottom right and bottom left: a convex quadrilateral; the image's
/// straight lines are straight in longitude and latitude), one of the two. On the ground
/// (alt 0; draped on the terrain, under ground fills and lines), or at alt metres, counted
/// as altitude_mode says at each point of it ("relative" follows the ground under it).
/// opacity: 0 to 1, times the image's own alpha. A file is read once while objects show
/// it. On a 2D map: its outline (map_outline).
struct ImageItem {
    std::string image;
    std::optional<std::array<double, 4>> box;
    std::optional<std::array<std::array<double, 2>, 4>> corners;
    double alt = 0.0;
    double opacity = 1.0;
    std::string altitude_mode = "auto";
};

/// Coloured cells (globe_grids), as the 2D map's GeoGridItem:
/// rows x cols cells placed by `frame` (regular in longitude and latitude, in metres of a
/// local frame, by range and azimuth from a centre, or by their corners: globe_grids::Frame),
/// their `levels` row by row (NaN: none, not drawn). A level of 0 to 1 takes colours[floor
/// (level x n)] of the n colours (1 to globe_grids::MAX_COLOURS), the last above 1; one below
/// 0 below_colour ("" for none). smooth: where a cell has a level, the levels of the four
/// nearest cells that have one blended (not for a corner frame). On the ground (alt 0; draped
/// on the terrain, under ground fills and lines), or at alt metres, counted as altitude_mode
/// says at each point of it; opacity 0 to 1, times the colours' alpha. Picked, its index is
/// the cell's (row x cols + col), and only where a cell has a level. On a 2D map: nothing
/// (map_outline), as it has its own.
struct GridItem {
    globe_grids::Frame frame;
    int rows = 0;
    int cols = 0;
    std::vector<float> levels;
    std::vector<std::string> colours;
    std::string below_colour;
    bool smooth = false;
    double alt = 0.0;
    double opacity = 1.0;
    std::string altitude_mode = "auto";
};

/// A copy of a glTF 2.0 model (globe_models):
/// the file `model` (.glb, or .gltf with its buffers and images in data URIs or beside it),
/// read once while objects show it. Its origin at lon, lat, alt, counted as altitude_mode
/// says (on the ground, or relative, from the ground under it); turned by heading (its front,
/// glTF's +Z, clockwise from north), pitch (the front raised) and roll (the right side
/// lowered), glTF's +Y up; scale times its own size. minimum_pixel_size: drawn at least about
/// that many logical pixels across (its bounding sphere about the origin), so larger than its
/// scale when far away, but at most maximum_scale (0: no limit) times its own size. tint
/// ("" for none) multiplies its colours; with alpha below 1 it is seen through. nodes: named
/// nodes turned or moved (globe_models::NodeMove), as an articulation; names it does not have
/// are ignored. It keeps its shape: vertical exaggeration raises its origin. Lit as a mesh,
/// and casts and receives shadows. Picked, its index is the glTF node hit. On a 2D map:
/// nothing (map_outline); the 2D map shows a symbol at its place.
struct ModelItem {
    std::string model;
    double lon = 0.0;
    double lat = 0.0;
    double alt = 0.0;
    double heading = 0.0;
    double pitch = 0.0;
    double roll = 0.0;
    double scale = 1.0;
    double minimum_pixel_size = 0.0;
    double maximum_scale = 0.0;
    std::string tint;
    globe_models::NodeMoves nodes;
    std::string altitude_mode = "auto";
};

/// A 3D grid of values seen through as a cloud (globe_grids3d): a grid's frame (lon/lat, local or
/// polar; globe_grids::Frame, not corners) with a vertical axis, layers x rows x cols cells, their
/// `levels` layer by layer and row by row (NaN: none). Lon/lat and local frames: layer k at
/// heights[k] metres (increasing, at least two; no elevations). A polar frame (a radar volume,
/// levels[sweep][ray][gate]): its columns are gates by slant range along the beam (range0, drange),
/// which bends with the 4/3 Earth; its rows rays (azimuth0, dazimuth); sweep k at elevations[k]
/// degrees above the horizon (increasing, at least one; no heights), beam_width degrees wide
/// (values reach half of it beyond the lowest and the highest sweep), from the antenna at alt
/// metres. Heights count as altitude_mode says: "msl" (also "auto") or "ellipsoid"; sea level is
/// taken at the grid's middle. A level of 0 to 1 takes colours[floor(level x n)] of the n colours
/// (1 to globe_grids3d::MAX_COLOURS, each with its opacity), the last above 1; one below 0
/// below_colour ("" for none). A colour's opacity is that of opacity_distance metres of it, true
/// metres: the vertical exaggeration draws the cloud taller, not denser. smooth: the levels blended
/// between the cells' centres (else each cell one colour). At most globe_grids3d::MAX_CELLS_ALONG
/// cells along an axis and globe_grids3d::MAX_CELLS in all. Unlit, its own colours in both looks;
/// in the lit look seen through the haze, as other objects are. It casts no shadows. Drawn after
/// everything else, stopped by the ground and the objects in it. Picked where the ray gathers half
/// its opacity; its index is that cell's in its levels, (layer x rows + row) x cols + col. On a 2D
/// map: its footprint (map_outline).
struct Grid3DItem {
    globe_grids::Frame frame;
    int rows = 0;
    int cols = 0;
    std::vector<double> heights;
    std::vector<double> elevations;
    double beam_width = 1.0;
    double alt = 0.0;
    std::vector<float> levels;
    std::vector<std::string> colours;
    std::string below_colour;
    bool smooth = true;
    double opacity_distance = 1000.0;
    std::string altitude_mode = "auto";
};

using Item = std::variant<PointSetItem, LabelItem, ShapeItem, MeshItem, SphereItem, ConeItem,
                          ImageItem, GridItem, ModelItem, Grid3DItem>;

/// Throws std::invalid_argument for an item the Python constructors refuse: an unknown
/// symbol, interpolation or altitude mode, or a top_altitude on an open shape (but a
/// corridor); and for a corridor on a closed or "straight" shape, or unknown corners; and
/// for a sphere, a cone, an image or a grid that is not as described above (a cone with
/// both a target and a direction, an image with neither a box nor corners, a grid without
/// rows x cols levels or with a colour that is not one, among others); and for line
/// colours or a transform that check_transform refuses.
void validate(const Item& item);
/// Throws std::invalid_argument unless the transform's values are numbers and its rotation
/// is one (within 1e-6; is_rotation).
void check_transform(const Transform& transform);
/// The same, and unless the item can take it: a ShapeItem or a MeshItem wholly in the air
/// (its heights, and a prism's top, counted from sea level or the ellipsoid, not on the
/// ground or from it; no wall down to the ground).
void check_transform(const Item& item, const Transform& transform);
/// The motion that draws the points as given where the transform puts them.
Motion motion_of(const Transform& transform);
/// A shape's or a mesh's transform; nothing for the other items.
std::optional<Transform> transform_of(const Item& item);

/// A corridor (corridor_width above 0) as the closed shape of its bands; any other shape as
/// it is.
ShapeItem as_drawn(const ShapeItem& item);

/// What a 2D map draws for a new 3D object, as rings: a shape's own (a corridor's bands, an
/// open shape's lines; a track's, with measures, only the part in `shown`, cut between points
/// where the globe cuts it: on its path, the heights linear in between; none if no part is),
/// a sphere's outline seen from above (closed), a cone's footprint (if it has one and reaches
/// the Earth), or else its outline seen from above; an image's outline (closed); a 3D grid's
/// footprint (globe_grids3d::footprint: its frame's outer edge, a radar's ground under its
/// beams). Points, labels, meshes and grids: none, as they have their own.
/// store: as for build_parts (what the heights count from, the exaggeration), for a cone's
/// footprint as on the globe.
std::vector<Ring> map_outline(const Item& item, const globe_terrain::HeightStore* store = nullptr);

/// The item's altitude_mode, "auto" decided: "ground" or "msl".
std::string altitude_mode_of(const Item& item);
/// What a prism's top counts from: "relative", "msl" or "ellipsoid" (above).
std::string top_altitude_mode_of(const ShapeItem& item);
/// Where the object is depends on the ground's heights ("relative"; a MeshItem, a SphereItem
/// or a ConeItem on the ground; a cone's footprint): it is made again when better heights
/// arrive.
bool follows_ground(const Item& item);
/// Where the object is depends on sea level ("msl"): made again when the terrain changes.
bool follows_sea(const Item& item);

/// What draws a part: the line, point, mesh, image or model sets (grids: the image sets
/// too). grids3d: a 3D grid, which the scene's volumes draw (no parts; a pick's kind).
enum class PartKind { lines, points, meshes, images, grids, models, grids3d };

struct Part {
    PartKind kind;
    std::shared_ptr<globe_chunks::ChunkedSet> set;
};

// What reaches down to the ground (walls, drop lines, a prism's walls and edges from the
// ground) reaches down to `floor`: the ellipsoid (0) without terrain. With terrain it is
// below all the ground in view, and the terrain drawn hides what is under it, so these end
// where they meet the ground.

/// A wall from a line set's points down to the floor, or nothing for fewer than two points.
std::shared_ptr<globe_meshes::MeshPart> wall_under(const globe_lines::LineSet& line_set,
                                                   const globe_device::Rgba& colour,
                                                   globe_chunks::SetId part_id,
                                                   double floor = 0.0);
/// The fill of a closed ShapeItem: the bottom, and for a prism its top and walls. rings:
/// its points, with the heights as given (0 for an item on the ground); store: what
/// "relative" and "msl" heights count from.
std::vector<Part> shape_fill(const ShapeItem& item, const std::string& object_id, RingArrays rings,
                             double floor = 0.0, const globe_terrain::HeightStore* store = nullptr);
/// The parts of one object (validated first), moved by its transform. Part ids are
/// (object_id, role); a shape with line colours has a line (and a wall) for each colour,
/// "line", "line 2" and on. store: what "relative" and "msl" heights count from (null, or
/// without terrain: the ellipsoid), and the vertical exaggeration: the heights are drawn
/// that many times as high above what they count from, and heights above the ellipsoid
/// that many times as high above sea level.
std::vector<Part> build_parts(const Item& item, const std::string& object_id, double floor = 0.0,
                              const globe_terrain::HeightStore* store = nullptr);
/// The object has parts that reach down to the floor.
bool reaches_floor(const Item& item);
/// A 3D grid as the scene draws it (globe_grids3d): its heights drawn as objects' are
/// (store: sea level at its middle, and the vertical exaggeration; null: the ellipsoid).
/// Throws std::invalid_argument as validate does.
globe_grids3d::Volume volume_of(const Grid3DItem& item,
                                const globe_terrain::HeightStore* store = nullptr);
/// The item with every height (and a prism's top) multiplied by factor; a 3D grid as it is
/// (volume_of draws it exaggerated).
Item scaled(const Item& item, double factor);

// ----------------------------------------------------------------- poses

/// Where an object stands and how it is turned (GlobeScene::set_object_pose): lon, lat
/// (degrees) and alt (metres, counted as the item's altitude_mode says), heading, pitch and
/// roll (degrees: a cone's azimuth, elevation and roll; a cone aimed at a target or along a
/// direction keeps its aim and takes only the roll; a label only moves).
struct Pose {
    double lon = 0.0;
    double lat = 0.0;
    double alt = 0.0;
    double heading = 0.0;
    double pitch = 0.0;
    double roll = 0.0;
};

/// The item's heights are all 0: it lies on the ground as it would without the vertical
/// exaggeration (a label at 0 is drawn on the ground).
bool heights_all_zero(const Item& item);
/// The item has a pose: a model, a sphere (or an ellipsoid), a cone or a label.
bool has_pose(const Item& item);
/// The item at a pose, the rest of it as it was. Throws std::invalid_argument for an item
/// without a pose (has_pose), and for a pose whose values are not numbers or whose latitude
/// is beyond -90 to 90.
Item with_pose(const Item& item, const Pose& pose);
/// Show the item's measures from `from` to `to` (ShapeItem::shown). Throws
/// std::invalid_argument, and changes nothing, for an item without measures and for a
/// range that is not two numbers (infinities are; NaN is not). check: only check.
void set_range(Item& item, double from, double to, bool check = false);

/// Where an object with a pose stands as drawn: its frame (its origin, and its axes turned
/// as the item says; a label's are ECEF's own, as it only moves), its origin's height above
/// the ellipsoid, and a cone's ground level under its apex.
struct Placement {
    globe_volumes::Frame frame;
    double height = 0.0;
    double level = 0.0;
};
/// store: as for build_parts, which places the item the same way. Nothing for an item
/// without a pose.
std::optional<Placement> placement_of(const Item& item,
                                      const globe_terrain::HeightStore* store = nullptr);
/// The motion from where an object was built to where it stands now.
Motion motion_between(const Placement& built, const Placement& now);
/// A cone's footprint parts (roles "footprint fill" and "footprint line"), as build_parts
/// makes them: none without a footprint, or where it misses the Earth.
std::vector<Part> footprint_parts(const ConeItem& cone, const std::string& object_id,
                                  double floor = 0.0,
                                  const globe_terrain::HeightStore* store = nullptr);

} // namespace mapglobe::globe_objects
