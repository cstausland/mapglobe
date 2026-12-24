#include <mapglobe/core/globe_depth.hpp>
#include <mapglobe/core/globe_drape.hpp>
#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_math.hpp>
#include <mapglobe/core/py.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <geodesic.h>
#include <numeric>
#include <stdexcept>

namespace mapglobe::globe_lines {

namespace gm = globe_math;
namespace gc = globe_chunks;
namespace gd = globe_device;

namespace {

const geod_geodesic& wgs84() {
    static const geod_geodesic g = [] {
        geod_geodesic init{};
        geod_init(&init, gm::WGS84_A, gm::WGS84_F);
        return init;
    }();
    return g;
}

const std::map<double, std::vector<double>>& meridian_levels() {
    static const std::map<double, std::vector<double>> levels = {
        {30.0, {30.0, 90.0}},           {20.0, {20.0, 60.0}},
        {10.0, {10.0, 30.0, 90.0}},     {5.0, {5.0, 10.0, 30.0, 90.0}},
        {2.0, {2.0, 10.0, 30.0, 90.0}}, {1.0, {1.0, 5.0, 10.0, 30.0, 90.0}}};
    return levels;
}

constexpr std::size_t NO_SEGMENT = static_cast<std::size_t>(-1);
constexpr float NOT_A_SEGMENT = 0.5e30f; // as line.vert's

constexpr char LINES_MAGIC[] = "MGLINES1"; // 8 bytes, without the terminator

template <typename T>
T read_le(std::span<const std::uint8_t> data, std::size_t offset) {
    T value;
    std::memcpy(&value, data.data() + offset, sizeof(T)); // little-endian on every target
    return value;
}

} // namespace

GeodesicInverse wgs84_inverse(double lon1, double lat1, double lon2, double lat2) {
    double s12 = 0.0;
    double azi1 = 0.0;
    double azi2 = 0.0;
    geod_inverse(&wgs84(), lat1, lon1, lat2, lon2, &s12, &azi1, &azi2);
    return {azi1, s12};
}

LonLat wgs84_forward(double lon, double lat, double azimuth, double distance) {
    double lat2 = 0.0;
    double lon2 = 0.0;
    double azi2 = 0.0;
    geod_direct(&wgs84(), lat, lon, azimuth, distance, &lat2, &lon2, &azi2);
    return {lon2, lat2};
}

// ----------------------------------------------------------------- the lines file

Lines read_lines_file(std::span<const std::uint8_t> data) {
    const std::size_t header = 8 + 8;
    if (data.size() < header || std::memcmp(data.data(), LINES_MAGIC, 8) != 0) {
        throw std::invalid_argument("not a MapGlobe lines file");
    }
    const std::uint32_t lines = read_le<std::uint32_t>(data, 8);
    const std::uint32_t points = read_le<std::uint32_t>(data, 12);
    if (data.size() != header + 4ull * lines + 8ull * points) {
        throw std::invalid_argument("a lines file of the wrong size");
    }
    Lines out;
    for (std::uint32_t i = 0; i < lines; ++i) {
        out.starts.push_back(read_le<std::int32_t>(data, header + 4ull * i));
    }
    const std::size_t at = header + 4ull * lines;
    for (std::uint32_t i = 0; i < points; ++i) {
        out.lons.push_back(read_le<float>(data, at + 4ull * i));
        out.lats.push_back(read_le<float>(data, at + 4ull * points + 4ull * i));
    }
    return out;
}

std::vector<std::uint8_t> write_lines_file(std::span<const double> lons,
                                           std::span<const double> lats,
                                           std::span<const std::int64_t> starts) {
    if (lons.size() != lats.size()) {
        throw std::invalid_argument("lons and lats differ in length");
    }
    std::vector<std::uint8_t> out(LINES_MAGIC, LINES_MAGIC + 8);
    auto put = [&out](const void* p, std::size_t n) {
        const auto* bytes = static_cast<const std::uint8_t*>(p);
        out.insert(out.end(), bytes, bytes + n);
    };
    const std::uint32_t counts[2] = {static_cast<std::uint32_t>(starts.size()),
                                     static_cast<std::uint32_t>(lons.size())};
    put(counts, sizeof(counts));
    for (std::int64_t s : starts) {
        const std::int32_t v = static_cast<std::int32_t>(s);
        put(&v, 4);
    }
    for (double v : lons) {
        const float f = static_cast<float>(v);
        put(&f, 4);
    }
    for (double v : lats) {
        const float f = static_cast<float>(v);
        put(&f, 4);
    }
    return out;
}

// ----------------------------------------------------------------- paths

Segments segment_points(std::span<const float> instances) {
    const std::size_t n = instances.size() / gd::LINE_INSTANCE_FLOATS;
    Segments out;
    for (std::size_t i = 0; i < n; ++i) {
        const float* row = instances.data() + i * gd::LINE_INSTANCE_FLOATS;
        if (row[12] > NOT_A_SEGMENT && row[0] < NOT_A_SEGMENT) {
            continue; // another chunk's segment, here for the join only
        }
        auto at = [&](int k) {
            return static_cast<double>(row[k]);
        };
        out.starts.push_back({at(0) + at(3), at(1) + at(4), at(2) + at(5)});
        out.ends.push_back({at(6) + at(9), at(7) + at(10), at(8) + at(11)});
        out.start_measures.push_back(at(14) + at(15));
        out.end_measures.push_back(at(16) + at(17));
    }
    return out;
}

void cut_segments(Segments& segments, const gc::MeasureRange& range) {
    Segments kept;
    for (std::size_t k = 0; k < segments.starts.size(); ++k) {
        const double ma = segments.start_measures[k];
        const double mb = segments.end_measures[k];
        if (!(range.from < range.to && mb > range.from && ma < range.to)) {
            continue;
        }
        double t0 = 0.0;
        double t1 = 1.0;
        if (mb > ma) {
            t0 = std::max(0.0, (range.from - ma) / (mb - ma));
            t1 = std::min(1.0, (range.to - ma) / (mb - ma));
        }
        const Vec3 a = segments.starts[k];
        const Vec3 step = segments.ends[k] - a;
        kept.starts.push_back(a + step * t0);
        kept.ends.push_back(a + step * t1);
        kept.start_measures.push_back(ma + (mb - ma) * t0);
        kept.end_measures.push_back(ma + (mb - ma) * t1);
    }
    segments = std::move(kept);
}

double wrap_difference(double d) {
    return py::mod(d + 180.0, 360.0) - 180.0;
}

double mercator_y(double lat) {
    lat = std::max(-MERCATOR_MAX_LAT, std::min(MERCATOR_MAX_LAT, lat));
    return std::log(std::tan(py::radians(45.0 + 0.5 * lat)));
}

PathSegment::PathSegment(double lon_a, double lat_a, double lon_b, double lat_b,
                         const std::string& path)
    : lon_a_(lon_a), lat_a_(lat_a), dlon_(lon_b - lon_a), dlat_(lat_b - lat_a) {
    if (path == "geodesic") {
        kind_ = Kind::GEODESIC;
        const GeodesicInverse g = wgs84_inverse(lon_a, lat_a, lon_b, lat_b);
        azimuth_ = g.azimuth;
        length_ = g.distance;
    } else if (path == "rhumb") {
        kind_ = Kind::RHUMB;
        dlon_ = wrap_difference(dlon_);
        ya_ = mercator_y(lat_a);
        yb_ = mercator_y(lat_b);
    } else if (path == "straight") {
        kind_ = Kind::STRAIGHT;
    }
}

std::int64_t PathSegment::pieces(double step) const {
    if (kind_ == Kind::STRAIGHT) {
        return 1;
    }
    const double size = kind_ == Kind::GEODESIC ? length_ / (step * METRES_PER_DEGREE)
                                                : std::max(std::abs(dlon_), std::abs(dlat_)) / step;
    return std::max<std::int64_t>(1, static_cast<std::int64_t>(std::ceil(size)));
}

std::array<double, 2> PathSegment::at(double f) const {
    if (f == 0.0) {
        return {lon_a_, lat_a_};
    }
    if (kind_ == Kind::GEODESIC) {
        const LonLat q = wgs84_forward(lon_a_, lat_a_, azimuth_, length_ * f);
        return {q.lon, q.lat};
    }
    if (kind_ == Kind::RHUMB) {
        return {lon_a_ + dlon_ * f,
                py::degrees(2.0 * std::atan(std::exp(ya_ + (yb_ - ya_) * f))) - 90.0};
    }
    return {lon_a_ + dlon_ * f, lat_a_ + dlat_ * f};
}

Densified densify_path(std::span<const double> lons, std::span<const double> lats,
                       std::span<const double> heights, std::span<const std::int64_t> starts,
                       double step, const std::string& path, std::span<const double> measures) {
    const std::size_t count = lons.size();
    auto height_at = [&](std::size_t i) {
        return heights.size() == 1 ? heights[0] : heights[i];
    };
    const bool measured = !measures.empty();
    Densified out;
    for (std::size_t p = 0; p < starts.size(); ++p) {
        const std::size_t start = static_cast<std::size_t>(starts[p]);
        const std::size_t end =
            p + 1 < starts.size() ? static_cast<std::size_t>(starts[p + 1]) : count;
        if (end < start + 2) {
            continue; // parts of fewer than two points are dropped
        }
        out.starts.push_back(static_cast<std::int64_t>(out.lons.size()));
        for (std::size_t a = start; a + 1 < end; ++a) {
            const std::size_t b = a + 1;
            const PathSegment segment(lons[a], lats[a], lons[b], lats[b], path);
            const std::int64_t pieces = segment.pieces(step);
            for (std::int64_t k = 0; k < pieces; ++k) {
                const double f = static_cast<double>(k) / static_cast<double>(pieces);
                const std::array<double, 2> point = segment.at(f);
                out.lons.push_back(point[0]);
                out.lats.push_back(point[1]);
                out.heights.push_back(height_at(a) + (height_at(b) - height_at(a)) * f);
                if (measured) {
                    out.measures.push_back(measures[a] + (measures[b] - measures[a]) * f);
                }
            }
        }
        // Each part's own last point closes it (exactly, whatever the path).
        out.lons.push_back(lons[end - 1]);
        out.lats.push_back(lats[end - 1]);
        out.heights.push_back(height_at(end - 1));
        if (measured) {
            out.measures.push_back(measures[end - 1]);
        }
    }
    return out;
}

Densified densify(std::span<const double> lons, std::span<const double> lats,
                  std::span<const std::int64_t> starts, double step) {
    const double zero[1] = {0.0};
    return densify_path(lons, lats, zero, starts, step, "lonlat");
}

// ----------------------------------------------------------------- line sets

LineSet::LineSet(gc::SetId id, std::span<const double> lons, std::span<const double> lats,
                 std::span<const std::int64_t> starts, const LineStyle& style_,
                 std::span<const double> heights, double densify_step, const std::string& path_,
                 const HeightBase& base, std::span<const double> measures, bool whole_)
    : ChunkedSet(std::move(id)), style(style_), path(path_), whole(whole_) {
    const std::size_t n = lons.size();
    std::vector<double> all(n);
    for (std::size_t i = 0; i < n; ++i) {
        all[i] = heights.size() == 1 ? heights[0] : heights[i];
    }
    bool zero = true;
    for (double h : all) {
        zero = zero && h == 0.0;
    }
    ground = path != "straight" && zero && !base;
    height = n ? *std::min_element(all.begin(), all.end()) : 0.0;
    double highest = n ? *std::max_element(all.begin(), all.end()) : 0.0;
    build(lons, lats, starts, all, measures, densify_step, base, height, highest);
    low = height - sag;
    high = highest + lift;
    finish();
}

void LineSet::build(std::span<const double> lons_in, std::span<const double> lats_in,
                    std::span<const std::int64_t> starts_in, std::span<const double> heights_in,
                    std::span<const double> measures_in, double densify_step,
                    const HeightBase& base, double& lowest, double& highest) {
    Densified d =
        densify_path(lons_in, lats_in, heights_in, starts_in, densify_step, path, measures_in);
    if (base && !d.heights.empty()) {
        // The heights as they count, at every densified point
        base(d.lons, d.lats, d.heights);
        lowest = *std::min_element(d.heights.begin(), d.heights.end());
        highest = *std::max_element(d.heights.begin(), d.heights.end());
    }
    const std::size_t count = d.lons.size();
    if (count < 2) {
        return;
    }
    // Which points start a segment: all but the last point of each part.
    std::vector<bool> is_start(count, true);
    for (std::size_t p = 0; p < d.starts.size(); ++p) {
        const std::size_t end =
            p + 1 < d.starts.size() ? static_cast<std::size_t>(d.starts[p + 1]) : count;
        is_start[end - 1] = false;
    }
    std::vector<std::size_t> first;
    for (std::size_t i = 0; i < count; ++i) {
        if (is_start[i]) {
            first.push_back(i);
        }
    }
    std::vector<double> sag_of(first.size());
    std::vector<double> lift_of(count, 0.0);
    for (std::size_t k = 0; k < first.size(); ++k) {
        const std::size_t i = first[k];
        const Vec3 fa = gm::geodetic_to_ecef_scalar(d.lons[i], d.lats[i], 0.0);
        const Vec3 fb = gm::geodetic_to_ecef_scalar(d.lons[i + 1], d.lats[i + 1], 0.0);
        const double chord = norm(fb - fa);
        sag_of[k] = chord * chord / (8.0 * gm::WGS84_B);
    }
    if (path == "straight") {
        sag = *std::max_element(sag_of.begin(), sag_of.end());
    } else {
        for (std::size_t k = 0; k < first.size(); ++k) {
            lift_of[first[k]] = std::max(lift_of[first[k]], sag_of[k]);
            lift_of[first[k] + 1] = std::max(lift_of[first[k] + 1], sag_of[k]);
        }
        lift = *std::max_element(lift_of.begin(), lift_of.end());
    }
    points.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        points[i] = gm::geodetic_to_ecef_scalar(d.lons[i], d.lats[i], d.heights[i] + lift_of[i]);
    }
    point_starts = d.starts;
    point_measures = std::move(d.measures);
    std::vector<Vec3> a(first.size());
    std::vector<Vec3> b(first.size());
    std::vector<double> length(first.size());
    for (std::size_t k = 0; k < first.size(); ++k) {
        a[k] = points[first[k]];
        b[k] = points[first[k] + 1];
        length[k] = norm(b[k] - a[k]);
    }
    // Distance along each part, restarting at each part.
    std::vector<std::size_t> part_of(first.size());
    for (std::size_t k = 0; k < first.size(); ++k) {
        const auto it =
            std::upper_bound(d.starts.begin(), d.starts.end(), static_cast<std::int64_t>(first[k]));
        part_of[k] = static_cast<std::size_t>(it - d.starts.begin()) - 1;
    }
    std::vector<double> cumulative(first.size());
    double running = 0.0;
    for (std::size_t k = 0; k < first.size(); ++k) {
        running += length[k];
        cumulative[k] = running;
    }
    std::vector<double> part_offset(d.starts.size(), 0.0);
    std::vector<bool> seen(d.starts.size(), false);
    for (std::size_t k = 0; k < first.size(); ++k) {
        if (!seen[part_of[k]]) {
            seen[part_of[k]] = true;
            part_offset[part_of[k]] = cumulative[k] - length[k];
        }
    }
    std::vector<double> dist_a(first.size());
    std::vector<double> dist_b(first.size());
    for (std::size_t k = 0; k < first.size(); ++k) {
        dist_a[k] = (cumulative[k] - length[k]) - part_offset[part_of[k]]; // exactly 0 at a start
        dist_b[k] = dist_a[k] + length[k];
    }
    segment_count = first.size();
    // The segments before and after each on its line. A closed line's last comes before its
    // first (not a measured one's: its range may leave out either). Lines on the ground keep
    // square ends where chunks meet: the flat look stays the same to the pixel.
    std::vector<std::size_t> before(first.size(), NO_SEGMENT);
    std::vector<std::size_t> after(first.size(), NO_SEGMENT);
    for (std::size_t k = 0, part = 0; !ground && k < first.size(); ++k) {
        if (k > 0 && part_of[k - 1] == part_of[k]) {
            before[k] = k - 1;
            after[k - 1] = k;
        } else {
            part = k;
        }
        const bool last = k + 1 == first.size() || part_of[k + 1] != part_of[k];
        if (last && k > part + 1 && point_measures.empty() && b[k].x == a[part].x &&
            b[k].y == a[part].y && b[k].z == a[part].z) {
            before[part] = k;
            after[k] = part;
        }
    }
    const Neighbours beside{before, after};
    if (whole) {
        // In line order
        for (std::size_t at = 0; at < first.size(); at += CHUNK_SEGMENTS) {
            std::vector<std::size_t> index(std::min(CHUNK_SEGMENTS, first.size() - at));
            std::iota(index.begin(), index.end(), at);
            add_chunk(index, a, b, dist_a, dist_b, first, beside);
        }
        return;
    }
    // Chunks along the 10 degree grid, by each segment's first point.
    std::vector<double> first_lons(first.size());
    std::vector<double> first_lats(first.size());
    for (std::size_t k = 0; k < first.size(); ++k) {
        first_lons[k] = d.lons[first[k]];
        first_lats[k] = d.lats[first[k]];
    }
    for (const auto& index : gc::cell_groups(first_lons, first_lats, CHUNK_SEGMENTS)) {
        add_chunk(index, a, b, dist_a, dist_b, first, beside);
    }
}

