// GlobeLines: polylines on and above the globe, with a width in pixels.
//
// A line set is made of parts (polylines), with a height per vertex. Between its vertices
// a line follows a path: "geodesic", "rhumb", "lonlat" or "straight" (a chord in space).
// Following the globe, long segments are cut into short ones, and each vertex is lifted
// by the largest sag of the chords that meet there. The segments are grouped into chunks
// (GlobeChunks); a chunk is one instanced draw of the line pipeline.

#pragma once

#include <mapglobe/core/globe_chunks.hpp>
#include <mapglobe/core/globe_device.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace mapglobe::globe_drape {
struct GroundLines;
}

namespace mapglobe::globe_lines {

constexpr std::size_t CHUNK_SEGMENTS = 4096; // at most this many segments per chunk
/// How a line runs between its points.
constexpr const char* PATHS[] = {"geodesic", "rhumb", "lonlat", "straight"};
constexpr double GRATICULE_STEPS[] = {30.0, 20.0, 10.0, 5.0, 2.0, 1.0};
constexpr double BLANK = 1e30; // the padding instances: never joined
constexpr double METRES_PER_DEGREE = 111320.0;
constexpr double MERCATOR_MAX_LAT = 89.9; // rhumb lines: where Mercator y is clamped
constexpr float CORNERS[] = {0.0f, -1.0f, 0.0f, 1.0f, 1.0f, -1.0f, 1.0f, 1.0f};

struct GeodesicInverse {
    double azimuth = 0.0;  // at the start, degrees clockwise from north, in (-180, 180]
    double distance = 0.0; // metres
};
/// The geodesic from (lon1, lat1) to (lon2, lat2) on WGS84 (pyproj's Geod.inv: az12, dist).
GeodesicInverse wgs84_inverse(double lon1, double lat1, double lon2, double lat2);

struct LonLat {
    double lon = 0.0;
    double lat = 0.0;
};
/// The point `distance` metres from (lon, lat) along `azimuth` (pyproj's Geod.fwd).
LonLat wgs84_forward(double lon, double lat, double azimuth, double distance);

// ----------------------------------------------------------------- the lines file

struct Lines {
    std::vector<double> lons;
    std::vector<double> lats;
    std::vector<std::int64_t> starts;
};
/// The bytes of a lines file (the bundled coastlines) -> lons, lats, starts. Throws
/// std::invalid_argument if the bytes are not a lines file.
Lines read_lines_file(std::span<const std::uint8_t> data);
/// lons, lats, starts -> the bytes of a lines file (positions as float32).
std::vector<std::uint8_t> write_lines_file(std::span<const double> lons,
                                           std::span<const double> lats,
                                           std::span<const std::int64_t> starts);

// ----------------------------------------------------------------- paths

struct LineStyle {
    globe_device::Rgba colour = {0.0, 0.0, 0.0, 1.0};
    double width = 1.0; // logical pixels
    double dash = 0.0;  // logical pixels; 0 = solid
    double gap = 0.0;
    double dash2 = 0.0; // a second dash and gap after the first (dash-dot)
    double gap2 = 0.0;
};

struct Segments {
    std::vector<Vec3> starts;
    std::vector<Vec3> ends;
};
/// The start and end points (float64 ECEF) of line instance rows (LINE_INSTANCE_FLOATS
/// each).
Segments segment_points(std::span<const float> instances);

/// A longitude difference taken the short way, in -180..180.
double wrap_difference(double d);
/// Mercator y for rhumb lines, clamped at MERCATOR_MAX_LAT.
double mercator_y(double lat);

struct Densified {
    std::vector<double> lons;
    std::vector<double> lats;
    std::vector<double> heights;
    std::vector<std::int64_t> starts;
};
/// Cut every segment of every part into pieces of at most `step` degrees along the path
/// (geodesic: step x 111 km), with heights linear along each segment. "straight" is not
/// cut. Parts of fewer than two points are dropped. heights: one per point, or one for
/// all.
Densified densify_path(std::span<const double> lons, std::span<const double> lats,
                       std::span<const double> heights, std::span<const std::int64_t> starts,
                       double step, const std::string& path);
/// densify_path along "lonlat" at height 0.
Densified densify(std::span<const double> lons, std::span<const double> lats,
                  std::span<const std::int64_t> starts, double step);

// ----------------------------------------------------------------- line sets

/// What a line's heights count from (an object's altitude_mode): adds it to the heights at
/// the densified points (lons, lats).
using HeightBase = std::function<void(std::span<const double> lons, std::span<const double> lats,
                                      std::span<double> heights)>;

/// One set of polylines with one style. Owner: LineSets. A set whose heights are all 0, that
/// follows the globe and has no base lies on the ground. Chunk instances: a blank instance,
/// the segments in line order, a blank instance.
class LineSet : public globe_chunks::ChunkedSet {
public:
    LineSet(globe_chunks::SetId id, std::span<const double> lons, std::span<const double> lats,
            std::span<const std::int64_t> starts, const LineStyle& style,
            std::span<const double> heights, double densify_step = 0.1,
            const std::string& path = "lonlat", const HeightBase& base = {});

