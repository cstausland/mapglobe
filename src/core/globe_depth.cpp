#include <mapglobe/core/globe_depth.hpp>

#include <algorithm>
#include <cmath>

namespace mapglobe::globe_depth {

double split_ratio(int mode, double max_ratio) {
    return mode == DEPTH_RANGE ? max_ratio * 0.5 : max_ratio;
}

double frame_near(double ground_near, double nearest_object) {
    return std::max(std::min(ground_near, NEAR_FRACTION * nearest_object), MIN_NEAR);
}

double slice_ratio(int mode, double max_ratio, int count) {
    return mode == DEPTH_RANGE ? max_ratio / std::max(count, 1) : max_ratio;
}

int slice_count(double near_plane, double far_plane, double max_ratio, int mode) {
    const double ratio = far_plane / near_plane;
    if (ratio <= max_ratio) {
        return 1;
    }
    int count = 2;
    while (count < MAX_SLICES && std::pow(slice_ratio(mode, max_ratio, count), count) < ratio) {
        count += 1;
    }
    return count;
}

std::vector<SliceBounds> plan_slices(double near_plane, double ground_near, double far_plane,
                                     double max_ratio, int mode) {
    const int count = slice_count(near_plane, far_plane, max_ratio, mode);
    if (count == 1) {
        return {{near_plane, far_plane, 0.0, NO_CUT}};
    }
    if (count == 2) {
        // At the ground's own near plane, where both slices keep within their ratio
        const double each = slice_ratio(mode, max_ratio, 2);
        const double split = std::min(std::max(ground_near, far_plane / each), near_plane * each);
        return {{split / SLICE_MARGIN, far_plane, split, NO_CUT},
                {near_plane, split * SLICE_MARGIN, 0.0, split}};
    }
    // Evenly in the logarithm of the distance
    std::vector<SliceBounds> slices;
    const double step = std::log(far_plane / near_plane) / count;
    double cut_far = NO_CUT;
    for (int k = count - 1; k >= 0; --k) {
        const double cut_near = k == 0 ? 0.0 : near_plane * std::exp(step * k);
        const double plane_near = k == 0 ? near_plane : cut_near / SLICE_MARGIN;
        const double plane_far = k == count - 1 ? far_plane : cut_far * SLICE_MARGIN;
        slices.push_back({plane_near, plane_far, cut_near, cut_far});
        cut_far = cut_near;
    }
    return slices;
}

std::array<double, 2> slice_depth_range(int mode, int k, int count) {
    if (mode != DEPTH_RANGE || count <= 1) {
        return {0.0, 1.0};
    }
    const double n = count;
    return {(n - 1.0 - k) / n, (n - k) / n};
}

std::array<double, 2> view_depth_constants(const Mat4& projection, const Mat4& clip_correction) {
    // d = s z_ndc + o, with z_ndc = -P22 + P23 / depth (OpenGL: s = o = 1/2; the others clip
    // depth 0 to 1)
    const bool zero_to_one = clip_correction.m[2][2] < 0.75;
    const double s = zero_to_one ? 1.0 : 0.5;
    const double o = zero_to_one ? 0.0 : 0.5;
    return {s * projection.m[2][3], o - s * projection.m[2][2]};
}

DepthRange view_depths(std::span<const Vec3> centres, std::span<const double> radii, Vec3 eye,
                       const Mat3& rotation, std::span<const double> distance_floor,
                       double cos_half_diagonal) {
    DepthRange out;
    out.nearest.resize(centres.size());
    out.farthest.resize(centres.size());
    const Vec3 back = rotation.row(2);
    for (std::size_t i = 0; i < centres.size(); ++i) {
        const double depth = -dot(centres[i] - eye, back);
        const double floor = distance_floor.size() == 1 ? distance_floor[0] : distance_floor[i];
        out.nearest[i] = std::max(depth - radii[i], floor * cos_half_diagonal);
        out.farthest[i] = depth + radii[i];
    }
    return out;
}

double height_gap(double camera_height, double low, double high) {
    if (camera_height > high) {
        return camera_height - high;
    }
    if (camera_height < low) {
        return low - camera_height;
    }
    return 0.0;
}

} // namespace mapglobe::globe_depth
