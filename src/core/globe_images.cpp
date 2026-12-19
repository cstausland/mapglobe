#include <mapglobe/core/globe_images.hpp>

#include <mapglobe/core/globe_depth.hpp>
#include <mapglobe/core/globe_math.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace mapglobe::globe_images {

namespace gc = globe_chunks;
namespace gd = globe_device;
namespace gdepth = globe_depth;
namespace gm = globe_math;

namespace {

bool finite(std::initializer_list<double> values) {
    return std::all_of(values.begin(), values.end(), [](double v) { return std::isfinite(v); });
}

/// The longitude and latitude of a homogeneous point.
std::array<double, 2> divided(const std::array<double, 3>& h) {
    return {h[0] / h[2], h[1] / h[2]};
}

/// The place, its to_image scaled so that w is above 0 at a point inside the image.
ImagePlace placed(const Homography& to_lonlat, const std::array<double, 4>& bounds) {
    ImagePlace place;
    place.to_lonlat = to_lonlat;
    place.to_image = inverse(to_lonlat);
    const std::array<double, 2> middle = divided(apply(to_lonlat, 0.5, 0.5));
    if (apply(place.to_image, middle[0], middle[1])[2] < 0.0) {
        for (double& v : place.to_image) {
            v = -v;
        }
    }
    place.bounds = bounds;
    return place;
}

} // namespace

Homography square_to_quad(const Corners& c) {
    const double x0 = c[0][0];
    const double y0 = c[0][1];
    const double x1 = c[1][0];
    const double y1 = c[1][1];
    const double x2 = c[2][0];
    const double y2 = c[2][1];
    const double x3 = c[3][0];
    const double y3 = c[3][1];
    // Heckbert's: a parallelogram gives g = h = 0
    const double sx = x0 - x1 + x2 - x3;
    const double sy = y0 - y1 + y2 - y3;
    const double dx1 = x1 - x2;
    const double dx2 = x3 - x2;
    const double dy1 = y1 - y2;
    const double dy2 = y3 - y2;
    const double den = dx1 * dy2 - dx2 * dy1;
    const double g = (sx * dy2 - dx2 * sy) / den;
    const double h = (dx1 * sy - sx * dy1) / den;
    return {
        x1 - x0 + g * x1, x3 - x0 + h * x3, x0, y1 - y0 + g * y1, y3 - y0 + h * y3, y0, g, h, 1.0};
}

Homography inverse(const Homography& m) {
    const double a = m[0], b = m[1], c = m[2];
    const double d = m[3], e = m[4], f = m[5];
    const double g = m[6], h = m[7], i = m[8];
    const double A = e * i - f * h;
    const double B = f * g - d * i;
    const double C = d * h - e * g;
    const double det = a * A + b * B + c * C;
    const double k = 1.0 / det;
    return {A * k, (c * h - b * i) * k, (b * f - c * e) * k,
            B * k, (a * i - c * g) * k, (c * d - a * f) * k,
            C * k, (b * g - a * h) * k, (a * e - b * d) * k};
}

Homography multiply(const Homography& a, const Homography& b) {
    Homography out{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            double sum = 0.0;
            for (int k = 0; k < 3; ++k) {
                sum +=
                    a[static_cast<std::size_t>(r * 3 + k)] * b[static_cast<std::size_t>(k * 3 + c)];
            }
            out[static_cast<std::size_t>(r * 3 + c)] = sum;
        }
    }
    return out;
}

std::array<double, 3> apply(const Homography& h, double x, double y) {
    return {h[0] * x + h[1] * y + h[2], h[3] * x + h[4] * y + h[5], h[6] * x + h[7] * y + h[8]};
}

std::array<double, 2> ImagePlace::lonlat(double s, double t) const {
    return divided(apply(to_lonlat, s, t));
}

std::optional<std::array<double, 2>> ImagePlace::image_point(double lon, double lat) const {
    if (!std::isfinite(lon) || lat < bounds[1] || lat > bounds[3]) {
        return std::nullopt;
    }
    const double wrapped = gm::wrap_lon(lon);
    for (const double at : {wrapped, wrapped + 360.0}) {
        if (at < bounds[0] || at > bounds[2]) {
            continue;
        }
        const std::array<double, 3> h = apply(to_image, at, lat);
        if (!(h[2] > 0.0)) {
            continue;
        }
        const double s = h[0] / h[2];
        const double t = h[1] / h[2];
        if (s >= 0.0 && s <= 1.0 && t >= 0.0 && t <= 1.0) {
            return std::array<double, 2>{s, t};
        }
    }
    return std::nullopt;
}

