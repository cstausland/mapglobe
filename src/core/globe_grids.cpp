#include <mapglobe/core/globe_grids.hpp>

#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_math.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <stdexcept>

namespace mapglobe::globe_grids {

namespace gd = globe_device;
namespace gl = globe_lines;
namespace gm = globe_math;

namespace {

constexpr double NaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::uint32_t NONE = 0xffffffffu;
constexpr double PI = 3.14159265358979323846;
constexpr int BOUNDS_STEPS = 64; // a local or polar frame's bounds: from a lattice this fine

double radians(double degrees) {
    return degrees * PI / 180.0;
}

double degrees_of(double radians_) {
    return radians_ * 180.0 / PI;
}

/// x mod m, 0 to m (m above 0), as numpy's and GLSL's mod.
double mod(double x, double m) {
    return x - m * std::floor(x / m);
}

bool finite(std::initializer_list<double> values) {
    return std::all_of(values.begin(), values.end(), [](double v) { return std::isfinite(v); });
}

std::uint32_t word_of(float value) {
    return std::isnan(value) ? NONE : std::bit_cast<std::uint32_t>(value);
}

void put_word(globe_images::Pixels& pixels, long long index, std::uint32_t word) {
    const auto at = static_cast<std::size_t>(index) * 4;
    for (std::size_t b = 0; b < 4; ++b) {
        pixels.rgba[at + b] = static_cast<std::uint8_t>((word >> (8 * b)) & 0xffu);
    }
}

std::uint32_t get_word(const globe_images::Pixels& pixels, long long index) {
    const auto at = static_cast<std::size_t>(index) * 4;
    std::uint32_t word = 0;
    for (std::size_t b = 0; b < 4; ++b) {
        word |= static_cast<std::uint32_t>(pixels.rgba[at + b]) << (8 * b);
    }
    return word;
}

std::uint8_t byte_of(double value) {
    return static_cast<std::uint8_t>(std::clamp(std::lround(value * 255.0), 0L, 255L));
}

/// The angle between two points on a sphere, in degrees.
double arc(double lon1, double lat1, double lon2, double lat2) {
    const double dlat = radians(lat2 - lat1);
    const double dlon = radians(lon2 - lon1);
    const double h = std::sin(dlat / 2.0) * std::sin(dlat / 2.0) +
                     std::cos(radians(lat1)) * std::cos(radians(lat2)) * std::sin(dlon / 2.0) *
                         std::sin(dlon / 2.0);
    return degrees_of(2.0 * std::asin(std::min(1.0, std::sqrt(h))));
}

/// A corner frame's cell corners, its longitudes taken from its corner [row][col] (wrapped
/// to -180 to 180): 00, 01, 11, 10 (lon, lat).
std::array<std::array<double, 2>, 4> cell_corners(const CornerFrame& f, int cols, int col,
                                                  int row) {
    const auto at = [&](int c, int r) {
        return static_cast<std::size_t>(r) * static_cast<std::size_t>(cols + 1) +
               static_cast<std::size_t>(c);
    };
    const std::size_t k[4] = {at(col, row), at(col + 1, row), at(col + 1, row + 1),
                              at(col, row + 1)};
    std::array<std::array<double, 2>, 4> out;
    const double first = gm::wrap_lon(f.lons[k[0]]);
    for (std::size_t i = 0; i < 4; ++i) {
        out[i] = {first + gm::wrap_180(f.lons[k[i]] - first), f.lats[k[i]]};
    }
    return out;
}

/// Raster points (i, j) of a grid's texture: two float32s each, NaN for none.
struct Raster {
    int width = 0;
    int height = 0;
    std::array<double, 4> bounds{}; // west, south, east, north
    std::vector<std::array<float, 2>> values;

