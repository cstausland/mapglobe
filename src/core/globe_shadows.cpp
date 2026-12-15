#include <mapglobe/core/globe_shadows.hpp>

#include <mapglobe/core/globe_camera.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace mapglobe::globe_shadows {

double auto_distance(double above_ground) {
    return std::clamp(DISTANCE_PER_HEIGHT * above_ground, MIN_DISTANCE, MAX_DISTANCE);
}

double caster_reach(double relief, double sun_sine) {
    return std::min(std::max(relief, 0.0) / std::max(sun_sine, LOWEST_SUN), MAX_REACH);
}

Plan plan_cascades(const globe_camera::GlobeCamera& camera, Vec3 sun, double near_depth,
                   double distance, double reach) {
    Plan plan;
    plan.distance = distance;
    // The light's axes: z towards the sun, x from the Earth's axis across it (the sun is
    // never near the axis), y the third
    const Vec3 z = sun / norm(sun);
    Vec3 x = cross({0.0, 0.0, 1.0}, z);
    if (norm(x) < 1e-6) {
        x = cross({1.0, 0.0, 0.0}, z);
    }
    x = x / norm(x);
    const Vec3 y = cross(z, x);
    plan.light = Mat3::rows(x, y, z);
    if (!(near_depth > 0.0) || !(distance > near_depth)) {
        return plan;
    }
    // At least a factor of 8 in depth a cascade
    const double ratio = distance / near_depth;
    const int count =
        std::clamp(static_cast<int>(std::ceil(std::log(ratio) / std::log(8.0))), 1, CASCADES);
    std::vector<double> splits(static_cast<std::size_t>(count) + 1);
    for (int i = 0; i <= count; ++i) {
        const double f = static_cast<double>(i) / count;
        splits[static_cast<std::size_t>(i)] =
            SPLIT_BLEND * near_depth * std::pow(ratio, f) +
            (1.0 - SPLIT_BLEND) * (near_depth + (distance - near_depth) * f);
    }
    splits.back() = distance;

    const globe_camera::Axes axes = camera.axes();
    const Vec3 eye = camera.eye();
    const Vec3 eye_light = plan.light * eye;
    const double th = camera.tan_half_fov();
    const double k2 = th * th * (camera.aspect() * camera.aspect() + 1.0);
    for (int i = 0; i < count; ++i) {
        Cascade c;
        c.near_depth = splits[static_cast<std::size_t>(i)];
        c.far_depth = splits[static_cast<std::size_t>(i) + 1];
        const double n = c.near_depth;
        const double f = c.far_depth;
        // The smallest sphere round the stretch of the view, centred on its axis
        const double middle = std::min(0.5 * (n + f) * (1.0 + k2), f);
        const double radius = std::max(std::sqrt(k2 * f * f + (f - middle) * (f - middle)),
                                       std::sqrt(k2 * n * n + (n - middle) * (n - middle)));
        c.half_size = std::exp2(std::ceil(8.0 * std::log2(radius)) / 8.0);
        const double texel = c.texel();
        const Vec3 centre = plan.light * (axes.forward * middle);
        c.centre_x = std::round((eye_light.x + centre.x) / texel) * texel - eye_light.x;
        c.centre_y = std::round((eye_light.y + centre.y) / texel) * texel - eye_light.y;
        c.z_bottom = centre.z - c.half_size;
        c.z_top = centre.z + c.half_size + reach;
        const double range = c.z_top - c.z_bottom;
        c.projection = Mat4::identity();
        c.projection.m[0][0] = 1.0 / c.half_size;
        c.projection.m[0][3] = -c.centre_x / c.half_size;
        c.projection.m[1][1] = 1.0 / c.half_size;
        c.projection.m[1][3] = -c.centre_y / c.half_size;
        c.projection.m[2][2] = -2.0 / range;
        c.projection.m[2][3] = 2.0 * c.z_top / range - 1.0;
        c.viewport = {static_cast<double>((i % 2) * CASCADE_SIZE),
                      static_cast<double>((i / 2) * CASCADE_SIZE),
                      static_cast<double>(CASCADE_SIZE), static_cast<double>(CASCADE_SIZE)};
        plan.cascades.push_back(c);
    }
    return plan;
}

