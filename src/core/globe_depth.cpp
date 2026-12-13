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

std::vector<SliceBounds> plan_slices(double near_plane, double ground_near, double far_plane,
                                     double max_ratio, double slice_ratio) {
    if (far_plane <= near_plane * max_ratio) {
        return {{near_plane, far_plane, 0.0, NO_CUT}};
    }
    double split = 0.0;
    if (far_plane <= near_plane * slice_ratio * slice_ratio) {
        split = std::min(std::max(ground_near, far_plane / slice_ratio), near_plane * slice_ratio);
    } else {
        split = std::sqrt(near_plane * far_plane);
    }
    return {{split / SLICE_MARGIN, far_plane, split, NO_CUT},
            {near_plane, split * SLICE_MARGIN, 0.0, split}};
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