    std::array<float, 2>& at(int i, int j) {
        return values[static_cast<std::size_t>(j) * width + i];
    }
    bool set(int i, int j) const {
        return !std::isnan(values[static_cast<std::size_t>(j) * width + i][0]);
    }
    double lon(int i) const { return bounds[0] + i * (bounds[2] - bounds[0]) / (width - 1); }
    double lat(int j) const { return bounds[3] - j * (bounds[3] - bounds[1]) / (height - 1); }
};

/// A corner frame's cells into the raster: two triangles each, each point inside one the
/// cell position there (linear between the corners'); then the points next to them that
/// are in none, from their neighbours (so that the cells reach their edges between points).
void rasterize_corners(const GridFrame& frame, Raster& raster) {
    const auto& f = std::get<CornerFrame>(frame.frame());
    const double sx = (raster.bounds[2] - raster.bounds[0]) / (raster.width - 1);
    const double sy = (raster.bounds[3] - raster.bounds[1]) / (raster.height - 1);
    const auto triangle = [&](const std::array<double, 2>* p, const std::array<double, 2>* fp,
                              double turn) {
        double x[3];
        double y[3];
        for (int k = 0; k < 3; ++k) {
            x[k] = (p[k][0] + turn - raster.bounds[0]) / sx;
            y[k] = (raster.bounds[3] - p[k][1]) / sy;
        }
        const double d = (y[1] - y[2]) * (x[0] - x[2]) + (x[2] - x[1]) * (y[0] - y[2]);
        if (!(std::abs(d) > 1e-12)) {
            return;
        }
        constexpr double eps = 1e-9;
        const int i0 = std::max(0, static_cast<int>(std::ceil(std::min({x[0], x[1], x[2]}) - eps)));
        const int i1 = std::min(raster.width - 1,
                                static_cast<int>(std::floor(std::max({x[0], x[1], x[2]}) + eps)));
        const int j0 = std::max(0, static_cast<int>(std::ceil(std::min({y[0], y[1], y[2]}) - eps)));
        const int j1 = std::min(raster.height - 1,
                                static_cast<int>(std::floor(std::max({y[0], y[1], y[2]}) + eps)));
        for (int j = j0; j <= j1; ++j) {
            for (int i = i0; i <= i1; ++i) {
                if (raster.set(i, j)) {
                    continue;
                }
                const double l0 = ((y[1] - y[2]) * (i - x[2]) + (x[2] - x[1]) * (j - y[2])) / d;
                const double l1 = ((y[2] - y[0]) * (i - x[2]) + (x[0] - x[2]) * (j - y[2])) / d;
                const double l2 = 1.0 - l0 - l1;
                if (l0 < -eps || l1 < -eps || l2 < -eps) {
                    continue;
                }
                raster.at(i,
                          j) = {static_cast<float>(l0 * fp[0][0] + l1 * fp[1][0] + l2 * fp[2][0]),
                                static_cast<float>(l0 * fp[0][1] + l1 * fp[1][1] + l2 * fp[2][1])};
            }
        }
    };
    for (int row = 0; row < frame.rows(); ++row) {
        for (int col = 0; col < frame.cols(); ++col) {
            if (!frame.has_corners(col, row)) {
                continue;
            }
            const auto c = cell_corners(f, frame.cols(), col, row);
            const std::array<std::array<double, 2>, 4> fc = {{{col - 0.5, row - 0.5},
                                                              {col + 0.5, row - 0.5},
                                                              {col + 0.5, row + 0.5},
                                                              {col - 0.5, row + 0.5}}};
            const double lo = std::min({c[0][0], c[1][0], c[2][0], c[3][0]});
            const double hi = std::max({c[0][0], c[1][0], c[2][0], c[3][0]});
            for (const double turn : {-360.0, 0.0, 360.0}) {
                if (lo + turn > raster.bounds[2] || hi + turn < raster.bounds[0]) {
                    continue;
                }
                const std::array<double, 2> first[3] = {c[0], c[1], c[2]};
                const std::array<double, 2> first_f[3] = {fc[0], fc[1], fc[2]};
                const std::array<double, 2> second[3] = {c[0], c[2], c[3]};
                const std::array<double, 2> second_f[3] = {fc[0], fc[2], fc[3]};
                triangle(first, first_f, turn);
                triangle(second, second_f, turn);
            }
        }
    }
    // One ring more: each point in no cell next to one that is (the eight round it), so that
    // the cells reach their edges between the points: from its neighbours, 2 a - b along
    // each line through two of them, else (none such) a
    Raster grown = raster;
    const auto inside = [&](int i, int j) {
        return i >= 0 && j >= 0 && i < raster.width && j < raster.height && raster.set(i, j);
    };
    for (int j = 0; j < raster.height; ++j) {
        for (int i = 0; i < raster.width; ++i) {
            if (raster.set(i, j)) {
                continue;
            }
            double lines[2] = {0.0, 0.0};
            int line_count = 0;
            double near[2] = {0.0, 0.0};
            int near_count = 0;
            for (int dj = -1; dj <= 1; ++dj) {
                for (int di = -1; di <= 1; ++di) {
                    if ((di == 0 && dj == 0) || !inside(i + di, j + dj)) {
                        continue;
                    }
                    const std::array<float, 2> a = raster.at(i + di, j + dj);
                    if (inside(i + 2 * di, j + 2 * dj)) {
                        const std::array<float, 2> b = raster.at(i + 2 * di, j + 2 * dj);
                        lines[0] += 2.0 * a[0] - b[0];
                        lines[1] += 2.0 * a[1] - b[1];
                        ++line_count;
                    } else {
                        near[0] += a[0];
                        near[1] += a[1];
                        ++near_count;
                    }
                }
            }
            if (line_count > 0) {
                grown.at(i, j) = {static_cast<float>(lines[0] / line_count),
                                  static_cast<float>(lines[1] / line_count)};
            } else if (near_count > 0) {
                grown.at(i, j) = {static_cast<float>(near[0] / near_count),
                                  static_cast<float>(near[1] / near_count)};
            }
        }
    }
    raster = std::move(grown);
}

} // namespace

// ----------------------------------------------------------------- frames

GridFrame::GridFrame(Frame frame, int rows, int cols)
    : frame_(std::move(frame)), rows_(rows), cols_(cols) {
    if (rows < 1 || cols < 1) {
        throw std::invalid_argument("a grid needs at least one row and one column");
    }
    if (auto* f = std::get_if<LonLatFrame>(&frame_)) {
        if (!finite({f->lon0, f->lat0, f->dlon, f->dlat}) || f->dlon == 0.0 || f->dlat == 0.0) {
            throw std::invalid_argument("a lon/lat grid frame needs numbers lon0 and lat0, and "
                                        "dlon and dlat other than 0");
        }
        const double span = cols * std::abs(f->dlon);
        wrap_cols_ = std::abs(span - 360.0) <= WRAP_TOLERANCE;
        const double west = std::min(f->lon0 - f->dlon / 2.0, f->lon0 + (cols - 0.5) * f->dlon);
        seam_ = west - std::max(360.0 - span, 0.0) / 2.0;
    } else if (auto* l = std::get_if<LocalFrame>(&frame_)) {
        if (!finite({l->origin_lon, l->origin_lat, l->azimuth, l->y_sign, l->x0, l->y0, l->dx,
                     l->dy}) ||
            std::abs(l->origin_lat) > 90.0 || l->dx == 0.0 || l->dy == 0.0) {
            throw std::invalid_argument("a local grid frame needs numbers, its origin's latitude "
                                        "-90 to 90, dx and dy other than 0");
        }
        l->y_sign = l->y_sign >= 0.0 ? 1.0 : -1.0;
    } else if (auto* p = std::get_if<PolarFrame>(&frame_)) {
        if (!finite(
                {p->center_lon, p->center_lat, p->range0, p->drange, p->azimuth0, p->dazimuth}) ||
            std::abs(p->center_lat) > 90.0 || p->drange == 0.0 || p->dazimuth == 0.0) {
            throw std::invalid_argument("a polar grid frame needs numbers, its centre's latitude "
                                        "-90 to 90, drange and dazimuth other than 0");
        }
        const double span = rows * std::abs(p->dazimuth);
        wrap_rows_ = std::abs(span - 360.0) <= WRAP_TOLERANCE;
        gap_ = std::max(360.0 - span, 0.0);
    } else {
        auto& c = std::get<CornerFrame>(frame_);
        const std::size_t n =
            static_cast<std::size_t>(rows + 1) * static_cast<std::size_t>(cols + 1);
        if (c.lons.size() != n || c.lats.size() != n) {
            throw std::invalid_argument("a corner grid frame needs (rows + 1) x (cols + 1) "
                                        "longitudes and latitudes");
        }
        for (std::size_t k = 0; k < n; ++k) {
            if (!std::isfinite(c.lons[k]) || !std::isfinite(c.lats[k])) {
                c.lons[k] = NaN; // a null corner
                c.lats[k] = NaN;
            } else if (std::abs(c.lats[k]) > 90.0) {
                throw std::invalid_argument("a corner grid frame's latitudes must be -90 to 90");
            }
        }
    }
}

double GridFrame::azimuth_start() const {
    if (const auto* f = std::get_if<PolarFrame>(&frame_)) {
        return std::abs(f->dazimuth) / 2.0 + gap_ / 2.0;
    }
    return 0.0;
}

std::array<double, 2> GridFrame::cell_position(double lon, double lat) const {
    if (const auto* f = std::get_if<LonLatFrame>(&frame_)) {
        const double taken = seam_ + mod(lon - seam_, 360.0);
        return {(taken - f->lon0) / f->dlon, (lat - f->lat0) / f->dlat};
    }
    if (const auto* f = std::get_if<LocalFrame>(&frame_)) {
        const gl::GeodesicInverse g = gl::wgs84_inverse(f->origin_lon, f->origin_lat, lon, lat);
        const double angle = radians(g.azimuth - f->azimuth);
        const double x = g.distance * std::cos(angle);
        const double y = f->y_sign * g.distance * std::sin(angle);
        return {(x - f->x0) / f->dx, (y - f->y0) / f->dy};
    }
    if (const auto* f = std::get_if<PolarFrame>(&frame_)) {
        const gl::GeodesicInverse g = gl::wgs84_inverse(f->center_lon, f->center_lat, lon, lat);
        const double width = std::abs(f->dazimuth);
        const double sign = f->dazimuth > 0.0 ? 1.0 : -1.0;
        const double start = azimuth_start();
        const double u = mod(sign * (g.azimuth - f->azimuth0) + start, 360.0) - start;
        return {(g.distance - f->range0) / f->drange, u / width};
    }
    return {NaN, NaN};
}

std::array<double, 2> GridFrame::cell_lonlat(double fx, double fy) const {
    if (const auto* f = std::get_if<LonLatFrame>(&frame_)) {
        return {f->lon0 + fx * f->dlon, f->lat0 + fy * f->dlat};
    }
    if (const auto* f = std::get_if<LocalFrame>(&frame_)) {
        const double x = f->x0 + fx * f->dx;
        const double y = (f->y0 + fy * f->dy) * f->y_sign;
        const gl::LonLat p =
            gl::wgs84_forward(f->origin_lon, f->origin_lat,
                              f->azimuth + degrees_of(std::atan2(y, x)), std::hypot(x, y));
        return {p.lon, p.lat};
    }
    if (const auto* f = std::get_if<PolarFrame>(&frame_)) {
        const gl::LonLat p =
            gl::wgs84_forward(f->center_lon, f->center_lat, f->azimuth0 + fy * f->dazimuth,
                              f->range0 + fx * f->drange);
        return {p.lon, p.lat};
    }
    // Bilinear between the cell's corners
    const auto& f = std::get<CornerFrame>(frame_);
    const double x = fx + 0.5;
    const double y = fy + 0.5;
    const int col =
        std::clamp(static_cast<int>(std::floor(std::isfinite(x) ? x : 0.0)), 0, cols_ - 1);
    const int row =
        std::clamp(static_cast<int>(std::floor(std::isfinite(y) ? y : 0.0)), 0, rows_ - 1);
    const double u = x - col;
    const double v = y - row;
    const auto at = [&](int c, int r) {
        return static_cast<std::size_t>(r) * static_cast<std::size_t>(cols_ + 1) +
               static_cast<std::size_t>(c);
    };
    const double lon00 = f.lons[at(col, row)];
    const double lon01 = lon00 + gm::wrap_180(f.lons[at(col + 1, row)] - lon00);
    const double lon10 = lon00 + gm::wrap_180(f.lons[at(col, row + 1)] - lon00);
    const double lon11 = lon00 + gm::wrap_180(f.lons[at(col + 1, row + 1)] - lon00);
    const double lon =
        (1.0 - v) * ((1.0 - u) * lon00 + u * lon01) + v * ((1.0 - u) * lon10 + u * lon11);
    const double lat =
        (1.0 - v) * ((1.0 - u) * f.lats[at(col, row)] + u * f.lats[at(col + 1, row)]) +
        v * ((1.0 - u) * f.lats[at(col, row + 1)] + u * f.lats[at(col + 1, row + 1)]);
    return {lon, lat};
}

std::optional<std::pair<int, int>> GridFrame::cell_at(double fx, double fy) const {
    if (!std::isfinite(fx) || !std::isfinite(fy)) {
        return std::nullopt;
    }
    double col = std::floor(fx + 0.5);
    double row = std::floor(fy + 0.5);
    if (wrap_cols_) {
        col = mod(col, cols_);
    }
    if (wrap_rows_) {
        row = mod(row, rows_);
    }
    if (col < 0.0 || col >= cols_ || row < 0.0 || row >= rows_) {
        return std::nullopt;
    }
    return std::pair{static_cast<int>(col), static_cast<int>(row)};
}

bool GridFrame::has_corners(int col, int row) const {
    const auto* f = std::get_if<CornerFrame>(&frame_);
    if (f == nullptr) {
        return true;
    }
    for (const int r : {row, row + 1}) {
        for (const int c : {col, col + 1}) {
            const std::size_t k =
                static_cast<std::size_t>(r) * static_cast<std::size_t>(cols_ + 1) +
                static_cast<std::size_t>(c);
            if (std::isnan(f->lons[k])) {
                return false;
            }
        }
    }
    return true;
}

std::optional<std::array<double, 4>> GridFrame::bounds() const {
    if (const auto* f = std::get_if<LonLatFrame>(&frame_)) {
        const double span = cols_ * std::abs(f->dlon);
        const double a = f->lat0 - f->dlat / 2.0;
        const double b = f->lat0 + (rows_ - 0.5) * f->dlat;
        const double south = std::clamp(std::min(a, b), -90.0, 90.0);
        const double north = std::clamp(std::max(a, b), -90.0, 90.0);
        if (span >= 360.0 - WRAP_TOLERANCE) {
            return std::array<double, 4>{-180.0, south, 180.0, north};
        }
        const double west = gm::wrap_lon(seam_ + (360.0 - span) / 2.0);
        return std::array<double, 4>{west, south, west + span, north};
    }
    std::vector<std::array<double, 2>> spans;
    double south = 90.0;
    double north = -90.0;
    if (corners()) {
        const auto& f = std::get<CornerFrame>(frame_);
        for (int row = 0; row < rows_; ++row) {
            for (int col = 0; col < cols_; ++col) {
                if (!has_corners(col, row)) {
                    continue;
                }
                const auto c = cell_corners(f, cols_, col, row);
                spans.push_back({std::min({c[0][0], c[1][0], c[2][0], c[3][0]}),
                                 std::max({c[0][0], c[1][0], c[2][0], c[3][0]})});
                for (const auto& p : c) {
                    south = std::min(south, p[1]);
                    north = std::max(north, p[1]);
                }
            }
        }
        if (spans.empty()) {
            return std::nullopt;
        }
        const std::array<double, 2> lon = lon_cover(spans);
        return std::array<double, 4>{lon[0], south, lon[1], north};
    }
    // A local or polar frame: from a lattice over its cells, a little wider (the edges bulge
    // between its points)
    const int n = BOUNDS_STEPS;
    std::vector<std::array<double, 2>> points(static_cast<std::size_t>((n + 1) * (n + 1)));
    double step_lat = 0.0;
    double step_lon = 0.0;
    for (int j = 0; j <= n; ++j) {
        for (int i = 0; i <= n; ++i) {
            const auto p = cell_lonlat(-0.5 + cols_ * static_cast<double>(i) / n,
                                       -0.5 + rows_ * static_cast<double>(j) / n);
            points[static_cast<std::size_t>(j * (n + 1) + i)] = p;
            south = std::min(south, p[1]);
            north = std::max(north, p[1]);
        }
    }
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            const std::size_t k[4] = {static_cast<std::size_t>(j * (n + 1) + i),
                                      static_cast<std::size_t>(j * (n + 1) + i + 1),
                                      static_cast<std::size_t>((j + 1) * (n + 1) + i),
                                      static_cast<std::size_t>((j + 1) * (n + 1) + i + 1)};
            const double first = gm::wrap_lon(points[k[0]][0]);
            double lo = first;
            double hi = first;
            for (const std::size_t q : k) {
                const double lon = first + gm::wrap_180(points[q][0] - first);
                lo = std::min(lo, lon);
                hi = std::max(hi, lon);
                step_lat = std::max(step_lat, std::abs(points[q][1] - points[k[0]][1]));
            }
            step_lon = std::max(step_lon, hi - lo);
            spans.push_back({lo, hi});
        }
    }
    const double pad_lat = 0.05 * step_lat + 1e-9;
    const double pad_lon = 0.05 * step_lon + 1e-9;
    south = std::max(south - pad_lat, -90.0);
    north = std::min(north + pad_lat, 90.0);
    bool round = false;
    for (const double pole : {90.0, -90.0}) {
        const auto [fx, fy] = cell_position(0.0, pole);
        const bool in_x = wrap_cols_ || (fx >= -0.5 && fx <= cols_ - 0.5);
        const bool in_y = wrap_rows_ || (fy >= -0.5 && fy <= rows_ - 0.5);
        if (in_x && in_y) {
            round = true;
            (pole > 0.0 ? north : south) = pole;
        }
    }
    std::array<double, 2> lon = lon_cover(spans);
    if (round || lon[1] - lon[0] + 2.0 * pad_lon >= 360.0) {
        return std::array<double, 4>{-180.0, south, 180.0, north};
    }
    const double west = gm::wrap_lon(lon[0] - pad_lon);
    return std::array<double, 4>{west, south, west + (lon[1] - lon[0]) + 2.0 * pad_lon, north};
}