std::vector<float> uniforms(const Plan& plan, bool y_up) {
    std::vector<float> out(SHADOW_UNIFORM_FLOATS, 0.0f);
    auto set = [&](int i, double v) {
        out[static_cast<std::size_t>(i)] = static_cast<float>(v);
    };
    if (plan.cascades.empty()) {
        return out;
    }
    set(0, 1.0);
    set(1, y_up ? 1.0 : 0.0);
    set(2, static_cast<double>(plan.cascades.size()));
    set(3, 1.0 / MAP_SIZE);
    for (int r = 0; r < 3; ++r) {
        for (int k = 0; k < 3; ++k) {
            set(4 + 4 * r + k, plan.light.m[r][k]);
        }
    }
    set(7, plan.distance);
    set(11, plan.distance * (1.0 - FADE));
    for (std::size_t i = 0; i < plan.cascades.size(); ++i) {
        const Cascade& c = plan.cascades[i];
        const int at = static_cast<int>(i) * 4;
        set(16 + at, c.centre_x);
        set(17 + at, c.centre_y);
        set(18 + at, 1.0 / c.half_size);
        set(19 + at, c.far_depth);
        set(32 + at, c.z_top);
        set(33 + at, 1.0 / (c.z_top - c.z_bottom));
        set(34 + at, c.texel());
    }
    return out;
}

MapPoint map_point(const Plan& plan, Vec3 eye, Vec3 point, double view_depth) {
    MapPoint out;
    if (plan.cascades.empty() || view_depth >= plan.distance) {
        return out;
    }
    const Vec3 q = plan.light * (point - eye);
    const int count = static_cast<int>(plan.cascades.size());
    int first = 0;
    while (first < count - 1 &&
           view_depth > plan.cascades[static_cast<std::size_t>(first)].far_depth) {
        ++first;
    }
    // Three texels from the square's edge, so that the filter's taps stay inside it
    const double margin = 1.0 - 6.0 / CASCADE_SIZE;
    for (int k = first; k < count; ++k) {
        const Cascade& c = plan.cascades[static_cast<std::size_t>(k)];
        const double nx = (q.x - c.centre_x) / c.half_size;
        const double ny = (q.y - c.centre_y) / c.half_size;
        if (std::abs(nx) > margin || std::abs(ny) > margin) {
            continue;
        }
        out.cascade = k;
        out.x = 0.5 * (k % 2) + 0.5 * (0.5 + 0.5 * nx);
        out.y = 0.5 * (k / 2) + 0.5 * (0.5 + 0.5 * ny);
        out.depth = (c.z_top - q.z) / (c.z_top - c.z_bottom);
        return out;
    }
    return out;
}

namespace {

void put_matrix(globe_device::Row& row, int at, const Mat4& m) {
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            row[static_cast<std::size_t>(at + c * 4 + r)] = m.m[r][c]; // column-major
        }
    }
}

} // namespace

