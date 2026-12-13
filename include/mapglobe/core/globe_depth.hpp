// GlobeDepth: the near plane, and the depth slices of a frame.
//
// One slice is kept to MAX_DEPTH_RATIO; beyond that the frame is drawn as two slices,
// far then near, split at the ground's own near plane when it can be. The projections
// overlap by SLICE_MARGIN, and each fragment shader keeps only its own slice's fragments
// (cut near <= view depth < cut far).

#pragma once

#include <mapglobe/core/vec.hpp>

#include <span>
#include <vector>

namespace mapglobe::globe_depth {

constexpr double MIN_NEAR = 0.1;           // metres
constexpr double NEAR_FRACTION = 0.5;      // the near plane at this fraction of the nearest
constexpr double MAX_DEPTH_RATIO = 5000.0; // far / near of a slice with the whole range
constexpr double SLICE_MARGIN = 1.01;      // the projections reach this factor past the split
constexpr double NO_CUT = 1e30;            // cut far of the farthest slice

constexpr int DEPTH_CLEAR = 0; // clear depth between the slices; each has the whole range
constexpr int DEPTH_RANGE = 1; // far slice in depth 0.5..1, near slice in 0..0.5; no clear

/// far / near of each of two slices: with DEPTH_RANGE a slice has half the depth range.
double split_ratio(int mode, double max_ratio);

/// The near plane: the ground's, or closer for an object (nearest_object: a lower bound
/// of its distance in metres, infinity for none).
double frame_near(double ground_near, double nearest_object);

struct SliceBounds {
    double near_plane = 0.0;
    double far_plane = 0.0;
    double cut_near = 0.0;
    double cut_far = 0.0;
};
/// Each slice's planes and cut, the far slice first.
std::vector<SliceBounds> plan_slices(double near_plane, double ground_near, double far_plane,
                                     double max_ratio, double slice_ratio);

struct DepthRange {
    std::vector<double> nearest;
    std::vector<double> farthest;
};
/// The nearest and farthest view depth of bounding spheres (centres ECEF). rotation: the
/// camera's view rotation (it looks down -z). distance_floor: a lower bound of the distance
/// to what each sphere holds (one value for all, or one per sphere).
DepthRange view_depths(std::span<const Vec3> centres, std::span<const double> radii, Vec3 eye,
                       const Mat3& rotation, std::span<const double> distance_floor,
                       double cos_half_diagonal);

/// A lower bound of the distance from the camera to anything between geodetic heights
/// low and high.
double height_gap(double camera_height, double low, double high);

} // namespace mapglobe::globe_depth