std::array<double, 2> lon_cover(std::vector<std::array<double, 2>> spans) {
    if (spans.empty()) {
        return {-180.0, 180.0};
    }
    for (auto& s : spans) {
        const double length = s[1] - s[0];
        if (!(length < 360.0)) {
            return {-180.0, 180.0};
        }
        const double lo = gm::wrap_lon(s[0]);
        s = {lo, lo + length};
    }
    std::sort(spans.begin(), spans.end());
    std::vector<std::array<double, 2>> merged;
    for (const auto& s : spans) {
        if (!merged.empty() && s[0] <= merged.back()[1]) {
            merged.back()[1] = std::max(merged.back()[1], s[1]);
        } else {
            merged.push_back(s);
        }
    }
    // The last one may reach round past 180, over the first ones
    const double reach = merged.back()[1] - 360.0;
    double best = 0.0; // the widest gap, and where it ends
    double gap_end = 0.0;
    for (std::size_t i = 0; i < merged.size(); ++i) {
        double start = merged[i][1];
        double end = 0.0;
        if (i + 1 < merged.size()) {
            end = merged[i + 1][0];
            start = std::max(start, reach);
        } else {
            end = merged[0][0] + 360.0;
        }
        if (end - start > best) {
            best = end - start;
            gap_end = end;
        }
    }
    if (!(best > 0.0)) {
        return {-180.0, 180.0};
    }
    const double west = gm::wrap_lon(gap_end);
    return {west, west + 360.0 - best};
}