globe_device::RenderPass shadow_pass(const Plan& plan, int target, Vec3 eye,
                                     const std::vector<Caster>& casters,
                                     const Mat4& clip_correction) {
    namespace gd = globe_device;
    gd::RenderPass pass;
    pass.target = target;
    Mat4 light = Mat4::identity();
    for (int r = 0; r < 3; ++r) {
        for (int k = 0; k < 3; ++k) {
            light.m[r][k] = plan.light.m[r][k];
        }
    }
    // The meshes' rows share all but the projection: the light's rotation as their view,
    // the eye as their origin (mesh.vert), white
    gd::Row mesh_row{};
    put_matrix(mesh_row, 0, light);
    for (int k = 32; k < 36; ++k) {
        mesh_row[static_cast<std::size_t>(k)] = 1.0;
    }
    for (int k = 0; k < 3; ++k) {
        const float high = static_cast<float>(eye[k]);
        mesh_row[static_cast<std::size_t>(48 + k)] = high;
        mesh_row[static_cast<std::size_t>(52 + k)] = eye[k] - static_cast<double>(high);
    }
    std::vector<Vec3> in_light(casters.size());
    for (std::size_t i = 0; i < casters.size(); ++i) {
        in_light[i] = plan.light * (casters[i].centre - eye);
    }
    for (const Cascade& c : plan.cascades) {
        const Mat4 projection = clip_correction * c.projection;
        gd::DepthSlice slice(0.0, 0.0, 0.0, 0.0, projection, {0.0, 1.0}, false);
        slice.viewport = c.viewport;
        std::vector<gd::DrawCommand> draws;
        std::vector<gd::Row> rows;
        for (std::size_t i = 0; i < casters.size(); ++i) {
            const Vec3& q = in_light[i];
            const double r = casters[i].radius;
            if (std::abs(q.x - c.centre_x) > c.half_size + r ||
                std::abs(q.y - c.centre_y) > c.half_size + r || q.z - r > c.z_top ||
                q.z + r < c.z_bottom) {
                continue;
            }
            gd::Row row{};
            if (casters[i].draw.pipeline == gd::PIPELINE_SURFACE_SHADOW) {
                // The tile's matrix: from its centre, as surface.vert's mvp
                Mat4 from_origin = Mat4::identity();
                const Vec3 rel = casters[i].origin - eye;
                from_origin.m[0][3] = rel.x;
                from_origin.m[1][3] = rel.y;
                from_origin.m[2][3] = rel.z;
                put_matrix(row, 0, projection * light * from_origin);
            } else {
                row = mesh_row;
                if (const std::optional<Motion>& m = casters[i].motion) {
                    // Moved as a whole: the light's view turned by it, the eye taken back
                    Mat4 turned = Mat4::identity();
                    const Mat3 turn = plan.light * m->turn;
                    for (int a = 0; a < 3; ++a) {
                        for (int b = 0; b < 3; ++b) {
                            turned.m[a][b] = turn.m[a][b];
                        }
                    }
                    put_matrix(row, 0, turned);
                    const Vec3 back = m->back(eye);
                    for (int k = 0; k < 3; ++k) {
                        const float high = static_cast<float>(back[k]);
                        row[static_cast<std::size_t>(48 + k)] = high;
                        row[static_cast<std::size_t>(52 + k)] = back[k] - static_cast<double>(high);
                    }
                }
                if (const std::optional<std::array<double, 3>>& cut = casters[i].cut) {
                    for (int k = 0; k < 3; ++k) {
                        row[static_cast<std::size_t>(60 + k)] = (*cut)[static_cast<std::size_t>(k)];
                    }
                }
                put_matrix(row, 16, projection);
            }
            draws.push_back(casters[i].draw);
            rows.push_back(row);
        }
        slice.add(draws, rows);
        slice.finish();
        pass.slices.push_back(std::move(slice));
    }
    return pass;
}

std::uint64_t signature(const globe_device::RenderPass& pass) {
    std::uint64_t h = 14695981039346656037ull;
    const auto mix = [&](std::uint64_t value) {
        h = (h ^ value) * 1099511628211ull;
    };
    mix(static_cast<std::uint64_t>(pass.target));
    for (const globe_device::DepthSlice& slice : pass.slices) {
        for (double v : slice.viewport) {
            mix(static_cast<std::uint64_t>(v));
        }
        for (const globe_device::DrawCommand& d : slice.draws) {
            mix(static_cast<std::uint64_t>(d.pipeline));
            mix(static_cast<std::uint64_t>(d.vertex_buffer));
            mix(static_cast<std::uint64_t>(d.index_buffer));
            mix(static_cast<std::uint64_t>(d.index_count));
            mix(static_cast<std::uint64_t>(d.instance_buffer)); // models: the copies drawn
            mix(static_cast<std::uint64_t>(d.instance_count));
        }
        for (float v : slice.draw_uniforms) {
            std::uint32_t bits = 0;
            std::memcpy(&bits, &v, sizeof bits);
            mix(bits);
        }
    }
    return h;
}

} // namespace mapglobe::globe_shadows