std::vector<std::array<double, 2>> ImagePlace::outline(double step) const {
    const double corners[5][2] = {{0.0, 0.0}, {1.0, 0.0}, {1.0, 1.0}, {0.0, 1.0}, {0.0, 0.0}};
    std::vector<std::array<double, 2>> out;
    for (int k = 0; k < 4; ++k) {
        const std::array<double, 2> a = lonlat(corners[k][0], corners[k][1]);
        const std::array<double, 2> b = lonlat(corners[k + 1][0], corners[k + 1][1]);
        const double span = std::max(std::abs(b[0] - a[0]), std::abs(b[1] - a[1]));
        const int pieces = std::clamp(static_cast<int>(std::ceil(span / step)), 1, 3600);
        for (int i = 0; i < pieces; ++i) {
            const double f = static_cast<double>(i) / pieces;
            out.push_back(lonlat(corners[k][0] + f * (corners[k + 1][0] - corners[k][0]),
                                 corners[k][1] + f * (corners[k + 1][1] - corners[k][1])));
        }
    }
    out.push_back(out.front());
    return out;
}

ImagePlace box_place(const std::array<double, 4>& box) {
    const auto [west, south, east, north] = box;
    if (!finite({west, south, east, north}) || south < -90.0 || north > 90.0 || !(south < north)) {
        throw std::invalid_argument("an image's box must be west, south, east and north, its "
                                    "south below its north, both -90 to 90");
    }
    const double w = gm::wrap_lon(west);
    double e = east + (w - west);
    while (e <= w) {
        e += 360.0;
    }
    if (e - w > 360.0) {
        throw std::invalid_argument("an image's box must not go more than a turn round");
    }
    const Homography to_lonlat = {e - w, 0.0, w, 0.0, south - north, north, 0.0, 0.0, 1.0};
    return placed(to_lonlat, {w, south, e, north});
}

ImagePlace corners_place(const Corners& given) {
    Corners c = given;
    for (const auto& p : c) {
        if (!finite({p[0], p[1]}) || p[1] < -90.0 || p[1] > 90.0) {
            throw std::invalid_argument("an image's corners must be longitudes and latitudes, "
                                        "the latitudes -90 to 90");
        }
    }
    c[0][0] = gm::wrap_lon(c[0][0]);
    for (std::size_t k = 1; k < 4; ++k) {
        c[k][0] = c[0][0] + gm::wrap_180(c[k][0] - c[0][0]);
    }
    double west = c[0][0];
    double east = c[0][0];
    double south = c[0][1];
    double north = c[0][1];
    for (const auto& p : c) {
        west = std::min(west, p[0]);
        east = std::max(east, p[0]);
        south = std::min(south, p[1]);
        north = std::max(north, p[1]);
    }
    // Convex, either way round: each turn along the sides the same way, none straight
    const double scale = std::max(east - west, north - south);
    int left = 0;
    int right = 0;
    for (std::size_t k = 0; k < 4; ++k) {
        const auto& a = c[k];
        const auto& b = c[(k + 1) % 4];
        const auto& d = c[(k + 2) % 4];
        const double turn = (b[0] - a[0]) * (d[1] - b[1]) - (b[1] - a[1]) * (d[0] - b[0]);
        if (turn > 1e-12 * scale * scale) {
            ++left;
        } else if (turn < -1e-12 * scale * scale) {
            ++right;
        }
    }
    if (!(scale > 0.0) || (left != 4 && right != 4)) {
        throw std::invalid_argument("an image's corners must make a convex quadrilateral: top "
                                    "left, top right, bottom right, bottom left");
    }
    if (west < -180.0) {
        for (auto& p : c) {
            p[0] += 360.0;
        }
        west += 360.0;
        east += 360.0;
    }
    return placed(square_to_quad(c), {west, south, east, north});
}

int grid_cells(const ImagePlace& place) {
    const double span =
        std::max(place.bounds[2] - place.bounds[0], place.bounds[3] - place.bounds[1]);
    return std::clamp(static_cast<int>(std::ceil(span / CELL_DEGREES)), MIN_CELLS, MAX_CELLS);
}