// ----------------------------------------------------------------- texture

std::optional<float> GridTexture::level(long long cell) const {
    const std::uint32_t word = get_word(pixels, cell);
    if (word == NONE) {
        return std::nullopt;
    }
    return std::bit_cast<float>(word);
}

std::optional<std::array<float, 2>> GridTexture::raster_point(int i, int j) const {
    if (raster_kind == RASTER_NONE || i < 0 || j < 0 || i >= raster_width || j >= raster_height) {
        return std::nullopt;
    }
    const long long first = static_cast<long long>(raster_row) * pixels.width +
                            2LL * (static_cast<long long>(j) * raster_width + i);
    const std::uint32_t a = get_word(pixels, first);
    const std::uint32_t b = get_word(pixels, first + 1);
    if (a == NONE || b == NONE) {
        return std::nullopt;
    }
    return std::array<float, 2>{std::bit_cast<float>(a), std::bit_cast<float>(b)};
}

std::optional<std::array<double, 2>> GridTexture::raster_at(double lon, double lat) const {
    if (raster_kind == RASTER_NONE || !std::isfinite(lon) || !std::isfinite(lat)) {
        return std::nullopt;
    }
    const auto& b = raster_bounds;
    const double wrapped = gm::wrap_lon(lon);
    for (const double at : {wrapped, wrapped + 360.0}) {
        if (at < b[0] || at > b[2] || lat < b[1] || lat > b[3]) {
            continue;
        }
        const double x = (at - b[0]) / (b[2] - b[0]) * (raster_width - 1);
        const double y = (b[3] - lat) / (b[3] - b[1]) * (raster_height - 1);
        const int i = std::min(static_cast<int>(std::floor(x)), raster_width - 2);
        const int j = std::min(static_cast<int>(std::floor(y)), raster_height - 2);
        const auto p00 = raster_point(i, j);
        const auto p10 = raster_point(i + 1, j);
        const auto p01 = raster_point(i, j + 1);
        const auto p11 = raster_point(i + 1, j + 1);
        if (!p00 || !p10 || !p01 || !p11) {
            return std::nullopt;
        }
        const double wx = x - i;
        const double wy = y - j;
        std::array<double, 2> out{};
        for (std::size_t v = 0; v < 2; ++v) {
            const double top = (1.0 - wx) * (*p00)[v] + wx * (*p10)[v];
            const double bottom = (1.0 - wx) * (*p01)[v] + wx * (*p11)[v];
            out[v] = (1.0 - wy) * top + wy * bottom;
        }
        return out;
    }
    return std::nullopt;
}

