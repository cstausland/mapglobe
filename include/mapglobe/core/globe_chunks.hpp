// GlobeChunks: what line sets, point sets and mesh parts share.
//
// The items of a set are grouped into chunks by 10 degree cells. A chunk is one instanced
// draw: a GPU buffer of its items, a bounding sphere and a horizon culling point.
// Positions are float64 ECEF split into float32 high and low parts, made relative to the
// eye in the shaders.

#pragma once

#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_tiles.hpp>
#include <mapglobe/core/vec.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace mapglobe::globe_chunks {

constexpr double CELL_DEGREES = 10.0; // chunks are cut along a 10 degree grid
constexpr double DEPTH_PULL = 5e-4;   // fraction of the distance moved towards the eye
constexpr double DEPTH_STEP = 1.0 / 16777216.0; // a step of a 24-bit depth buffer
constexpr double FITTED_STEPS = 8.0;            // the depth steps a fitted pull keeps (fitted_pull)
constexpr globe_device::Rgba HALO_COLOUR = {1.0, 0.85, 0.2, 0.75}; // under highlights
constexpr double HALO_WIDTH = 6.0; // pixels added to a highlighted line's width or point

struct HighLow {
    std::vector<std::array<float, 3>> high;
    std::vector<std::array<float, 3>> low;
};
/// float64 points -> float32 high and low parts: high + low is the point to well under a
/// millimetre on the Earth.
HighLow split_high_low(std::span<const Vec3> points);
/// One float64 value -> its float32 high and low parts.
std::array<float, 2> split_value(double value);

/// The pull towards the eye that keeps a draw at most `farthest` away in front of what
/// lies in its own place, in a slice whose projection starts at near_plane: FITTED_STEPS
/// steps of depth there (a step spans DEPTH_STEP * distance^2 / near_plane, twice that
/// when a slice has half the depth range), never more than DEPTH_PULL. A fill's skirts
/// take it: pulled as far as the fill, a band at their top shows above the ground in
/// front, a faint line along the seam.
double fitted_pull(double farthest, double near_plane);

/// Item indices grouped by the 10 degree cell of their lon/lat, in their own order inside
/// a cell, and cut into pieces of at most `limit`.
std::vector<std::vector<std::size_t>> cell_groups(std::span<const double> lons,
                                                  std::span<const double> lats, std::size_t limit);

/// Items of one set near each other: one instanced draw. Owner: its set.
class Chunk {
public:
    /// points: ECEF of what is drawn, for the bounds. instances: the float32 rows for the
    /// GPU (the layout is the kind's). count: how many instances are drawn.
    Chunk(std::span<const Vec3> points, std::vector<float> instances, int count);

    Vec3 centre;
    double cx;
    double cy;
    double cz;
    double radius;
    std::optional<Vec3> horizon;
    std::vector<float> instances;
    int count;
    int buffer = 0;
    long long last_frame = 0;
    std::vector<std::size_t> point_index; // point sets: the points' numbers in the set
};

/// The id of a set: (object id, part) for object parts; (name, "") for others. Compared
/// as the Python tuples / strings are.
struct SetId {
    std::string first;
    std::string second;
    bool is_tuple = false;
    bool operator==(const SetId& o) const {
        return first == o.first && second == o.second && is_tuple == o.is_tuple;
    }
};

/// The measures a measured set draws: from `from` to `to` (globe_objects::ShapeItem's
/// `shown`). A part of the set whose measures lie outside is cut away.
struct MeasureRange {
    double from = 0.0;
    double to = 0.0;
};
/// A measure range brought within lowest..highest (the set's measures) and a little beyond,
/// so that it is finite and the same where it reaches past them: an open end
/// (an infinity) draws as one at the first or last measure.
MeasureRange bounded(const MeasureRange& range, double lowest, double highest);

/// A set whose items are in chunks. Subclasses fill `chunks` and then call finish().
///
/// A set can be moved as a whole after it is built (set_motion: an object given a new
/// pose): its chunks keep the points they were built with, and the draws' rows turn the
/// view and take the eye back by the motion (put_motion), so nothing is built or uploaded
/// again. Culling, picking and shadows follow it.
class ChunkedSet {
public:
    explicit ChunkedSet(SetId id);
    virtual ~ChunkedSet() = default;

    SetId set_id;
    std::uint64_t serial; // its own, never reused (what is draped on the ground keys on it)
    bool visible = true;
    bool highlighted = false;
    double z = 0.0;
    std::string owner; // the object it is part of (for picking)
    std::vector<std::unique_ptr<Chunk>> chunks;
    double low = 0.0; // the geodetic heights everything lies between
    double high = 0.0;
    bool ground = false;
    std::vector<Vec3> centres;
    std::vector<double> radii;
    std::vector<Vec3> horizons; // NaN: no horizon point
    std::optional<Motion> motion; // set_motion's
    /// A measured set (a track): each chunk's lowest and highest measure; empty for a set
    /// without measures.
    std::vector<std::array<double, 2>> chunk_measures;
    /// A measured set's part that is drawn and picked; none: all of it.
    std::optional<MeasureRange> range;

