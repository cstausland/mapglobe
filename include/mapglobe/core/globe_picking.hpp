// GlobePicking: which object is under the cursor.
//
// Objects are picked on the CPU, in screen space, from what the last frame drew (the sets
// each kind culled), in the 2D map's order of priority:
// 1. points and labels: their image's rectangle on the screen;
// 2. lines: the pixel distance to the projected segments, within half the line's width
//    and a tolerance;
// 3. meshes (walls, free meshes): the pixel's ray against their triangles, nearest first,
//    unless the ground is nearer; and images (globe_images), the same way at an altitude,
//    and on the ground where the ground under the cursor is in one (the last drawn first).
//    An image is picked before a mesh only where it is nearer by more than HIDDEN_MARGIN
//    (a fill on the ground is drawn over an image there). Models (globe_models) are picked
//    as meshes are, by their triangles. A 3D grid (globe_grids3d) is picked where the ray
//    gathers half its opacity, if that is nearer than these.
// Within points and lines the nearest to the eye wins. Only the parts of objects can be
// picked (not coastlines or the graticule), and nothing behind the Earth.
//
// On terrain the ground is the terrain the last frame drew: what it hides cannot
// be picked, lines on the ground are picked as they are draped on it, and a fill on the
// ground is hit where the ground under the cursor is in it.

#pragma once

#include <mapglobe/core/globe_camera.hpp>
#include <mapglobe/core/globe_grids3d.hpp>
#include <mapglobe/core/globe_images.hpp>
#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_meshes.hpp>
#include <mapglobe/core/globe_models.hpp>
#include <mapglobe/core/globe_objects.hpp>
#include <mapglobe/core/globe_points.hpp>
#include <mapglobe/core/globe_tiles.hpp>
#include <mapglobe/core/vec.hpp>

#include <optional>
#include <span>
#include <string>
#include <vector>

namespace mapglobe::globe_picking {

constexpr double TOLERANCE = 3.0; // logical pixels around points and lines
// On terrain: a point is hidden where the terrain meets the ray to it this much (of the
// distance, and at least a metre) short of it (the depth pull, and float32's triangles)
constexpr double HIDDEN_MARGIN = 2e-3;

/// index: the point's number in its set for points (-1 otherwise); point: the ECEF point
/// hit.
struct PickResult {
    std::string object_id;
    long long index = -1;
    globe_objects::PartKind kind = globe_objects::PartKind::points;
    Vec3 point;
};

struct Projected {
    std::vector<double> x; // logical pixels
    std::vector<double> y;
    std::vector<double> depth; // view depth
    std::vector<bool> in_front;
};
/// ECEF points -> screen x, y, view depth, and in front of the eye.
Projected project(const globe_camera::GlobeCamera& camera, std::span<const Vec3> points);

/// Which points the Earth hides from the eye.
std::vector<bool> behind_the_earth(const globe_camera::GlobeCamera& camera,
                                   std::span<const Vec3> points);
/// The terrain drawn hides the point from the eye (false without terrain: null).
bool hidden_by_terrain(const globe_tiles::SurfaceTiles* terrain, Vec3 eye, Vec3 point);

std::optional<PickResult> pick_points(const globe_camera::GlobeCamera& camera,
                                      std::span<const globe_chunks::Culled> point_sets, double x,
                                      double y, const globe_tiles::SurfaceTiles* terrain = nullptr);
/// terrain: the sets on the ground are picked from their drapes (ground_sets: those shown),
/// not from their chunks.
std::optional<PickResult> pick_lines(const globe_camera::GlobeCamera& camera,
                                     std::span<const globe_chunks::Culled> line_sets, double x,
                                     double y, const globe_tiles::SurfaceTiles* terrain = nullptr,
                                     std::span<globe_chunks::ChunkedSet* const> ground_sets = {});
/// Distances along a ray to triangles (corners a, b, c); infinity where it misses.
/// Moller-Trumbore, both sides.
std::vector<double> ray_triangles(Vec3 origin, Vec3 direction, std::span<const Vec3> a,
                                  std::span<const Vec3> b, std::span<const Vec3> c);
std::optional<PickResult> pick_meshes(const globe_camera::GlobeCamera& camera,
                                      std::span<const globe_chunks::Culled> parts, double x,
                                      double y, const globe_tiles::SurfaceTiles* terrain = nullptr);
/// The image or grid under the pixel: at an altitude where the ray meets its mesh first (the
/// culled parts) where it shows something (a grid: a cell with a level), unless the ground
/// is nearer; on the ground (the shown parts) where it shows something at the ground under
/// the pixel, the last drawn (highest z) first. A grid's index is its cell's.
std::optional<PickResult> pick_images(const globe_camera::GlobeCamera& camera,
                                      const globe_images::ImageSets& images, double x, double y,
                                      const globe_tiles::SurfaceTiles* terrain = nullptr);
/// The model copy under the pixel (globe_models): the ray against each culled copy's
/// bounding sphere, then its primitives' boxes and triangles (both sides), as the last frame
/// sized it; the nearest, unless the ground is nearer. Its index is the glTF node hit.
std::optional<PickResult> pick_models(const globe_camera::GlobeCamera& camera,
                                      const globe_models::ModelSets& models, double x, double y,
                                      const globe_tiles::SurfaceTiles* terrain = nullptr);
/// The 3D grid under the pixel (globe_grids3d): the nearest shown one where the pixel's ray
/// gathers half its opacity before the ground (ray_hit). Its index is that cell's in its
/// levels, (layer x rows + row) x cols + col; its point where the ray is then.
std::optional<PickResult> pick_volumes(const globe_camera::GlobeCamera& camera,
                                       const globe_grids3d::VolumeSet& volumes, double x, double y,
                                       const globe_tiles::SurfaceTiles* terrain = nullptr);
/// The object under the logical pixel (x, y), from the sets the last frame culled. terrain:
/// the surface, when it has terrain (null: the ellipsoid is the ground). images, models,
/// volumes: none when null (a model is picked as a mesh is: the nearer of the two; a 3D grid
/// where it is nearer than a mesh, a model or an image).
std::optional<PickResult> pick(const globe_camera::GlobeCamera& camera,
                               const globe_points::PointSets& points,
                               const globe_lines::LineSets& lines,
                               const globe_meshes::MeshSets& meshes, double x, double y,
                               const globe_tiles::SurfaceTiles* terrain = nullptr,
                               const globe_images::ImageSets* images = nullptr,
                               const globe_models::ModelSets* models = nullptr,
                               const globe_grids3d::VolumeSet* volumes = nullptr);

} // namespace mapglobe::globe_picking