void LineSet::add_chunk(const std::vector<std::size_t>& index, const std::vector<Vec3>& a,
                        const std::vector<Vec3>& b, const std::vector<double>& dist_a,
                        const std::vector<double>& dist_b, const std::vector<std::size_t>& first,
                        const Neighbours& beside) {
    // The rows: the chunk's segments, and beside each run of them the segments the line has
    // there in other chunks. Those are read only, for the join: both chunks then work out
    // the same mitre. NO_SEGMENT: a blank row.
    struct RowOf {
        std::size_t segment = NO_SEGMENT;
        bool drawn = false;
    };
    std::vector<RowOf> order = {{beside.before[index.front()], false}};
    for (std::size_t r = 0; r < index.size(); ++r) {
        if (r > 0) {
            const std::size_t after = beside.after[index[r - 1]];
            const std::size_t before = beside.before[index[r]];
            if (after != index[r] && (after != NO_SEGMENT || before != NO_SEGMENT)) {
                order.push_back({after, false});
                order.push_back({before, false});
            }
        }
        order.push_back({index[r], true});
    }
    order.push_back({beside.after[index.back()], false});
    const std::size_t rows = order.size();
    const int width = gd::LINE_INSTANCE_FLOATS;
    const auto measure_at = [&](std::size_t i) {
        return point_measures.empty() ? 0.0 : point_measures[i];
    };
    std::vector<float> instances(rows * width, static_cast<float>(BLANK));
    std::vector<Vec3> pa;
    std::vector<Vec3> pb;
    for (const RowOf& at : order) {
        pa.push_back(at.segment == NO_SEGMENT ? Vec3{} : a[at.segment]);
        pb.push_back(at.segment == NO_SEGMENT ? Vec3{} : b[at.segment]);
    }
    const gc::HighLow ha = gc::split_high_low(pa);
    const gc::HighLow hb = gc::split_high_low(pb);
    for (std::size_t r = 0; r < rows; ++r) {
        if (order[r].segment == NO_SEGMENT) {
            continue;
        }
        float* row = &instances[r * width];
        for (int k = 0; k < 3; ++k) {
            row[k] = ha.high[r][k];
            row[3 + k] = ha.low[r][k];
            row[6 + k] = hb.high[r][k];
            row[9 + k] = hb.low[r][k];
        }
        if (!order[r].drawn) {
            continue; // its distances stay BLANK: line.vert leaves it out
        }
        row[12] = static_cast<float>(dist_a[order[r].segment]);
        row[13] = static_cast<float>(dist_b[order[r].segment]);
        const std::size_t i = first[order[r].segment];
        const std::array<float, 2> ma = gc::split_value(measure_at(i));
        const std::array<float, 2> mb = gc::split_value(measure_at(i + 1));
        row[14] = ma[0];
        row[15] = ma[1];
        row[16] = mb[0];
        row[17] = mb[1];
    }
    if (!point_measures.empty()) {
        // Rising along each line: a segment's first and last measures bound the chunk's
        std::array<double, 2> bounds = {point_measures[first[index.front()]],
                                        point_measures[first[index.front()] + 1]};
        for (std::size_t i : index) {
            bounds[0] = std::min(bounds[0], point_measures[first[i]]);
            bounds[1] = std::max(bounds[1], point_measures[first[i] + 1]);
        }
        chunk_measures.push_back(bounds);
    }
    std::vector<Vec3> ends;
    for (const std::vector<Vec3>* points_of : {&a, &b}) {
        for (std::size_t i : index) {
            ends.push_back((*points_of)[i]);
        }
    }
    // All rows but the first and the last, which are never drawn
    chunks.push_back(
        std::make_unique<gc::Chunk>(ends, std::move(instances), static_cast<int>(rows - 2)));
}