    /// Whether some of a chunk is drawn: always without a range; else whether its measures
    /// reach into the range (an empty range, from at or after to, draws nothing).
    bool in_range(std::size_t chunk) const;

    /// The chunks' bounding spheres and horizon points as arrays, for culling. A set built
    /// again is where it was built: its motion is dropped.
    void finish();
    /// Move it as a whole from where it was built (nothing: back there). The bounding
    /// spheres move with it, the horizon points are made again for them, and its heights
    /// are those of the spheres.
    void set_motion(const std::optional<Motion>& moved);
    /// Points as built, to where they are drawn.
    void place(std::vector<Vec3>& points) const;

private:
    // Where it was built (set_motion)
    std::vector<Vec3> built_centres_;
    std::vector<Vec3> built_horizons_;
    double built_low_ = 0.0;
    double built_high_ = 0.0;
};

/// A moved set's row (lines, points, meshes): the view (0..15) turned by the motion, and
/// the eye (48..55) taken back by it, so that a point as built is drawn where the motion
/// takes it. view: the rotation the row had (the camera's, or the light's).
void put_motion(globe_device::Row& row, const Mat3& view, Vec3 eye, const Motion& motion);

/// A shown set and its culled chunk indices.
struct Culled {
    ChunkedSet* set;
    std::vector<std::size_t> index;
};

/// All sets of one kind in the scene. Owner: GlobeScene.
class ChunkedSets {
public:
    virtual ~ChunkedSets() = default;

    std::vector<std::shared_ptr<ChunkedSet>> sets;
    std::vector<std::shared_ptr<ChunkedSet>> retired;
    std::vector<ChunkedSet*> shown; // this frame's sets (choose)
    std::vector<Culled> culled;     // this frame's culled chunks (cull)
    int corner_buffer = 0;
    int last_draw_count = 0;
    int last_item_count = 0;

    /// Add a set, replacing the one with its id (through remove, which kinds extend).
    virtual void add(std::shared_ptr<ChunkedSet> chunk_set);
    virtual void remove(const SetId& set_id);
    ChunkedSet* find(const SetId& set_id) const;
    /// Every set that may hold GPU buffers (subclasses add their own).
    virtual std::vector<ChunkedSet*> all_sets() const;

    // a frame
    /// The sets shown this frame, in z order.
    virtual void choose(const globe_camera::GlobeCamera& camera, double centre_range);
    /// The highest point of the shown sets above the ellipsoid (ground sets count as
    /// ground).
    double max_height() const;
    /// Keep the chunks of the shown sets that are in the view, not behind the Earth and in
    /// their set's measure range.
    void cull(const globe_tiles::SelectionContext& ctx);
    /// A lower bound of each chunk's distance from the eye.
    std::vector<double> chunk_distances(const ChunkedSet& set,
                                        const std::vector<std::size_t>& index, Vec3 eye,
                                        double camera_height) const;
    /// A lower bound of the distance to the nearest culled chunk above the ground; infinity
    /// for none.
    double nearest_distance(Vec3 eye, double camera_height) const;

    // draws
    /// Once a frame, before build_draws.
    void begin_draws(globe_device::RenderDevice& device);
    /// The shared vertex buffer of quad corners (float32 pairs).
    void ensure_corners(globe_device::RenderDevice& device, std::span<const float> corners);
    /// One draw per culled chunk, uploading the chunks that have no buffer yet.
    std::vector<globe_device::DrawCommand> chunk_draws(globe_device::RenderDevice& device,
                                                       ChunkedSet& set,
                                                       const std::vector<std::size_t>& index,
                                                       int pipeline, long long frame_no);
    /// The fields every row of the kinds shares (view rotation, depth pull, near plane, the
    /// Earth's centre in view space, the eye's high and low parts).
    globe_device::Row common_row(const globe_camera::GlobeCamera& camera, Vec3 eye,
                                 double near_plane) const;
    /// Put each chunk's draw into every depth slice its bounding sphere touches, with the
    /// slice's projection (16..31) and cut (42, 43).
    void add_to_slices(std::vector<globe_device::DepthSlice>& slices, const ChunkedSet& set,
                       const std::vector<std::size_t>& index,
                       const globe_camera::GlobeCamera& camera, Vec3 eye,
                       const std::vector<globe_device::DrawCommand>& draws,
                       const std::vector<globe_device::Row>& block) const;
    /// The same for draws whose view depths are given: nearest (already pulled towards the
    /// eye) and farthest. fitted: each slice's draws pulled by fitted_pull, not the row's.
    static void add_ranged(std::vector<globe_device::DepthSlice>& slices,
                           const std::vector<globe_device::DrawCommand>& draws,
                           const std::vector<globe_device::Row>& block,
                           std::span<const double> nearest, std::span<const double> farthest,
                           bool fitted = false);

    // memory
    virtual void release_retired(globe_device::RenderDevice& device);
    virtual void gpu_lost();
};

} // namespace mapglobe::globe_chunks