std::array<std::vector<double>, 2> grid_lonlat(const ImagePlace& place, int cells) {
    std::array<std::vector<double>, 2> out;
    for (int j = 0; j <= cells; ++j) {
        for (int i = 0; i <= cells; ++i) {
            const std::array<double, 2> p =
                place.lonlat(static_cast<double>(i) / cells, static_cast<double>(j) / cells);
            out[0].push_back(gm::wrap_lon(p[0]));
            out[1].push_back(std::clamp(p[1], -90.0, 90.0));
        }
    }
    return out;
}

Pixels fit_pixels(int width, int height, std::span<const std::uint8_t> rgba, int max_size) {
    if (std::max(width, height) <= max_size || max_size <= 0) {
        return {width, height, std::vector<std::uint8_t>(rgba.begin(), rgba.end())};
    }
    const double scale = static_cast<double>(max_size) / std::max(width, height);
    Pixels out;
    out.width = std::clamp(static_cast<int>(std::lround(width * scale)), 1, max_size);
    out.height = std::clamp(static_cast<int>(std::lround(height * scale)), 1, max_size);
    out.rgba.resize(static_cast<std::size_t>(out.width) * out.height * 4);
    // The average of the pixels each covers, weighted by their alpha (so that clear pixels
    // lend no colour)
    for (int y = 0; y < out.height; ++y) {
        const int y0 = static_cast<int>(static_cast<long long>(y) * height / out.height);
        const int y1 =
            std::max(y0 + 1, static_cast<int>(static_cast<long long>(y + 1) * height / out.height));
        for (int x = 0; x < out.width; ++x) {
            const int x0 = static_cast<int>(static_cast<long long>(x) * width / out.width);
            const int x1 = std::max(
                x0 + 1, static_cast<int>(static_cast<long long>(x + 1) * width / out.width));
            double sum[4] = {0.0, 0.0, 0.0, 0.0};
            for (int sy = y0; sy < y1; ++sy) {
                for (int sx = x0; sx < x1; ++sx) {
                    const std::size_t i = (static_cast<std::size_t>(sy) * width + sx) * 4;
                    const double a = rgba[i + 3];
                    sum[0] += rgba[i] * a;
                    sum[1] += rgba[i + 1] * a;
                    sum[2] += rgba[i + 2] * a;
                    sum[3] += a;
                }
            }
            const std::size_t o = (static_cast<std::size_t>(y) * out.width + x) * 4;
            const double count = static_cast<double>((y1 - y0) * (x1 - x0));
            for (int k = 0; k < 3; ++k) {
                out.rgba[o + k] =
                    sum[3] > 0.0 ? static_cast<std::uint8_t>(std::lround(sum[k] / sum[3])) : 0;
            }
            out.rgba[o + 3] = static_cast<std::uint8_t>(std::lround(sum[3] / count));
        }
    }
    return out;
}

// ----------------------------------------------------------------- parts

void SurfacePart::make_mesh(int width, int height, std::span<const double> lons,
                            std::span<const double> lats, std::span<const double> heights,
                            std::span<const double> s, std::span<const double> t,
                            std::span<const std::uint8_t> quads, bool ground_) {
    ground = ground_;
    const std::size_t n = static_cast<std::size_t>(width) * height;
    grid.assign(n, Vec3{});
    std::vector<Vec3> finite;
    low = std::numeric_limits<double>::infinity();
    high = -low;
    for (std::size_t k = 0; k < n; ++k) {
        if (!std::isfinite(lons[k]) || !std::isfinite(lats[k])) {
            continue;
        }
        grid[k] = gm::geodetic_to_ecef_scalar(lons[k], lats[k], heights[k]);
        finite.push_back(grid[k]);
        low = std::min(low, heights[k]);
        high = std::max(high, heights[k]);
    }
    if (finite.empty()) {
        low = high = 0.0;
        finish();
        return; // nothing to draw
    }
    chunks.push_back(std::make_unique<gc::Chunk>(finite, std::vector<float>{}, 0));
    finish();
    centre = chunks[0]->centre;
    if (ground) {
        return; // the surface draws it
    }
    vertices.assign(n * gd::SURFACE_VERTEX_FLOATS, 0.0f);
    for (std::size_t k = 0; k < n; ++k) {
        if (!std::isfinite(lons[k]) || !std::isfinite(lats[k])) {
            continue;
        }
        const Vec3 rel = grid[k] - centre;
        const Vec3 normal = gm::surface_normal(lons[k], lats[k]);
        float* v = vertices.data() + k * gd::SURFACE_VERTEX_FLOATS;
        int f = 0;
        for (double value : {rel.x, rel.y, rel.z, normal.x, normal.y, normal.z, s[k], t[k], 0.0}) {
            v[f++] = static_cast<float>(value);
        }
    }
    for (int j = 0; j + 1 < height; ++j) {
        for (int i = 0; i + 1 < width; ++i) {
            if (!quads.empty() && quads[static_cast<std::size_t>(j) * (width - 1) + i] == 0) {
                continue;
            }
            const auto a = static_cast<std::uint32_t>(j * width + i);
            const auto b = a + 1;
            const auto c = a + static_cast<std::uint32_t>(width);
            const auto d = c + 1;
            indices.insert(indices.end(), {a, c, b, b, c, d});
        }
    }
}