GridTexture grid_texture(const GridFrame& frame, std::span<const float> levels,
                         std::span<const gd::Rgba> colours, const gd::Rgba& below, bool ground) {
    if (static_cast<long long>(levels.size()) != frame.cells()) {
        throw std::invalid_argument("a grid needs rows x cols levels");
    }
    if (colours.empty() || colours.size() > static_cast<std::size_t>(MAX_COLOURS)) {
        throw std::invalid_argument("a grid needs 1 to " + std::to_string(MAX_COLOURS) +
                                    " colours");
    }
    const long long width = TEXTURE_WIDTH;
    GridTexture out;
    out.table_row = static_cast<int>((frame.cells() + width - 1) / width);
    out.colours = static_cast<int>(colours.size());
    Raster raster;
    const std::optional<std::array<double, 4>> bounds =
        ground && frame.frame().index() != 0 ? frame.bounds() : std::nullopt;
    if (bounds) {
        raster.bounds = *bounds;
        // Not a point or a line
        raster.bounds[2] = std::max(raster.bounds[2], raster.bounds[0] + 1e-9);
        raster.bounds[3] = std::max(raster.bounds[3], raster.bounds[1] + 1e-9);
        if (frame.corners()) {
            // About CORNER_RASTER points a cell each way, as wide as the bounds are
            long long cells = 0;
            for (int row = 0; row < frame.rows(); ++row) {
                for (int col = 0; col < frame.cols(); ++col) {
                    cells += frame.has_corners(col, row) ? 1 : 0;
                }
            }
            const double middle = radians(0.5 * (raster.bounds[1] + raster.bounds[3]));
            const double across =
                (raster.bounds[2] - raster.bounds[0]) * std::max(std::cos(middle), 0.01);
            const double down = raster.bounds[3] - raster.bounds[1];
            const double points = static_cast<double>(cells) * CORNER_RASTER * CORNER_RASTER;
            raster.width =
                std::clamp(static_cast<int>(std::lround(std::sqrt(points * across / down))) + 1, 2,
                           MAX_RASTER);
            raster.height =
                std::clamp(static_cast<int>(std::lround(std::sqrt(points * down / across))) + 1, 2,
                           MAX_RASTER);
        } else {
            raster.width = RASTER_POINTS;
            raster.height = RASTER_POINTS;
        }
        raster.values.assign(
            static_cast<std::size_t>(raster.width) * raster.height,
            {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN()});
        if (const auto* polar = std::get_if<PolarFrame>(&frame.frame())) {
            out.raster_kind = RASTER_POLAR;
            for (int j = 0; j < raster.height; ++j) {
                for (int i = 0; i < raster.width; ++i) {
                    const gl::GeodesicInverse g = gl::wgs84_inverse(
                        polar->center_lon, polar->center_lat, raster.lon(i), raster.lat(j));
                    const double a = radians(g.azimuth);
                    raster.at(i, j) = {static_cast<float>(g.distance * std::sin(a)),
                                       static_cast<float>(g.distance * std::cos(a))};
                }
            }
        } else if (frame.corners()) {
            out.raster_kind = RASTER_CELLS;
            rasterize_corners(frame, raster);
        } else {
            out.raster_kind = RASTER_CELLS;
            for (int j = 0; j < raster.height; ++j) {
                for (int i = 0; i < raster.width; ++i) {
                    const auto [fx, fy] = frame.cell_position(raster.lon(i), raster.lat(j));
                    raster.at(i, j) = {static_cast<float>(fx), static_cast<float>(fy)};
                }
            }
        }
        out.raster_row = out.table_row + 1;
        out.raster_width = raster.width;
        out.raster_height = raster.height;
        out.raster_bounds = raster.bounds;
    }
    const long long raster_texels = 2LL * raster.width * raster.height;
    const int height = out.raster_kind == RASTER_NONE
                           ? out.table_row + 1
                           : out.raster_row + static_cast<int>((raster_texels + width - 1) / width);
    out.pixels.width = TEXTURE_WIDTH;
    out.pixels.height = height;
    out.pixels.rgba.assign(static_cast<std::size_t>(width) * height * 4, 0);
    for (long long cell = 0; cell < frame.cells(); ++cell) {
        const int col = static_cast<int>(cell % frame.cols());
        const int row = static_cast<int>(cell / frame.cols());
        const bool drawn = frame.has_corners(col, row);
        put_word(out.pixels, cell, drawn ? word_of(levels[static_cast<std::size_t>(cell)]) : NONE);
    }
    const long long table = static_cast<long long>(out.table_row) * width;
    for (std::size_t k = 0; k <= colours.size(); ++k) {
        const gd::Rgba& c = k < colours.size() ? colours[k] : below;
        const std::size_t at = static_cast<std::size_t>(table + static_cast<long long>(k)) * 4;
        for (std::size_t b = 0; b < 4; ++b) {
            out.pixels.rgba[at + b] = byte_of(c[b]);
        }
    }
    if (out.raster_kind != RASTER_NONE) {
        const long long first = static_cast<long long>(out.raster_row) * width;
        for (std::size_t p = 0; p < raster.values.size(); ++p) {
            const auto& v = raster.values[p];
            const bool none = std::isnan(v[0]) || std::isnan(v[1]);
            put_word(out.pixels, first + 2 * static_cast<long long>(p),
                     none ? NONE : word_of(v[0]));
            put_word(out.pixels, first + 2 * static_cast<long long>(p) + 1,
                     none ? NONE : word_of(v[1]));
        }
    }
    return out;
}