const globe_drape::GroundLines& LineSet::ground_lines() const {
    if (!ground_lines_) {
        // The densified points and the distances along each part, as build() made them
        std::vector<double> lons;
        std::vector<double> lats;
        for (const gm::Geodetic& g : gm::ecef_to_geodetic(points)) {
            lons.push_back(g.lon);
            lats.push_back(g.lat);
        }
        std::vector<std::size_t> first;
        std::vector<double> dist_a;
        std::vector<double> dist_b;
        for (std::size_t p = 0; p < point_starts.size(); ++p) {
            const auto start = static_cast<std::size_t>(point_starts[p]);
            const std::size_t end = p + 1 < point_starts.size()
                                        ? static_cast<std::size_t>(point_starts[p + 1])
                                        : points.size();
            double along = 0.0;
            for (std::size_t i = start; i + 1 < end; ++i) {
                first.push_back(i);
                dist_a.push_back(along);
                along += norm(points[i + 1] - points[i]);
                dist_b.push_back(along);
            }
        }
        ground_lines_ = std::make_shared<const globe_drape::GroundLines>(
            globe_drape::ground_lines(lons, lats, first, dist_a, dist_b, point_measures));
    }
    return *ground_lines_;
}

void put_range(gd::Row& row, const LineSet& set) {
    if (!set.range || set.chunk_measures.empty()) {
        return;
    }
    double lowest = set.chunk_measures[0][0];
    double highest = set.chunk_measures[0][1];
    for (const std::array<double, 2>& m : set.chunk_measures) {
        lowest = std::min(lowest, m[0]);
        highest = std::max(highest, m[1]);
    }
    const gc::MeasureRange range = gc::bounded(*set.range, lowest, highest);
    const std::array<float, 2> from = gc::split_value(range.from);
    const std::array<float, 2> to = gc::split_value(range.to);
    row[58] = 1.0;
    row[60] = from[0];
    row[61] = from[1];
    row[62] = to[0];
    row[63] = to[1];
}

