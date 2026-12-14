#include <mapglobe/core/globe_grids3d.hpp>

#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/py.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

namespace mapglobe::globe_grids3d {

namespace gd = globe_device;
namespace gm = globe_math;

void check(const Volume& volume) {
    const auto& f = volume.frame;
    if (volume.cols < 1 || volume.rows < 1 || volume.layers() < 2) {
        throw std::invalid_argument("a volume needs at least one column and row, and two layers");
    }
    if (volume.cols > MAX_CELLS_ALONG || volume.rows > MAX_CELLS_ALONG ||
        volume.layers() > MAX_CELLS_ALONG) {
        throw std::invalid_argument("a volume has at most " + std::to_string(MAX_CELLS_ALONG) +
                                    " cells along each axis");
    }
    const std::int64_t cells = static_cast<std::int64_t>(volume.cols) * volume.rows *
                               static_cast<std::int64_t>(volume.layers());
    if (cells > MAX_CELLS) {
        throw std::invalid_argument("a volume has at most " + std::to_string(MAX_CELLS) + " cells");
    }
    if (static_cast<std::int64_t>(volume.levels.size()) != cells) {
        throw std::invalid_argument("a volume needs layers x rows x cols levels");
    }
    if (!std::isfinite(f.lon0) || !std::isfinite(f.lat0) || !std::isfinite(f.dlon) ||
        !std::isfinite(f.dlat) || f.dlon == 0.0 || f.dlat == 0.0) {
        throw std::invalid_argument("a volume's frame needs finite positions and spacings not 0");
    }
    for (std::size_t k = 0; k < volume.heights.size(); ++k) {
        if (!std::isfinite(volume.heights[k]) ||
            (k > 0 && !(volume.heights[k] > volume.heights[k - 1]))) {
            throw std::invalid_argument("a volume's heights must be finite and increasing");
        }
    }
    if (volume.colours.empty() || static_cast<int>(volume.colours.size()) > MAX_COLOURS) {
        throw std::invalid_argument("a volume needs 1 to " + std::to_string(MAX_COLOURS) +
                                    " colours");
    }
    if (!(volume.opacity_distance > 0.0) || !std::isfinite(volume.opacity_distance)) {
        throw std::invalid_argument("a volume's opacity distance must be more than 0");
    }
}

std::uint16_t level_bits(float level) {
    const double clamped = std::clamp(static_cast<double>(level), -1.0, 1.0);
    return static_cast<std::uint16_t>(std::lround((clamped + 1.0) * 0.5 * 65535.0));
}

std::vector<std::uint8_t> texels(const Volume& volume) {
    std::vector<std::uint8_t> out(volume.levels.size() * 4);
    for (std::size_t i = 0; i < volume.levels.size(); ++i) {
        const float level = volume.levels[i];
        std::uint8_t* t = out.data() + i * 4;
        if (std::isnan(level)) {
            t[0] = t[1] = t[2] = 0;
        } else {
            const std::uint16_t bits = level_bits(level);
            t[0] = static_cast<std::uint8_t>(bits >> 8);
            t[1] = static_cast<std::uint8_t>(bits & 0xFF);
            t[2] = 255;
        }
        t[3] = 255;
    }
    return out;
}

std::pair<double, double> vertical_edges(const Volume& volume) {
    const std::vector<double>& h = volume.heights;
    const std::size_t n = h.size();
    return {h[0] - 0.5 * (h[1] - h[0]), h[n - 1] + 0.5 * (h[n - 1] - h[n - 2])};
}

double layer_at(const Volume& volume, double height) {
    const std::vector<double>& h = volume.heights;
    // The layers' pair round the height (the first or last pair beyond them)
    const auto above = std::upper_bound(h.begin(), h.end(), height);
    const std::size_t k = std::clamp<std::size_t>(
        static_cast<std::size_t>(std::max<std::ptrdiff_t>(above - h.begin(), 1)) - 1, 0,
        h.size() - 2);
    return static_cast<double>(k) + (height - h[k]) / (h[k + 1] - h[k]);
}

std::vector<std::uint8_t> table(const Volume& volume) {
    std::vector<std::uint8_t> out(static_cast<std::size_t>(TABLE_WIDTH) * TABLE_ROWS * 4, 0);
    auto put_colour = [&](std::size_t at, const gd::Rgba& c) {
        for (int k = 0; k < 4; ++k) {
            out[at * 4 + static_cast<std::size_t>(k)] = static_cast<std::uint8_t>(
                std::lround(std::clamp(c[static_cast<std::size_t>(k)], 0.0, 1.0) * 255.0));
        }
    };
    for (std::size_t i = 0; i < volume.colours.size(); ++i) {
        put_colour(i, volume.colours[i]);
    }
    put_colour(volume.colours.size(), volume.below);
    const auto [bottom, top] = vertical_edges(volume);
    for (int i = 0; i < TABLE_WIDTH; ++i) {
        const double height = bottom + (top - bottom) * i / (TABLE_WIDTH - 1);
        const auto bits =
            std::bit_cast<std::uint32_t>(static_cast<float>(layer_at(volume, height)));
        const std::size_t at =
            (static_cast<std::size_t>(TABLE_WIDTH) + static_cast<std::size_t>(i)) * 4;
        for (int k = 0; k < 4; ++k) {
            out[at + static_cast<std::size_t>(k)] = static_cast<std::uint8_t>(bits >> (8 * k));
        }
    }
    return out;
}

Bounds bounds(const Volume& volume) {
    const auto& f = volume.frame;
    const auto [bottom, top] = vertical_edges(volume);
    const double lon_a = f.lon0 - 0.5 * f.dlon;
    const double lon_b = f.lon0 + (volume.cols - 0.5) * f.dlon;
    const double lat_a = std::clamp(f.lat0 - 0.5 * f.dlat, -90.0, 90.0);
    const double lat_b = std::clamp(f.lat0 + (volume.rows - 0.5) * f.dlat, -90.0, 90.0);
    const double lon_c = 0.5 * (lon_a + lon_b);
    const double lat_c = 0.5 * (lat_a + lat_b);
    const gm::Enu enu = gm::enu_axes(lon_c, lat_c);
    Bounds box;
    box.axes = Mat3::rows(enu.east, enu.north, enu.up);
    const Vec3 origin = gm::geodetic_point(lon_c, lat_c, 0.5 * (bottom + top));
    constexpr double INF = std::numeric_limits<double>::infinity();
    Vec3 lo = {INF, INF, INF};
    Vec3 hi = {-INF, -INF, -INF};
    // The boundary's points, inside too (a wide volume's top bulges at its middle)
    constexpr int STEPS = 16;
    for (int i = 0; i <= STEPS; ++i) {
        for (int j = 0; j <= STEPS; ++j) {
            const double lon = lon_a + (lon_b - lon_a) * i / STEPS;
            const double lat = lat_a + (lat_b - lat_a) * j / STEPS;
            for (double height : {bottom, top}) {
                const Vec3 q = box.axes * (gm::geodetic_point(lon, lat, height) - origin);
                for (int k = 0; k < 3; ++k) {
                    lo[k] = std::min(lo[k], q[k]);
                    hi[k] = std::max(hi[k], q[k]);
                }
            }
        }
    }
    const Vec3 middle = 0.5 * (lo + hi);
    box.centre = origin + transpose(box.axes) * middle;
    for (int k = 0; k < 3; ++k) {
        // A little more, for the curved edges between the points
        box.half[k] = 0.5 * (hi[k] - lo[k]) * 1.01 + 1.0;
    }
    double thinnest = INF;
    for (std::size_t k = 1; k < volume.heights.size(); ++k) {
        thinnest = std::min(thinnest, volume.heights[k] - volume.heights[k - 1]);
    }
    box.cell = {
        std::max(std::abs(py::radians(f.dlon)) * gm::WGS84_A * std::cos(py::radians(lat_c)), 1.0),
        std::abs(py::radians(f.dlat)) * gm::WGS84_A, thinnest};
    return box;
}

std::vector<Vec3> corners(const Bounds& box) {
    std::vector<Vec3> out;
    const Mat3 back = transpose(box.axes);
    for (int k = 0; k < 8; ++k) {
        const Vec3 local = {(k & 1) ? box.half.x : -box.half.x, (k & 2) ? box.half.y : -box.half.y,
                            (k & 4) ? box.half.z : -box.half.z};
        out.push_back(box.centre + back * local);
    }
    return out;
}

gd::Row volume_row(const Volume& volume, const Bounds& box, Vec3 eye, const gd::DepthSlice& slice,
                   const std::array<double, 4>& rect, const gd::DeviceCapabilities& caps,
                   bool depth) {
    gd::Row row{};
    auto put = [&](int at, double a, double b, double c, double d) {
        row[static_cast<std::size_t>(at)] = a;
        row[static_cast<std::size_t>(at + 1)] = b;
        row[static_cast<std::size_t>(at + 2)] = c;
        row[static_cast<std::size_t>(at + 3)] = d;
    };
    const auto& f = volume.frame;
    put(0, rect[0], rect[1], rect[2], rect[3]);
    const Vec3 from_centre = eye - box.centre;
    put(4, from_centre.x, from_centre.y, from_centre.z, 0.0);
    put(8, box.centre.x, box.centre.y, box.centre.z, 0.0);
    for (int k = 0; k < 3; ++k) {
        put(12 + 4 * k, box.axes.m[k][0], box.axes.m[k][1], box.axes.m[k][2], box.half[k]);
    }
    put(24, box.cell.x, box.cell.y, box.cell.z, volume.opacity_distance);
    put(28, py::radians(f.lon0), py::radians(f.lat0), py::radians(f.dlon), py::radians(f.dlat));
    put(32, volume.cols, volume.rows, volume.layers(), volume.smooth ? 1.0 : 0.0);
    const auto [bottom, top] = vertical_edges(volume);
    put(36, bottom, top, static_cast<double>(volume.colours.size()), TABLE_WIDTH);
    // A depth d the depth pass wrote is the view depth k1 / (d - k2): d = s z_ndc + o, with
    // z_ndc = -P22 + P23 / depth (OpenGL: s = o = 1/2; the others clip depth 0 to 1)
    const Mat4& p = slice.projection;
    const bool zero_to_one = caps.clip_correction.m[2][2] < 0.75;
    const double s = zero_to_one ? 1.0 : 0.5;
    const double o = zero_to_one ? 0.0 : 0.5;
    put(40, s * p.m[2][3], o - s * p.m[2][2], slice.cut_near, slice.cut_far);
    // Longer steps, fewer of them, on a device that draws on the CPU
    const int steps = caps.device_type == "software" ? MAX_STEPS_SOFTWARE : MAX_STEPS;
    put(44, depth ? 1.0 : 0.0, steps, py::radians(f.lon0 + 0.5 * (volume.cols - 1) * f.dlon), 0.0);
    return row;
}

gd::RenderPass camera_depth_pass(const gd::DepthSlice& slice, int target) {
    gd::RenderPass pass;
    pass.target = target;
    gd::DepthSlice out(slice.near_plane, slice.far_plane, slice.cut_near, slice.cut_far,
                       slice.projection, {0.0, 1.0}, false);
    std::set<std::pair<int, int>> tiles; // a surface tile's layers share its mesh
    for (std::size_t i = 0; i < slice.draws.size(); ++i) {
        gd::DrawCommand draw = slice.draws[i];
        switch (draw.pipeline) {
        case gd::PIPELINE_SURFACE:
            if (!tiles.insert({draw.vertex_buffer, draw.index_buffer}).second) {
                continue;
            }
            draw.pipeline = gd::PIPELINE_SURFACE_SHADOW;
            break;
        case gd::PIPELINE_MESH:
            draw.pipeline = gd::PIPELINE_MESH_SHADOW;
            break;
        case gd::PIPELINE_MODEL:
            draw.pipeline = gd::PIPELINE_MODEL_SHADOW;
            break;
        default:
            continue;
        }
        draw.texture = 0;
        out.draws.push_back(draw);
        const auto first =
            slice.draw_uniforms.begin() + static_cast<std::ptrdiff_t>(i * gd::DRAW_UNIFORM_FLOATS);
        out.draw_uniforms.insert(out.draw_uniforms.end(), first, first + gd::DRAW_UNIFORM_FLOATS);
    }
    pass.slices.push_back(std::move(out));
    return pass;
}

// ----------------------------------------------------------------- VolumeSet

void VolumeSet::set(const std::string& id, Volume volume) {
    check(volume);
    remove(id);
    Entry entry;
    entry.box = bounds(volume);
    entry.volume = std::move(volume);
    entries.emplace(id, std::move(entry));
}

void VolumeSet::remove(const std::string& id) {
    const auto it = entries.find(id);
    if (it == entries.end()) {
        return;
    }
    for (int handle : {it->second.texture, it->second.table}) {
        if (handle != 0) {
            retired.push_back(handle);
        }
    }
    entries.erase(it);
}

void VolumeSet::upload(gd::RenderDevice& device) {
    for (int handle : retired) {
        device.destroy_texture(handle);
    }
    retired.clear();
    if (!device.capabilities().textures_3d) {
        return;
    }
    for (auto& [id, entry] : entries) {
        const Volume& v = entry.volume;
        if (entry.texture == 0) {
            entry.texture = device.create_texture_3d(v.cols, v.rows, v.layers(), texels(v));
        }
        if (entry.table == 0) {
            entry.table = device.create_texture(TABLE_WIDTH, TABLE_ROWS, table(v), false);
        }
    }
}

bool VolumeSet::build_draws(const globe_camera::GlobeCamera& camera, Vec3 eye,
                            std::vector<gd::DepthSlice>& slices, std::span<const int> depth_targets,
                            const gd::DeviceCapabilities& caps) {
    bool added = false;
    const Mat3 rotation = camera.view_rotation();
    const double width = std::max(camera.view_width * camera.pixel_ratio, 1.0);
    const double height = std::max(camera.view_height * camera.pixel_ratio, 1.0);
    for (auto& [id, entry] : entries) {
        if (!entry.visible || entry.texture == 0 || entry.table == 0) {
            continue;
        }
        std::vector<Vec3> in_view;
        double nearest = std::numeric_limits<double>::infinity();
        double farthest = -nearest;
        for (const Vec3& corner : corners(entry.box)) {
            const Vec3 v = rotation * (corner - eye);
            in_view.push_back(v);
            nearest = std::min(nearest, -v.z);
            farthest = std::max(farthest, -v.z);
        }
        if (farthest <= 0.0) {
            continue; // behind the camera
        }
        for (std::size_t s = 0; s < slices.size(); ++s) {
            gd::DepthSlice& slice = slices[s];
            if (farthest < slice.cut_near || nearest >= slice.cut_far) {
                continue;
            }
            // The rectangle round the box's corners on the screen, two pixels more; all of it
            // when a corner is behind the eye
            std::array<double, 4> rect = {-1.0, -1.0, 1.0, 1.0};
            if (nearest > 1e-6) {
                rect = {1.0, 1.0, -1.0, -1.0};
                const Mat4& p = slice.projection;
                for (const Vec3& v : in_view) {
                    const double w = -v.z;
                    const double x = (p.m[0][0] * v.x + p.m[0][1] * v.y + p.m[0][2] * v.z) / w;
                    const double y = (p.m[1][0] * v.x + p.m[1][1] * v.y + p.m[1][2] * v.z) / w;
                    rect = {std::min(rect[0], x), std::min(rect[1], y), std::max(rect[2], x),
                            std::max(rect[3], y)};
                }
                rect = {
                    std::max(rect[0] - 4.0 / width, -1.0), std::max(rect[1] - 4.0 / height, -1.0),
                    std::min(rect[2] + 4.0 / width, 1.0), std::min(rect[3] + 4.0 / height, 1.0)};
                if (rect[0] >= rect[2] || rect[1] >= rect[3]) {
                    continue; // off the screen
                }
            }
            const int depth = s < depth_targets.size() ? depth_targets[s] : 0;
            gd::DrawCommand draw;
            draw.pipeline = gd::PIPELINE_VOLUME;
            draw.texture = entry.texture;
            draw.table_texture = entry.table;
            draw.depth_texture = depth;
            slice.add({draw},
                      {volume_row(entry.volume, entry.box, eye, slice, rect, caps, depth != 0)});
            added = true;
        }
    }
    return added;
}

void VolumeSet::gpu_lost() {
    retired.clear();
    for (auto& [id, entry] : entries) {
        entry.texture = 0;
        entry.table = 0;
    }
}

} // namespace mapglobe::globe_grids3d