std::optional<int> colour_index(float level, int colours) {
    if (std::isnan(level)) {
        return std::nullopt;
    }
    if (level < 0.0f) {
        return colours;
    }
    const float scaled = std::floor(std::min(level, 2.0f) * static_cast<float>(colours));
    return std::min(static_cast<int>(scaled), colours - 1);
}

std::optional<float> blended_level(const GridFrame& frame, const GridTexture& texture, double fx,
                                   double fy) {
    // As the shader: the differences from the nearest cell's level, so that equal levels stay
    // exact (from the first of the four with a level where the nearest has none)
    std::optional<float> nearest;
    if (const auto cell = frame.cell_at(fx, fy)) {
        nearest = texture.level(static_cast<long long>(cell->second) * frame.cols() + cell->first);
    }
    const double cols = frame.cols();
    const double rows = frame.rows();
    const double c0 = std::clamp(std::floor(fx), -1.0, cols - 1.0);
    const double r0 = std::clamp(std::floor(fy), -1.0, rows - 1.0);
    const double wx = std::clamp(fx - c0, 0.0, 1.0);
    const double wy = std::clamp(fy - r0, 0.0, 1.0);
    double total = 0.0;
    double weight = 0.0;
    for (int k = 0; k < 4; ++k) {
        double c = c0 + k % 2;
        double r = r0 + k / 2;
        if (frame.wrap_cols()) {
            c = mod(c, cols);
        }
        if (frame.wrap_rows()) {
            r = mod(r, rows);
        }
        if (c < 0.0 || r < 0.0 || c >= cols || r >= rows) {
            continue;
        }
        const auto value =
            texture.level(static_cast<long long>(r) * frame.cols() + static_cast<long long>(c));
        if (!value) {
            continue;
        }
        if (!nearest) {
            nearest = *value;
        }
        const double w = (k % 2 == 1 ? wx : 1.0 - wx) * (k / 2 == 1 ? wy : 1.0 - wy);
        total += w * (*value - *nearest);
        weight += w;
    }
    if (!(weight > 0.0)) {
        return std::nullopt;
    }
    return static_cast<float>(*nearest + total / weight);
}