    LineStyle style;
    std::string path;
    double height = 0.0;
    std::size_t segment_count = 0;
    double lift = 0.0;        // the largest lift of a vertex
    double sag = 0.0;         // straight: how far the longest chord dips
    std::vector<Vec3> points; // the densified, lifted points (ECEF)
    std::vector<std::int64_t> point_starts;

    /// A set on the ground, as terrain drapes it (globe_drape): made when first asked for.
    const globe_drape::GroundLines& ground_lines() const;

private:
    mutable std::shared_ptr<const globe_drape::GroundLines> ground_lines_;

    void build(std::span<const double> lons, std::span<const double> lats,
               std::span<const std::int64_t> starts, std::span<const double> heights,
               double densify_step, const HeightBase& base, double& lowest, double& highest);
    void add_chunk(const std::vector<std::size_t>& index, const std::vector<Vec3>& a,
                   const std::vector<Vec3>& b, const std::vector<double>& dist_a,
                   const std::vector<double>& dist_b);
};

/// The graticule spacing (degrees) for a view whose centre is range_m away.
double graticule_step(double range_m, double tan_half_fov);
bool is_multiple(double value, double of);
/// How far towards the poles a graticule meridian goes.
double meridian_limit(double lon, double step);
/// Meridians and parallels every `step` degrees.
Lines graticule_lines(double step);

/// All line sets of the scene, drawn after the surface. Owner: GlobeScene.
class LineSets : public globe_chunks::ChunkedSets {
public:
    bool graticule_on = false;
    LineStyle graticule_style = {{1.0, 1.0, 1.0, 0.45}, 1.0, 4.0, 4.0, 0.0, 0.0};
    std::vector<std::pair<double, std::shared_ptr<LineSet>>> graticules; // made when needed

    LineSet* graticule(double step);
    std::vector<globe_chunks::ChunkedSet*> all_sets() const override;
    void choose(const globe_camera::GlobeCamera& camera, double centre_range) override;
    /// Add the culled chunks' draws and uniform rows to each depth slice they touch.
    /// ground: only the sets on the ground (true), only the others (false), or all.
    void build_draws(globe_device::RenderDevice& device, const globe_camera::GlobeCamera& camera,
                     Vec3 eye, std::vector<globe_device::DepthSlice>& slices, double near_plane,
                     long long frame_no, std::optional<bool> ground);
    /// The sets on the ground, draped on the terrain of the surface's last frame: one
    /// draw for each set and tile it has a piece in, in place of
    /// build_draws(..., true).
    void build_drape_draws(globe_device::RenderDevice& device,
                           const globe_camera::GlobeCamera& camera, Vec3 eye,
                           std::vector<globe_device::DepthSlice>& slices, double near_plane,
                           long long frame_no, globe_tiles::SurfaceTiles& surface);
};

} // namespace mapglobe::globe_lines