ImagePart::ImagePart(gc::SetId id, std::string path_, const ImagePlace& place_, double opacity_,
                     int cells_, std::span<const double> lons, std::span<const double> lats,
                     std::span<const double> heights, bool ground_)
    : SurfacePart(std::move(id)), place(place_), cells(cells_) {
    path = std::move(path_);
    opacity = opacity_;
    const int side = cells + 1;
    std::vector<double> s;
    std::vector<double> t;
    for (int j = 0; j < side; ++j) {
        for (int i = 0; i < side; ++i) {
            s.push_back(static_cast<double>(i) / cells);
            t.push_back(static_cast<double>(j) / cells);
        }
    }
    make_mesh(side, side, lons, lats, heights, s, t, {}, ground_);
}

globe_tiles::GroundImage ImagePart::ground_image(int texture_) const {
    globe_tiles::GroundImage out;
    out.texture = texture_;
    out.opacity = opacity;
    out.to_image = place.to_image;
    out.bounds = place.bounds;
    return out;
}

void ImagePart::air_row(gd::Row& row) const {
    // tex_s, tex_t: v_st is the vertex's s, t; mode; opacity
    row[16] = 1.0;
    row[20] = 1.0;
    row[22] = static_cast<double>(gd::SURFACE_MODE_IMAGE);
    row[23] = opacity;
    // clip: the image's square; fill, cap_north, cap_south: the identity
    row[29] = 1.0;
    row[31] = 1.0;
    row[32] = 1.0;
    row[37] = 1.0;
    row[42] = 1.0;
}

std::optional<long long> ImagePart::hit_ground(double lon, double lat) const {
    return place.image_point(lon, lat) ? std::optional<long long>(-1) : std::nullopt;
}

std::optional<long long> ImagePart::hit_air(double s, double t) const {
    constexpr double edge = 1e-6; // the float s, t of the mesh's edges
    const bool inside = s >= -edge && s <= 1.0 + edge && t >= -edge && t <= 1.0 + edge;
    return inside ? std::optional<long long>(-1) : std::nullopt;
}

// ----------------------------------------------------------------- sets

void ImageSets::add(std::shared_ptr<gc::ChunkedSet> chunk_set) {
    const std::string& path = part(*chunk_set).path;
    if (!path.empty()) {
        std::shared_ptr<ImageFile>& entry = files[path];
        if (!entry) {
            entry = std::make_shared<ImageFile>();
            entry->path = path;
        } else if (entry->state == FILE_FAILED) {
            entry->state = FILE_NEW;
        }
    }
    ChunkedSets::add(std::move(chunk_set));
}

const ImageFile* ImageSets::file(const std::string& path) const {
    const auto it = files.find(path);
    return it == files.end() ? nullptr : it->second.get();
}

const SurfacePart& ImageSets::part(const gc::ChunkedSet& set) const {
    return static_cast<const SurfacePart&>(set);
}

int ImageSets::texture_of(const SurfacePart& p) const {
    if (p.path.empty()) {
        return p.texture;
    }
    const ImageFile* entry = file(p.path);
    return entry != nullptr ? entry->texture : 0;
}

bool ImageSets::owns(gd::RequestId request_id) const {
    return requests.contains(request_id);
}