// ----------------------------------------------------------------- mesh

GridMesh grid_mesh(const GridFrame& frame) {
    GridMesh mesh;
    if (frame.corners()) {
        const auto& f = std::get<CornerFrame>(frame.frame());
        mesh.width = frame.cols() + 1;
        mesh.height = frame.rows() + 1;
        for (int j = 0; j < mesh.height; ++j) {
            for (int i = 0; i < mesh.width; ++i) {
                const std::size_t k = static_cast<std::size_t>(j) * mesh.width + i;
                const bool none = std::isnan(f.lons[k]);
                mesh.lons.push_back(none ? NaN : gm::wrap_lon(f.lons[k]));
                mesh.lats.push_back(none ? NaN : f.lats[k]);
                mesh.fx.push_back(i - 0.5);
                mesh.fy.push_back(j - 0.5);
            }
        }
        for (int row = 0; row < frame.rows(); ++row) {
            for (int col = 0; col < frame.cols(); ++col) {
                mesh.quads.push_back(frame.has_corners(col, row) ? 1 : 0);
            }
        }
        return mesh;
    }
    // The steps each way: from the longest of the grid's two edges and middle that way
    const auto length = [&](bool along_x) {
        constexpr int samples = 64;
        double longest = 0.0;
        for (const double across : {0.0, 0.5, 1.0}) {
            double sum = 0.0;
            std::array<double, 2> last{};
            for (int k = 0; k <= samples; ++k) {
                const double along = static_cast<double>(k) / samples;
                const double fx = -0.5 + frame.cols() * (along_x ? along : across);
                const double fy = -0.5 + frame.rows() * (along_x ? across : along);
                const std::array<double, 2> p = frame.cell_lonlat(fx, fy);
                if (k > 0) {
                    sum += arc(last[0], last[1], p[0], std::clamp(p[1], -90.0, 90.0));
                }
                last = {p[0], std::clamp(p[1], -90.0, 90.0)};
            }
            longest = std::max(longest, sum);
        }
        return longest;
    };
    const auto steps = [](double needed) {
        return std::clamp(static_cast<int>(std::ceil(needed)), MESH_MIN_STEPS, MESH_MAX_STEPS);
    };
    const int across = steps(length(true) / MESH_DEGREES);
    double down_needed = length(false) / MESH_DEGREES;
    if (const auto* polar = std::get_if<PolarFrame>(&frame.frame())) {
        down_needed =
            std::max(down_needed, frame.rows() * std::abs(polar->dazimuth) / MESH_AZIMUTH);
    }
    const int down = steps(down_needed);
    mesh.width = across + 1;
    mesh.height = down + 1;
    for (int j = 0; j <= down; ++j) {
        for (int i = 0; i <= across; ++i) {
            const double fx = -0.5 + frame.cols() * static_cast<double>(i) / across;
            const double fy = -0.5 + frame.rows() * static_cast<double>(j) / down;
            const std::array<double, 2> p = frame.cell_lonlat(fx, fy);
            mesh.lons.push_back(gm::wrap_lon(p[0]));
            mesh.lats.push_back(std::clamp(p[1], -90.0, 90.0));
            mesh.fx.push_back(fx);
            mesh.fy.push_back(fy);
        }
    }
    return mesh;
}