// ----------------------------------------------------------------- the graticule

double graticule_step(double range_m, double tan_half_fov) {
    const double extent = 2.0 * range_m * tan_half_fov / 111320.0;
    const double target = extent / 6.0;
    double chosen = GRATICULE_STEPS[0];
    for (double step : GRATICULE_STEPS) {
        if (step >= target) {
            chosen = step;
        }
    }
    return chosen;
}

bool is_multiple(double value, double of) {
    return std::abs(value / of - std::nearbyint(value / of)) < 1e-9; // round(): halves to even
}

double meridian_limit(double lon, double step) {
    const auto& all = meridian_levels();
    const auto found = all.find(step);
    const std::vector<double> levels =
        found == all.end() ? std::vector<double>{step} : found->second;
    double spacing = levels[0];
    for (std::size_t i = 1; i < levels.size(); ++i) {
        if (is_multiple(lon, levels[i])) {
            spacing = levels[i];
        }
    }
    if (spacing == levels.back()) {
        return 90.0;
    }
    return py::degrees(std::acos(step / (4.0 * spacing)));
}

Lines graticule_lines(double step) {
    Lines out;
    std::int64_t total = 0;
    const int count = static_cast<int>(std::nearbyint(360.0 / step));
    for (int i = 0; i < count; ++i) {
        const double lon = -180.0 + i * step;
        const double limit = meridian_limit(lon, step);
        out.starts.push_back(total);
        out.lons.insert(out.lons.end(), {lon, lon});
        out.lats.insert(out.lats.end(), {-limit, limit});
        total += 2;
    }
    double lat = -90.0 + step;
    while (lat < 90.0 - 1e-9) {
        out.starts.push_back(total);
        out.lons.insert(out.lons.end(), {-180.0, 180.0});
        out.lats.insert(out.lats.end(), {lat, lat});
        total += 2;
        lat += step;
    }
    return out;
}