void ImageSets::issue_requests(gd::Host& host) {
    for (const auto& s : sets) {
        if (!s->visible || part(*s).path.empty()) {
            continue;
        }
        const auto it = files.find(part(*s).path);
        if (it == files.end() || it->second->state != FILE_NEW) {
            continue;
        }
        ImageFile& entry = *it->second;
        const gd::RequestId request_id = next_request;
        next_request += 1;
        requests[request_id] = entry.path;
        entry.state = FILE_REQUESTED;
        host.read_image(entry.path, request_id, 0.0);
    }
}

bool ImageSets::image_ready(gd::RequestId request_id, int width, int height,
                            std::span<const std::uint8_t> rgba) {
    const auto it = requests.find(request_id);
    if (it == requests.end()) {
        return false;
    }
    const std::string path = it->second;
    requests.erase(it);
    const auto found = files.find(path);
    if (found == files.end() || found->second->state != FILE_REQUESTED) {
        return false;
    }
    ImageFile& entry = *found->second;
    if (width <= 0 || height <= 0 ||
        rgba.size() < static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4) {
        entry.state = FILE_FAILED;
        return true;
    }
    entry.pixels = {width, height, std::vector<std::uint8_t>(rgba.begin(), rgba.end())};
    entry.state = FILE_DECODED;
    return true;
}

bool ImageSets::image_failed(gd::RequestId request_id) {
    const auto it = requests.find(request_id);
    if (it == requests.end()) {
        return false;
    }
    const std::string path = it->second;
    requests.erase(it);
    const auto found = files.find(path);
    if (found == files.end() || found->second->state != FILE_REQUESTED) {
        return false;
    }
    found->second->state = FILE_FAILED;
    return true;
}

bool ImageSets::loading() const {
    return std::any_of(files.begin(), files.end(), [](const auto& entry) {
        return entry.second->state == FILE_REQUESTED || entry.second->state == FILE_DECODED;
    });
}

void ImageSets::upload(gd::RenderDevice& device) {
    const int max_size = device.capabilities().max_texture_size;
    for (auto& [path, entry] : files) {
        if (entry->state != FILE_DECODED) {
            continue;
        }
        const Pixels fitted =
            fit_pixels(entry->pixels.width, entry->pixels.height, entry->pixels.rgba, max_size);
        entry->texture = device.create_texture(fitted.width, fitted.height, fitted.rgba, true);
        entry->width = fitted.width;
        entry->height = fitted.height;
        entry->pixels = {};
        entry->state = FILE_LOADED;
    }
    for (const auto& s : sets) {
        auto& p = static_cast<SurfacePart&>(*s);
        const Pixels* own = p.own_pixels();
        if (own == nullptr || own->width > max_size || own->height > max_size) {
            continue;
        }
        if (p.texture == 0) {
            p.texture = device.create_texture(own->width, own->height, own->rgba, false);
        } else if (p.changed_rows > 0) {
            const int rows = std::min(p.changed_rows, own->height);
            device.update_texture(p.texture, 0, 0, own->width, rows,
                                  std::span(own->rgba).first(static_cast<std::size_t>(own->width) *
                                                             static_cast<std::size_t>(rows) * 4));
        }
        p.changed_rows = 0;
    }
}

std::vector<globe_tiles::GroundImage> ImageSets::ground_images() const {
    std::vector<globe_tiles::GroundImage> out;
    for (const gc::ChunkedSet* s : shown) {
        if (!s->ground) {
            continue;
        }
        const SurfacePart& p = part(*s);
        const int texture = texture_of(p);
        if (texture != 0 && !p.chunks.empty()) {
            out.push_back(p.ground_image(texture));
        }
    }
    return out;
}