std::array<double, 16> grid_constants(const GridFrame& frame, const GridTexture& texture,
                                      bool smooth, bool ground) {
    std::array<double, 16> c{};
    c[0] = frame.cols();
    c[1] = frame.rows();
    c[2] = frame.wrap_cols() ? 1.0 : 0.0;
    c[3] = frame.wrap_rows() ? 1.0 : 0.0;
    c[4] = smooth && !frame.corners() ? 1.0 : 0.0;
    c[5] = ground ? texture.raster_kind : RASTER_NONE;
    c[6] = texture.table_row;
    c[7] = texture.colours;
    c[8] = texture.raster_row;
    c[9] = texture.raster_width;
    c[10] = texture.raster_height;
    c[11] = frame.azimuth_start();
    if (!ground) {
        return c;
    }
    if (const auto* polar = std::get_if<PolarFrame>(&frame.frame())) {
        c[12] = polar->range0;
        c[13] = polar->drange;
        c[14] = polar->azimuth0;
        c[15] = polar->dazimuth;
    } else if (const auto* f = std::get_if<LonLatFrame>(&frame.frame())) {
        // The cell positions of a turn of longitudes from the seam
        const double a = (frame.seam() - f->lon0) / f->dlon;
        const double b = (frame.seam() + 360.0 - f->lon0) / f->dlon;
        c[12] = std::min(a, b);
        c[13] = frame.wrap_cols() ? frame.cols() : 360.0 / std::abs(f->dlon);
    }
    return c;
}

// ----------------------------------------------------------------- parts

GridPart::GridPart(globe_chunks::SetId id, GridFrame frame_, std::vector<float> levels_,
                   std::span<const gd::Rgba> colours, const gd::Rgba& below, bool smooth_,
                   double opacity_, const GridMesh& mesh, std::span<const double> heights,
                   bool ground_)
    : SurfacePart(std::move(id)), frame(std::move(frame_)), levels(std::move(levels_)),
      smooth(smooth_ && !frame.corners()) {
    opacity = opacity_;
    made = grid_texture(frame, levels, colours, below, ground_);
    make_mesh(mesh.width, mesh.height, mesh.lons, mesh.lats, heights, mesh.fx, mesh.fy, mesh.quads,
              ground_);
}

std::optional<long long> GridPart::cell_with_value(double fx, double fy) const {
    const auto cell = frame.cell_at(fx, fy);
    if (!cell) {
        return std::nullopt;
    }
    const long long index = static_cast<long long>(cell->second) * frame.cols() + cell->first;
    if (!made.level(index)) {
        return std::nullopt;
    }
    return index;
}

globe_tiles::GroundImage GridPart::ground_image(int texture_) const {
    globe_tiles::GroundImage out;
    out.texture = texture_;
    out.opacity = opacity;
    out.mode = gd::SURFACE_MODE_GRID;
    out.constants = grid_constants(frame, made, smooth, true);
    if (const auto* f = std::get_if<LonLatFrame>(&frame.frame())) {
        // s, t: the cell position
        out.to_image = {1.0 / f->dlon, 0.0,           -f->lon0 / f->dlon,
                        0.0,           1.0 / f->dlat, -f->lat0 / f->dlat,
                        0.0,           0.0,           1.0};
        out.bounds = *frame.bounds();
        out.seam = frame.seam();
        return out;
    }
    // s, t: the raster position
    const auto& b = made.raster_bounds;
    const double sx = (made.raster_width - 1) / (b[2] - b[0]);
    const double sy = (made.raster_height - 1) / (b[3] - b[1]);
    out.to_image = {sx, 0.0, -b[0] * sx, 0.0, -sy, b[3] * sy, 0.0, 0.0, 1.0};
    out.bounds = b;
    return out;
}

void GridPart::air_row(gd::Row& row) const {
    // tex_s, tex_t: v_st is the vertex's cell position; mode; opacity; the constants
    row[16] = 1.0;
    row[20] = 1.0;
    row[22] = static_cast<double>(gd::SURFACE_MODE_GRID);
    row[23] = opacity;
    const std::array<double, 16> c = grid_constants(frame, made, smooth, false);
    std::copy(c.begin(), c.end(), row.begin() + 28);
}

std::optional<long long> GridPart::hit_ground(double lon, double lat) const {
    if (frame.corners()) {
        const auto f = made.raster_at(lon, lat);
        return f ? cell_with_value((*f)[0], (*f)[1]) : std::nullopt;
    }
    const auto [fx, fy] = frame.cell_position(lon, lat);
    return cell_with_value(fx, fy);
}

std::optional<long long> GridPart::hit_air(double s, double t) const {
    return cell_with_value(s, t);
}

} // namespace mapglobe::globe_grids
