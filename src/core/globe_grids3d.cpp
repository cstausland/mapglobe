#include <mapglobe/core/globe_grids3d.hpp>

#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/py.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <set>
#include <stdexcept>
#include <utility>

namespace mapglobe::globe_grids3d {

namespace gd = globe_device;
namespace gg = globe_grids;
namespace gl = globe_lines;
namespace gm = globe_math;

namespace {

constexpr double PI = 3.14159265358979323846;
constexpr double INF = std::numeric_limits<double>::infinity();
constexpr double KA = RADAR_K * RADAR_EARTH_RADIUS;

double radians(double degrees) {
    return degrees * PI / 180.0;
}

double degrees_of(double radians_) {
    return radians_ * 180.0 / PI;
}

const std::vector<double>& vertical_values(const Volume& volume) {
    return volume.polar() ? volume.elevations : volume.heights;
}

/// The vertical mapping's knots: (height or elevation, layer position), increasing.
std::vector<std::array<double, 2>> knots(const Volume& volume) {
    const std::vector<double>& v = vertical_values(volume);
    const auto [lo, hi] = vertical_range(volume);
    std::vector<std::array<double, 2>> out;
    out.push_back({lo, -0.5});
    for (std::size_t k = 0; k < v.size(); ++k) {
        out.push_back({v[k], static_cast<double>(k)});
    }
    out.push_back({hi, static_cast<double>(v.size()) - 0.5});
    return out;
}

/// Piecewise linear through the knots, from column `from` to the other, beyond them as the
/// pieces at the ends.
double piecewise(const std::vector<std::array<double, 2>>& p, double x, std::size_t from) {
    const std::size_t to = 1 - from;
    const auto above = std::upper_bound(
        p.begin(), p.end(), x,
        [from](double value, const std::array<double, 2>& knot) { return value < knot[from]; });
    const std::size_t k = std::clamp<std::size_t>(
        static_cast<std::size_t>(std::max<std::ptrdiff_t>(above - p.begin(), 1)) - 1, 0,
        p.size() - 2);
    return p[k][to] + (x - p[k][from]) * (p[k + 1][to] - p[k][to]) / (p[k + 1][from] - p[k][from]);
}

std::uint32_t word_of(float value) {
    return std::isnan(value) ? 0xffffffffu : std::bit_cast<std::uint32_t>(value);
}

void put_word(std::vector<std::uint8_t>& out, std::size_t texel, std::uint32_t word) {
    for (std::size_t b = 0; b < 4; ++b) {
        out[texel * 4 + b] = static_cast<std::uint8_t>((word >> (8 * b)) & 0xffu);
    }
}

/// The levels of two volumes make the same 3D texture.
bool same_texels(const Volume& a, int a_wrap, const Volume& b, int b_wrap) {
    return a_wrap == b_wrap && a.cols == b.cols && a.rows == b.rows && a.layers() == b.layers() &&
           a.levels.size() == b.levels.size() &&
           std::memcmp(a.levels.data(), b.levels.data(), a.levels.size() * sizeof(float)) == 0;
}

} // namespace

void check(const Volume& volume, std::optional<std::size_t> levels) {
    if (std::holds_alternative<gg::CornerFrame>(volume.frame)) {
        throw std::invalid_argument("a 3D grid's frame must be lon/lat, local or polar");
    }
    const gg::GridFrame frame(volume.frame, volume.rows, volume.cols); // checks the frame
    if (volume.polar() ? !volume.heights.empty() : !volume.elevations.empty()) {
        throw std::invalid_argument(volume.polar() ? "a 3D grid in a polar frame has elevations, "
                                                     "not heights"
                                                   : "only a 3D grid in a polar frame has "
                                                     "elevations");
    }
    const std::vector<double>& v = vertical_values(volume);
    if (volume.polar() ? v.empty() : v.size() < 2) {
        throw std::invalid_argument(volume.polar() ? "a 3D grid in a polar frame needs at least "
                                                     "one elevation"
                                                   : "a 3D grid needs at least two heights");
    }
    for (std::size_t k = 0; k < v.size(); ++k) {
        if (!std::isfinite(v[k]) || (k > 0 && !(v[k] > v[k - 1]))) {
            throw std::invalid_argument(volume.polar()
                                            ? "a 3D grid's elevations must be numbers, increasing"
                                            : "a 3D grid's heights must be numbers, increasing");
        }
    }
    if (volume.polar()) {
        if (!(volume.beam_width > 0.0 && volume.beam_width < 90.0) ||
            !std::isfinite(volume.antenna) || v.front() - 0.5 * volume.beam_width <= -90.0 ||
            v.back() + 0.5 * volume.beam_width >= 90.0) {
            throw std::invalid_argument("a 3D grid's beam width must be above 0 and below 90 "
                                        "degrees, its elevations within the vertical, its "
                                        "antenna's height a number");
        }
    }
    if (volume.cols > MAX_CELLS_ALONG || volume.rows > MAX_CELLS_ALONG ||
        volume.layers() > MAX_CELLS_ALONG) {
        throw std::invalid_argument("a 3D grid has at most " + std::to_string(MAX_CELLS_ALONG) +
                                    " cells along each axis");
    }
    const std::int64_t cells = static_cast<std::int64_t>(volume.cols) * volume.rows *
                               static_cast<std::int64_t>(volume.layers());
    if (cells > MAX_CELLS) {
        throw std::invalid_argument("a 3D grid has at most " + std::to_string(MAX_CELLS) +
                                    " cells");
    }
    if (static_cast<std::int64_t>(levels.value_or(volume.levels.size())) != cells) {
        throw std::invalid_argument("a 3D grid needs layers x rows x cols levels");
    }
    if (volume.colours.empty() || static_cast<int>(volume.colours.size()) > MAX_COLOURS) {
        throw std::invalid_argument("a 3D grid needs 1 to " + std::to_string(MAX_COLOURS) +
                                    " colours");
    }
    if (!(volume.opacity_distance > 0.0) || !std::isfinite(volume.opacity_distance)) {
        throw std::invalid_argument("a 3D grid's opacity distance must be above 0");
    }
    if (!(volume.height_scale > 0.0) || !std::isfinite(volume.height_scale) ||
        !std::isfinite(volume.height_offset)) {
        throw std::invalid_argument("a 3D grid's height scale must be above 0");
    }
}

std::uint16_t level_bits(float level) {
    const double clamped = std::clamp(static_cast<double>(level), -1.0, 1.0);
    return static_cast<std::uint16_t>(std::lround((clamped + 1.0) * 0.5 * 65535.0));
}

std::array<int, 3> texture_size(const Volume& volume, int wrap) {
    return {volume.cols + (wrap == 1 ? 2 : 0), volume.rows + (wrap == 2 ? 2 : 0), volume.layers()};
}

std::vector<std::uint8_t> texels(const Volume& volume, int wrap) {
    const auto [width, height, depth] = texture_size(volume, wrap);
    const int pad_col = wrap == 1 ? 1 : 0;
    const int pad_row = wrap == 2 ? 1 : 0;
    std::vector<std::uint8_t> out(static_cast<std::size_t>(width) * height * depth * 4);
    for (int layer = 0; layer < depth; ++layer) {
        for (int y = 0; y < height; ++y) {
            // The texel's cell: a padded end's from the other end
            const int row = (y - pad_row + volume.rows) % volume.rows;
            for (int x = 0; x < width; ++x) {
                const int col = (x - pad_col + volume.cols) % volume.cols;
                const float level =
                    volume.levels[(static_cast<std::size_t>(layer) * volume.rows + row) *
                                      volume.cols +
                                  col];
                std::uint8_t* t =
                    out.data() + ((static_cast<std::size_t>(layer) * height + y) * width + x) * 4;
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
        }
    }
    return out;
}

std::pair<double, double> vertical_range(const Volume& volume) {
    const std::vector<double>& v = vertical_values(volume);
    if (volume.polar()) {
        return {v.front() - 0.5 * volume.beam_width, v.back() + 0.5 * volume.beam_width};
    }
    const std::size_t n = v.size();
    return {v[0] - 0.5 * (v[1] - v[0]), v[n - 1] + 0.5 * (v[n - 1] - v[n - 2])};
}

double layer_at(const Volume& volume, double vertical) {
    return piecewise(knots(volume), vertical, 0);
}

double vertical_at(const Volume& volume, double layer) {
    return piecewise(knots(volume), layer, 1);
}

std::array<double, 2> beam_point(double range, double elevation) {
    const double e = radians(elevation);
    const double along = range * range + 2.0 * range * KA * std::sin(e);
    // sqrt(r^2 + ka^2 + 2 r ka sin e) - ka, without the difference of two large numbers
    const double h = along / (std::sqrt(KA * KA + along) + KA);
    const double s = KA * std::asin(std::clamp(range * std::cos(e) / (KA + h), -1.0, 1.0));
    return {s, h};
}

std::array<double, 2> beam_at(double ground_range, double height) {
    const double theta = ground_range / KA;
    const double dx = (KA + height) * std::sin(theta);
    const double half = std::sin(0.5 * theta);
    const double dy = height * std::cos(theta) - 2.0 * KA * half * half;
    return {std::hypot(dx, dy), degrees_of(std::atan2(dy, dx))};
}

namespace {

/// cell_position with the volume's grid frame and vertical knots made once.
Vec3 position_in(const Volume& volume, const gg::GridFrame& frame,
                 const std::vector<std::array<double, 2>>& vertical, double lon, double lat,
                 double height) {
    const double h = (height - volume.height_offset) / volume.height_scale;
    const auto [fx, fy] = frame.cell_position(lon, lat);
    if (!volume.polar()) {
        return {fx, fy, piecewise(vertical, h, 0)};
    }
    // The grid frame's columns are by ground range: the slant range from it and the height
    const auto& p = std::get<gg::PolarFrame>(volume.frame);
    const auto [range, elevation] = beam_at(p.range0 + fx * p.drange, h - volume.antenna);
    return {(range - p.range0) / p.drange, fy, piecewise(vertical, elevation, 0)};
}

} // namespace

Vec3 cell_position(const Volume& volume, double lon, double lat, double height) {
    const gg::GridFrame frame(volume.frame, volume.rows, volume.cols);
    return position_in(volume, frame, knots(volume), lon, lat, height);
}

Vec3 cell_point(const Volume& volume, double col, double row, double layer) {
    if (!volume.polar()) {
        const gg::GridFrame frame(volume.frame, volume.rows, volume.cols);
        const auto [lon, lat] = frame.cell_lonlat(col, row);
        return gm::geodetic_point(
            lon, lat, volume.height_offset + volume.height_scale * vertical_at(volume, layer));
    }
    const auto& p = std::get<gg::PolarFrame>(volume.frame);
    const double range = std::max(p.range0 + col * p.drange, 0.0);
    const auto [s, h] = beam_point(range, vertical_at(volume, layer));
    const gl::LonLat at =
        gl::wgs84_forward(p.center_lon, p.center_lat, p.azimuth0 + row * p.dazimuth, s);
    return gm::geodetic_point(at.lon, at.lat,
                              volume.height_offset + volume.height_scale * (volume.antenna + h));
}

int table_rows(const gg::FrameRaster& raster) {
    if (raster.kind == gg::RASTER_NONE) {
        return RASTER_ROW;
    }
    const long long texels = 2LL * raster.width * raster.height;
    return RASTER_ROW + static_cast<int>((texels + TABLE_WIDTH - 1) / TABLE_WIDTH);
}

std::vector<std::uint8_t> table(const Volume& volume, const gg::FrameRaster& raster) {
    const int rows = table_rows(raster);
    std::vector<std::uint8_t> out(static_cast<std::size_t>(TABLE_WIDTH) * rows * 4, 0);
    auto put_colour = [&](std::size_t at, const gd::Rgba& c) {
        for (std::size_t k = 0; k < 4; ++k) {
            out[at * 4 + k] =
                static_cast<std::uint8_t>(std::lround(std::clamp(c[k], 0.0, 1.0) * 255.0));
        }
    };
    for (std::size_t i = 0; i < volume.colours.size(); ++i) {
        put_colour(i, volume.colours[i]);
    }
    put_colour(volume.colours.size(), volume.below);
    // The vertical position, as 16 bits of (position + 0.5) / layers
    const auto [lo, hi] = vertical_range(volume);
    const auto k = knots(volume);
    const double layers = volume.layers();
    for (int i = 0; i < TABLE_WIDTH; ++i) {
        const double v = lo + (hi - lo) * i / (TABLE_WIDTH - 1);
        const double unit = std::clamp((piecewise(k, v, 0) + 0.5) / layers, 0.0, 1.0);
        const auto bits = static_cast<std::uint32_t>(std::lround(unit * 65535.0));
        const std::size_t at = (static_cast<std::size_t>(TABLE_WIDTH) + i) * 4;
        out[at] = static_cast<std::uint8_t>(bits >> 8);
        out[at + 1] = static_cast<std::uint8_t>(bits & 0xFF);
        out[at + 3] = 255;
    }
    if (raster.kind != gg::RASTER_NONE) {
        const std::size_t first = static_cast<std::size_t>(TABLE_WIDTH) * RASTER_ROW;
        for (std::size_t p = 0; p < raster.values.size(); ++p) {
            put_word(out, first + 2 * p, word_of(raster.values[p][0]));
            put_word(out, first + 2 * p + 1, word_of(raster.values[p][1]));
        }
    }
    return out;
}

std::optional<std::array<std::array<int, 3>, 2>> cells_with_values(const Volume& volume) {
    std::array<int, 3> lo = {volume.cols, volume.rows, volume.layers()};
    std::array<int, 3> hi = {-1, -1, -1};
    std::size_t at = 0;
    for (int layer = 0; layer < volume.layers(); ++layer) {
        for (int row = 0; row < volume.rows; ++row) {
            for (int col = 0; col < volume.cols; ++col) {
                if (!std::isnan(volume.levels[at++])) {
                    lo = {std::min(lo[0], col), std::min(lo[1], row), std::min(lo[2], layer)};
                    hi = {std::max(hi[0], col), std::max(hi[1], row), std::max(hi[2], layer)};
                }
            }
        }
    }
    if (hi[0] < 0) {
        return std::nullopt;
    }
    return std::array<std::array<int, 3>, 2>{lo, hi};
}

std::optional<Bounds> bounds(const Volume& volume) {
    const auto range = cells_with_values(volume);
    if (!range) {
        return std::nullopt;
    }
    const std::array<double, 3> lo = {(*range)[0][0] - 0.5, (*range)[0][1] - 0.5,
                                      (*range)[0][2] - 0.5};
    const std::array<double, 3> hi = {(*range)[1][0] + 0.5, (*range)[1][1] + 0.5,
                                      (*range)[1][2] + 0.5};
    // East, north and up at a radar's centre, else at the middle of the cells with values
    const gg::GridFrame frame(volume.frame, volume.rows, volume.cols);
    double lon_c = 0.0;
    double lat_c = 0.0;
    if (const auto* p = std::get_if<gg::PolarFrame>(&volume.frame)) {
        lon_c = p->center_lon;
        lat_c = p->center_lat;
    } else {
        const auto middle = frame.cell_lonlat(0.5 * (lo[0] + hi[0]), 0.5 * (lo[1] + hi[1]));
        lon_c = middle[0];
        lat_c = middle[1];
    }
    const gm::Enu enu = gm::enu_axes(lon_c, lat_c);
    Bounds box;
    box.axes = Mat3::rows(enu.east, enu.north, enu.up);
    const Vec3 origin = gm::geodetic_point(lon_c, lat_c, 0.0);
    Vec3 low = {INF, INF, INF};
    Vec3 high = {-INF, -INF, -INF};
    // Points on the six faces of the cells' block (a wide volume's top bulges at its middle)
    const int n = BOUNDS_STEPS;
    for (int axis = 0; axis < 3; ++axis) {
        const int a = (axis + 1) % 3;
        const int b = (axis + 2) % 3;
        for (const double side :
             {lo[static_cast<std::size_t>(axis)], hi[static_cast<std::size_t>(axis)]}) {
            for (int i = 0; i <= n; ++i) {
                for (int j = 0; j <= n; ++j) {
                    std::array<double, 3> c{};
                    c[static_cast<std::size_t>(axis)] = side;
                    c[static_cast<std::size_t>(a)] =
                        lo[static_cast<std::size_t>(a)] +
                        (hi[static_cast<std::size_t>(a)] - lo[static_cast<std::size_t>(a)]) * i / n;
                    c[static_cast<std::size_t>(b)] =
                        lo[static_cast<std::size_t>(b)] +
                        (hi[static_cast<std::size_t>(b)] - lo[static_cast<std::size_t>(b)]) * j / n;
                    const Vec3 q = box.axes * (cell_point(volume, c[0], c[1], c[2]) - origin);
                    for (int k = 0; k < 3; ++k) {
                        low[k] = std::min(low[k], q[k]);
                        high[k] = std::max(high[k], q[k]);
                    }
                }
            }
        }
    }
    const Vec3 middle = 0.5 * (low + high);
    box.centre = origin + transpose(box.axes) * middle;
    for (int k = 0; k < 3; ++k) {
        // A little more, for the curved edges between the points
        box.half[k] = 0.5 * (high[k] - low[k]) * 1.01 + 1.0;
    }
    double thinnest = INF;
    for (std::size_t k = 1; k < volume.heights.size(); ++k) {
        thinnest = std::min(thinnest, volume.heights[k] - volume.heights[k - 1]);
    }
    thinnest *= volume.height_scale;
    if (const auto* f = std::get_if<gg::LonLatFrame>(&volume.frame)) {
        box.cell = {
            std::max(std::abs(radians(f->dlon)) * gm::WGS84_A * std::cos(radians(lat_c)), 1.0),
            std::abs(radians(f->dlat)) * gm::WGS84_A, thinnest};
    } else if (const auto* l = std::get_if<gg::LocalFrame>(&volume.frame)) {
        const double least = std::min(std::abs(l->dx), std::abs(l->dy));
        box.cell = {least, least, thinnest};
    } else {
        const double gate = std::abs(std::get<gg::PolarFrame>(volume.frame).drange);
        box.cell = {gate, gate, gate};
    }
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

Layout layout(const Volume& volume) {
    Layout out;
    out.kind = static_cast<int>(volume.frame.index());
    const gg::GridFrame frame(volume.frame, volume.rows, volume.cols);
    if (const auto* f = std::get_if<gg::LonLatFrame>(&volume.frame)) {
        out.wrap = frame.wrap_cols() ? 1 : 0;
        out.middle = f->lon0 + 0.5 * (volume.cols - 1) * f->dlon;
        out.turn = 360.0 / std::abs(f->dlon);
        return out;
    }
    if (volume.polar()) {
        out.wrap = frame.wrap_rows() ? 2 : 0;
        out.azimuth_start = frame.azimuth_start();
    }
    out.raster = gg::frame_raster(frame);
    return out;
}

gd::Row volume_row(const Volume& volume, const Layout& layout, const Bounds& box, Vec3 eye,
                   const gd::DepthSlice& slice, const std::array<double, 4>& rect,
                   const gd::DeviceCapabilities& caps, bool depth) {
    gd::Row row{};
    auto put = [&](int at, double a, double b, double c, double d) {
        row[static_cast<std::size_t>(at)] = a;
        row[static_cast<std::size_t>(at + 1)] = b;
        row[static_cast<std::size_t>(at + 2)] = c;
        row[static_cast<std::size_t>(at + 3)] = d;
    };
    put(0, rect[0], rect[1], rect[2], rect[3]);
    const Vec3 from_centre = eye - box.centre;
    put(4, from_centre.x, from_centre.y, from_centre.z, layout.kind);
    put(8, box.centre.x, box.centre.y, box.centre.z, layout.wrap);
    for (int k = 0; k < 3; ++k) {
        put(12 + 4 * k, box.axes.m[k][0], box.axes.m[k][1], box.axes.m[k][2], box.half[k]);
    }
    put(24, box.cell.x, box.cell.y, box.cell.z, volume.opacity_distance);
    if (const auto* f = std::get_if<gg::LonLatFrame>(&volume.frame)) {
        put(28, radians(f->lon0), radians(f->lat0), radians(f->dlon), radians(f->dlat));
    } else if (const auto* p = std::get_if<gg::PolarFrame>(&volume.frame)) {
        put(28, p->range0, p->drange, p->azimuth0, p->dazimuth);
    }
    put(32, volume.cols, volume.rows, volume.layers(), volume.smooth ? 1.0 : 0.0);
    const auto [lo, hi] = vertical_range(volume);
    put(36, lo, hi, static_cast<double>(volume.colours.size()), TABLE_WIDTH);
    // A depth d the depth pass wrote is the view depth k1 / (d - k2): d = s z_ndc + o, with
    // z_ndc = -P22 + P23 / depth (OpenGL: s = o = 1/2; the others clip depth 0 to 1)
    const Mat4& p = slice.projection;
    const bool zero_to_one = caps.clip_correction.m[2][2] < 0.75;
    const double s = zero_to_one ? 1.0 : 0.5;
    const double o = zero_to_one ? 0.0 : 0.5;
    put(40, s * p.m[2][3], o - s * p.m[2][2], slice.cut_near, slice.cut_far);
    // Longer steps, fewer of them, on a device that draws on the CPU
    const int steps = caps.device_type == "software" ? MAX_STEPS_SOFTWARE : MAX_STEPS;
    // The cells in a turn, the least position a turn from the seam gives, and the layers a
    // unit of height (elevation) below and above the vertical range
    const std::vector<double>& v = vertical_values(volume);
    const double below = 0.5 / (v.front() - lo);
    const double above = 0.5 / (hi - v.back());
    if (layout.kind == FRAME_LONLAT) {
        put(44, depth ? 1.0 : 0.0, steps, radians(layout.middle), layout.turn);
        put(60, 0.5 * (volume.cols - 1) - 0.5 * layout.turn, below, above, 0.0);
    } else if (const auto* polar = std::get_if<gg::PolarFrame>(&volume.frame)) {
        const double width = std::abs(polar->dazimuth);
        put(44, depth ? 1.0 : 0.0, steps, layout.azimuth_start, 360.0 / width);
        put(60, -layout.azimuth_start / width, below, above, 0.0);
    } else {
        put(44, depth ? 1.0 : 0.0, steps, 0.0, 0.0);
        put(60, 0.0, below, above, 0.0);
    }
    put(48, volume.height_offset, volume.height_scale, volume.antenna, table_rows(layout.raster));
    const auto& r = layout.raster;
    if (r.kind != gg::RASTER_NONE) {
        put(52, radians(r.bounds[0]), radians(r.bounds[1]), radians(r.bounds[2]),
            radians(r.bounds[3]));
        put(56, r.width, r.height, RASTER_ROW, radians(0.5 * (r.bounds[0] + r.bounds[2])));
    }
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

std::optional<RayHit> ray_hit(const Volume& volume, const Layout& layout, const Bounds& box,
                              Vec3 origin, Vec3 direction, double max_distance) {
    // Into and out of the box (slabs along its axes), as volume.frag
    const Vec3 o = box.axes * (origin - box.centre);
    const Vec3 d = box.axes * direction;
    double t_in = 0.0;
    double t_out = max_distance;
    for (int k = 0; k < 3; ++k) {
        if (std::abs(d[k]) < 1e-12) {
            if (std::abs(o[k]) > box.half[k]) {
                return std::nullopt;
            }
            continue;
        }
        double t0 = (-box.half[k] - o[k]) / d[k];
        double t1 = (box.half[k] - o[k]) / d[k];
        if (t0 > t1) {
            std::swap(t0, t1);
        }
        t_in = std::max(t_in, t0);
        t_out = std::min(t_out, t1);
    }
    if (!(t_out > t_in)) {
        return std::nullopt;
    }
    // Steps of about half a cell, each a step's true metres of opacity
    const double metres = norm(direction);
    const Vec3 along = Vec3{std::abs(d.x), std::abs(d.y), std::abs(d.z)} / metres;
    double step = INF;
    for (int k = 0; k < 3; ++k) {
        step = std::min(step, STEP_CELLS * box.cell[k] / std::max(along[k], 1e-6));
    }
    const double steps =
        std::clamp(std::ceil((t_out - t_in) * metres / step), 1.0, static_cast<double>(MAX_STEPS));
    const double dt = (t_out - t_in) / steps;
    const double true_metres = std::hypot(along.x, along.y, along.z / volume.height_scale);
    const double exponent = dt * metres * true_metres / volume.opacity_distance;

    const gg::GridFrame frame(volume.frame, volume.rows, volume.cols);
    const std::vector<std::array<double, 2>> vertical = knots(volume);
    const std::array<int, 3> counts = {volume.cols, volume.rows, volume.layers()};
    const int colours = static_cast<int>(volume.colours.size());
    // A cell along an axis: round the seam of the one that closes round (the texture's
    // padding), else the edge's (the texture is clamped)
    const auto along_axis = [&](int axis, int i) {
        const int n = counts[static_cast<std::size_t>(axis)];
        if (layout.wrap == axis + 1) {
            return ((i % n) + n) % n;
        }
        return std::clamp(i, 0, n - 1);
    };
    double opacity = 0.0;
    for (int k = 0; k < static_cast<int>(steps); ++k) {
        const double t = t_in + (k + 0.5) * dt;
        const gm::Geodetic g = gm::point_to_geodetic(origin + direction * t);
        const Vec3 cell = position_in(volume, frame, vertical, g.lon, g.lat, g.height);
        bool inside = true;
        for (int a = 0; a < 3; ++a) {
            inside =
                inside && cell[a] >= -0.5 && cell[a] < counts[static_cast<std::size_t>(a)] - 0.5;
        }
        if (!inside) {
            continue;
        }
        // The cells the step reads, each with its weight: smooth, the eight round it as
        // linear filtering weighs them; else the nearest
        const int corners = volume.smooth ? 8 : 1;
        double covered = 0.0;
        double sum = 0.0;
        double heaviest = 0.0;
        std::array<int, 3> chosen{};
        for (int c = 0; c < corners; ++c) {
            std::array<int, 3> at{};
            double weight = 1.0;
            for (int a = 0; a < 3; ++a) {
                if (volume.smooth) {
                    const double base = std::floor(cell[a]);
                    const double f = cell[a] - base;
                    const bool up = ((c >> a) & 1) != 0;
                    weight *= up ? f : 1.0 - f;
                    at[static_cast<std::size_t>(a)] =
                        along_axis(a, static_cast<int>(base) + (up ? 1 : 0));
                } else {
                    at[static_cast<std::size_t>(a)] =
                        along_axis(a, static_cast<int>(std::floor(cell[a] + 0.5)));
                }
            }
            const float level =
                volume
                    .levels[(static_cast<std::size_t>(at[2]) * volume.rows + at[1]) * volume.cols +
                            at[0]];
            if (std::isnan(level) || !(weight > 0.0)) {
                continue;
            }
            covered += weight;
            sum += weight * std::clamp(static_cast<double>(level), -1.0, 1.0);
            if (weight > heaviest) {
                heaviest = weight;
                chosen = at;
            }
        }
        if (!(covered > 0.0)) {
            continue;
        }
        const double level = sum / covered;
        const gd::Rgba& colour =
            level < 0.0 ? volume.below
                        : volume.colours[static_cast<std::size_t>(
                              std::min(static_cast<int>(level * colours), colours - 1))];
        const double a = colour[3] * covered;
        if (!(a > 0.0)) {
            continue;
        }
        opacity += (1.0 - opacity) * (1.0 - std::pow(std::max(1.0 - a, 1e-6), exponent));
        if (opacity >= PICK_OPACITY) {
            RayHit hit;
            hit.distance = t * metres;
            hit.col = chosen[0];
            hit.row = chosen[1];
            hit.layer = chosen[2];
            hit.index =
                (static_cast<long long>(hit.layer) * volume.rows + hit.row) * volume.cols + hit.col;
            return hit;
        }
    }
    return std::nullopt;
}

std::vector<globe_outlines::Ring> footprint(const Volume& volume) {
    const gg::GridFrame frame(volume.frame, volume.rows, volume.cols);
    if (volume.polar()) {
        // The beams on the ground: the lowest reaches furthest at the far end, the highest
        // comes down nearest at the near end
        const auto& p = std::get<gg::PolarFrame>(volume.frame);
        const auto [lowest, highest] = vertical_range(volume);
        const double near_range = std::max(p.range0 - 0.5 * p.drange, 0.0);
        const double far_range = p.range0 + (volume.cols - 0.5) * p.drange;
        const double outer = beam_point(far_range, lowest)[0];
        const double inner = near_range > 0.0 ? beam_point(near_range, highest)[0] : 0.0;
        const bool hole = inner > 0.0 && inner < outer;
        if (frame.wrap_rows()) {
            if (hole) {
                return globe_outlines::annulus(p.center_lon, p.center_lat, outer, inner);
            }
            return {globe_outlines::circle(p.center_lon, p.center_lat, outer)};
        }
        double from = p.azimuth0 - 0.5 * p.dazimuth;
        double to = p.azimuth0 + (volume.rows - 0.5) * p.dazimuth;
        if (p.dazimuth < 0.0) {
            std::swap(from, to); // the sector goes round clockwise
        }
        return {globe_outlines::sector(p.center_lon, p.center_lat, outer, from, to,
                                       hole ? inner : 0.0)};
    }
    // The cells' outer edge, side by side; a local frame's sides bend in longitude and
    // latitude, so at least 8 pieces each
    const double c0 = -0.5;
    const double c1 = volume.cols - 0.5;
    const double r0 = -0.5;
    const double r1 = volume.rows - 0.5;
    const double ends[5][2] = {{c0, r0}, {c1, r0}, {c1, r1}, {c0, r1}, {c0, r0}};
    const int least = volume.frame.index() == FRAME_LOCAL ? 8 : 1;
    globe_outlines::Ring ring;
    for (int k = 0; k < 4; ++k) {
        const auto a = frame.cell_lonlat(ends[k][0], ends[k][1]);
        const auto b = frame.cell_lonlat(ends[k + 1][0], ends[k + 1][1]);
        const double span = std::max(std::abs(b[0] - a[0]), std::abs(b[1] - a[1]));
        const int pieces =
            std::clamp(static_cast<int>(std::ceil(span / FOOTPRINT_STEP)), least, 3600);
        for (int i = 0; i < pieces; ++i) {
            const double f = static_cast<double>(i) / pieces;
            const auto q = frame.cell_lonlat(ends[k][0] + f * (ends[k + 1][0] - ends[k][0]),
                                             ends[k][1] + f * (ends[k + 1][1] - ends[k][1]));
            ring.push_back({q[0], q[1], 0.0});
        }
    }
    ring.push_back(ring.front());
    // Longitudes on from the one before, not across the antimeridian
    for (std::size_t i = 1; i < ring.size(); ++i) {
        const double step_lon = ring[i][0] - ring[i - 1][0];
        ring[i][0] = ring[i - 1][0] + step_lon - 360.0 * std::round(step_lon / 360.0);
    }
    return {ring};
}

// ----------------------------------------------------------------- VolumeSet

std::optional<std::pair<std::string, RayHit>> VolumeSet::hit(Vec3 origin, Vec3 direction,
                                                             double max_distance) const {
    std::optional<std::pair<std::string, RayHit>> best;
    double limit = max_distance;
    for (const auto& [id, entry] : entries) {
        if (!entry.visible || !entry.box) {
            continue;
        }
        if (const auto found =
                ray_hit(entry.volume, entry.layout, *entry.box, origin, direction, limit)) {
            limit = found->distance;
            best = {{id, *found}};
        }
    }
    return best;
}

void VolumeSet::set(const std::string& id, Volume volume) {
    check(volume);
    Entry entry;
    entry.layout = layout(volume);
    entry.box = bounds(volume);
    const auto old = entries.find(id);
    if (old != entries.end()) {
        entry.visible = old->second.visible;
        if (same_texels(old->second.volume, old->second.layout.wrap, volume, entry.layout.wrap)) {
            entry.texture = old->second.texture;
        } else if (old->second.texture != 0) {
            retired.push_back(old->second.texture);
        }
        if (old->second.table != 0) {
            retired.push_back(old->second.table);
        }
        entries.erase(old);
    }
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

void VolumeSet::set_visible(const std::string& id, bool on) {
    const auto it = entries.find(id);
    if (it != entries.end()) {
        it->second.visible = on;
    }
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
            const int wrap = entry.layout.wrap;
            const auto [width, height, depth] = texture_size(v, wrap);
            entry.texture = device.create_texture_3d(width, height, depth, texels(v, wrap));
        }
        if (entry.table == 0) {
            entry.table = device.create_texture(TABLE_WIDTH, table_rows(entry.layout.raster),
                                                table(v, entry.layout.raster), false);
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
    // Far to near by their boxes' middles, so that a volume in front of another is drawn
    // over it (where boxes overlap, the nearer middle's is drawn last)
    std::vector<std::pair<double, const Entry*>> order;
    for (const auto& [id, entry] : entries) {
        if (entry.visible && entry.box && entry.texture != 0 && entry.table != 0) {
            order.emplace_back(norm(entry.box->centre - eye), &entry);
        }
    }
    std::stable_sort(order.begin(), order.end(),
                     [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& [distance, entry_of] : order) {
        const Entry& entry = *entry_of;
        std::vector<Vec3> in_view;
        double nearest = INF;
        double farthest = -INF;
        for (const Vec3& corner : corners(*entry.box)) {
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
            slice.add({draw}, {volume_row(entry.volume, entry.layout, *entry.box, eye, slice, rect,
                                          caps, depth != 0)});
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