LineSet* LineSets::graticule(double step) {
    for (auto& [s, set] : graticules) {
        if (s == step) {
            set->style = graticule_style;
            return set.get();
        }
    }
    const Lines lines = graticule_lines(step);
    const double zero[1] = {0.0};
    auto set = std::make_shared<LineSet>(gc::SetId{"graticule", "", false}, lines.lons, lines.lats,
                                         lines.starts, graticule_style, zero,
                                         std::min(step / 8.0, 0.5), "lonlat");
    graticules.emplace_back(step, set);
    return set.get();
}

std::vector<gc::ChunkedSet*> LineSets::all_sets() const {
    std::vector<gc::ChunkedSet*> result = ChunkedSets::all_sets();
    for (const auto& [step, set] : graticules) {
        result.push_back(set.get());
    }
    return result;
}

void LineSets::choose(const globe_camera::GlobeCamera& camera, double centre_range) {
    ChunkedSets::choose(camera, centre_range);
    if (graticule_on) {
        shown.push_back(graticule(graticule_step(centre_range, camera.tan_half_fov())));
    }
}

void LineSets::build_draws(gd::RenderDevice& device, const globe_camera::GlobeCamera& camera,
                           Vec3 eye, std::vector<gd::DepthSlice>& slices, double near_plane,
                           long long frame_no, std::optional<bool> ground) {
    std::vector<gc::Culled> chosen;
    for (const gc::Culled& c : culled) {
        if (!ground || c.set->ground == *ground) {
            chosen.push_back(c);
        }
    }
    if (chosen.empty()) {
        return;
    }
    ensure_corners(device, CORNERS);
    const double ratio = camera.pixel_ratio;
    const double focal = camera.view_height * ratio / (2.0 * camera.tan_half_fov());
    const gd::Row common = common_row(camera, eye, near_plane);
    for (const gc::Culled& c : chosen) {
        auto* line_set = static_cast<LineSet*>(c.set);
        const std::vector<gd::DrawCommand> draws =
            chunk_draws(device, *line_set, c.index, gd::PIPELINE_LINE, frame_no);
        const LineStyle& style = line_set->style;
        // Dashes: metres to pixels at the chunk's nearest distance, the same in every slice.
        const std::vector<double> distances =
            chunk_distances(*line_set, c.index, eye, camera.height);
        gd::Row placed = common;
        if (line_set->motion) {
            gc::put_motion(placed, camera.view_rotation(), eye, *line_set->motion);
        }
        put_range(placed, *line_set);
        std::vector<gd::Row> block(c.index.size(), placed);
        for (std::size_t k = 0; k < c.index.size(); ++k) {
            gd::Row& row = block[k];
            const double nearest = std::max(distances[k], globe_depth::MIN_NEAR);
            for (int j = 0; j < 4; ++j) {
                row[32 + j] = style.colour[j];
            }
            row[36] = style.width * ratio;
            row[37] = style.dash * ratio;
            row[38] = style.gap * ratio;
            row[39] = focal / nearest;
            row[56] = style.dash2 * ratio;
            row[57] = style.gap2 * ratio;
            row[47] = line_set->ground ? 1.0 : 0.0;
        }
        if (line_set->highlighted) {
            std::vector<gd::Row> halo = block;
            for (gd::Row& row : halo) {
                for (int j = 0; j < 4; ++j) {
                    row[32 + j] = gc::HALO_COLOUR[j];
                }
                row[36] = (style.width + gc::HALO_WIDTH) * ratio;
                row[37] = 0.0;
            }
            add_to_slices(slices, *line_set, c.index, camera, eye, draws, halo);
        }
        add_to_slices(slices, *line_set, c.index, camera, eye, draws, block);
    }
}