void ImageSets::build_draws(gd::RenderDevice& device, const globe_camera::GlobeCamera& camera,
                            Vec3 eye, std::vector<gd::DepthSlice>& slices, long long frame_no,
                            bool lit) {
    std::vector<gd::DrawCommand> draws;
    std::vector<SurfacePart*> drawn;
    std::vector<Vec3> centres;
    std::vector<double> radii;
    std::vector<double> gaps;
    for (const gc::Culled& c : culled) {
        if (c.set->ground) {
            continue;
        }
        auto& p = static_cast<SurfacePart&>(*c.set);
        const int texture = texture_of(p);
        if (texture == 0 || p.indices.empty()) {
            continue;
        }
        if (p.vertex_buffer == 0) {
            p.vertex_buffer = device.create_buffer(gd::BUFFER_VERTEX, gd::float_bytes(p.vertices));
            std::vector<std::uint8_t> bytes(p.indices.size() * 4);
            for (std::size_t i = 0; i < p.indices.size(); ++i) {
                for (std::size_t b = 0; b < 4; ++b) {
                    bytes[4 * i + b] = static_cast<std::uint8_t>((p.indices[i] >> (8 * b)) & 0xff);
                }
            }
            p.index_buffer = device.create_buffer(gd::BUFFER_INDEX32, bytes);
        }
        p.chunks[0]->last_frame = frame_no;
        draws.push_back({gd::PIPELINE_SURFACE, p.vertex_buffer, p.index_buffer,
                         static_cast<int>(p.indices.size()), texture, 0, 0});
        drawn.push_back(&p);
        centres.push_back(p.centres[0]);
        radii.push_back(p.radii[0]);
        gaps.push_back(gdepth::height_gap(camera.height, p.low, p.high));
        last_item_count += static_cast<int>(p.indices.size() / 3);
    }
    last_draw_count += static_cast<int>(draws.size());
    if (draws.empty()) {
        return;
    }
    const Mat3 rotation = camera.view_rotation();
    const gdepth::DepthRange range =
        gdepth::view_depths(centres, radii, eye, rotation, gaps, camera.cos_half_diagonal());
    const Mat4 view = gm::view_matrix_4(rotation);
    for (gd::DepthSlice& slice : slices) {
        const Mat4 vp = slice.projection * view;
        std::vector<gd::DrawCommand> kept;
        std::vector<gd::Row> block;
        for (std::size_t k = 0; k < draws.size(); ++k) {
            if (range.farthest[k] < slice.near_plane || range.nearest[k] > slice.far_plane) {
                continue;
            }
            const SurfacePart& p = *drawn[k];
            // The view-projection with its last column relative to the part's centre
            const Vec3 rel = p.centre - eye;
            Mat4 m = vp;
            for (int r = 0; r < 4; ++r) {
                m.m[r][3] =
                    rel.x * vp.m[r][0] + rel.y * vp.m[r][1] + rel.z * vp.m[r][2] + vp.m[r][3];
            }
            gd::Row row{};
            for (int c = 0; c < 4; ++c) {
                for (int r = 0; r < 4; ++r) {
                    row[static_cast<std::size_t>(c * 4 + r)] = m.m[r][c];
                }
            }
            p.air_row(row);
            row[45] = slice.cut_near;
            row[46] = slice.cut_far;
            if (lit) {
                row[48] = p.centre.x; // shading 0: lit as level ground there
                row[49] = p.centre.y;
                row[50] = p.centre.z;
                row[52] = rel.x;
                row[53] = rel.y;
                row[54] = rel.z;
            }
            kept.push_back(draws[k]);
            block.push_back(row);
        }
        if (!kept.empty()) {
            slice.add(kept, block);
        }
    }
}

void ImageSets::release_retired(gd::RenderDevice& device) {
    for (auto& s : retired) {
        auto& p = static_cast<SurfacePart&>(*s);
        for (int* handle : {&p.vertex_buffer, &p.index_buffer}) {
            if (*handle != 0) {
                device.destroy_buffer(*handle);
                *handle = 0;
            }
        }
        if (p.path.empty() && p.texture != 0) {
            device.destroy_texture(p.texture);
            p.texture = 0;
        }
    }
    retired.clear();
    for (auto it = files.begin(); it != files.end();) {
        const bool used = std::any_of(sets.begin(), sets.end(),
                                      [&](const auto& s) { return part(*s).path == it->first; });
        if (used) {
            ++it;
            continue;
        }
        if (it->second->texture != 0) {
            device.destroy_texture(it->second->texture);
        }
        it = files.erase(it);
    }
}

void ImageSets::gpu_lost() {
    for (const auto& s : sets) {
        auto& p = static_cast<SurfacePart&>(*s);
        p.vertex_buffer = 0;
        p.index_buffer = 0;
        if (p.path.empty()) {
            p.texture = 0;
        }
    }
    retired.clear();
    for (auto& [path, entry] : files) {
        entry->texture = 0;
        if (entry->state == FILE_LOADED) {
            entry->state = FILE_NEW;
        }
    }
    corner_buffer = 0;
}

} // namespace mapglobe::globe_images