void LineSets::build_drape_draws(gd::RenderDevice& device,
                                 const globe_camera::GlobeCamera& camera, Vec3 eye,
                                 std::vector<gd::DepthSlice>& slices, double near_plane,
                                 long long frame_no, globe_tiles::SurfaceTiles& surface) {
    std::vector<LineSet*> chosen;
    for (gc::ChunkedSet* s : shown) {
        if (s->ground) {
            chosen.push_back(static_cast<LineSet*>(s));
        }
    }
    if (chosen.empty() || surface.drawn.empty()) {
        return;
    }
    ensure_corners(device, CORNERS);
    const double ratio = camera.pixel_ratio;
    const double focal = camera.view_height * ratio / (2.0 * camera.tan_half_fov());
    const gd::Row common = common_row(camera, eye, near_plane);
    const std::size_t n = surface.drawn.size();
    for (LineSet* line_set : chosen) {
        if (line_set->range && !(line_set->range->from < line_set->range->to)) {
            continue; // nothing of it is drawn
        }
        const globe_drape::GroundLines& ground = line_set->ground_lines();
        if (ground.size() == 0) {
            continue;
        }
        const LineStyle& style = line_set->style;
        std::vector<gd::DrawCommand> draws;
        std::vector<gd::Row> block;
        std::vector<double> nearest;
        std::vector<double> farthest;
        for (std::size_t i = 0; i < n; ++i) {
            globe_tiles::SurfaceTile& tile = *surface.drawn[i];
            if (!tile.grid) {
                continue;
            }
            globe_tiles::Drape* drape =
                surface.find_drape(device, tile, line_set->serial, [&](globe_tiles::Drape& d) {
                    const globe_drape::DrapedLines made =
                        globe_drape::drape_lines(*tile.grid, ground);
                    d.count = made.count;
                    if (made.count > 0) {
                        d.buffer =
                            device.create_buffer(gd::BUFFER_VERTEX, gd::float_bytes(made.rows));
                        if (!line_set->owner.empty()) {
                            d.rows = made.rows; // an object's: picked as drawn
                        }
                    }
                });
            if (drape == nullptr) {
                continue;
            }
            drape->last_frame = frame_no;
            if (drape->count == 0) {
                continue;
            }
            draws.push_back({gd::PIPELINE_LINE, corner_buffer, 0, 0, 0, drape->buffer, drape->count});
            last_item_count += drape->count;
            // Dashes: metres to pixels at the tile's nearest distance
            gd::Row row = common;
            put_range(row, *line_set);
            for (int j = 0; j < 4; ++j) {
                row[32 + j] = style.colour[j];
            }
            row[36] = style.width * ratio;
            row[37] = style.dash * ratio;
            row[38] = style.gap * ratio;
            row[39] = focal / std::max(tile.distance, globe_depth::MIN_NEAR);
            row[56] = style.dash2 * ratio;
            row[57] = style.gap2 * ratio;
            row[47] = 1.0;
            block.push_back(row);
            nearest.push_back(surface.drawn_nearest[i] * (1.0 - gc::DEPTH_PULL));
            farthest.push_back(surface.drawn_farthest[i]);
        }
        if (draws.empty()) {
            continue;
        }
        last_draw_count += static_cast<int>(draws.size());
        if (line_set->highlighted) {
            std::vector<gd::Row> halo = block;
            for (gd::Row& row : halo) {
                for (int j = 0; j < 4; ++j) {
                    row[32 + j] = gc::HALO_COLOUR[j];
                }
                row[36] = (style.width + gc::HALO_WIDTH) * ratio;
                row[37] = 0.0;
            }
            add_ranged(slices, draws, halo, nearest, farthest);
        }
        add_ranged(slices, draws, block, nearest, farthest);
    }
}

} // namespace mapglobe::globe_lines
