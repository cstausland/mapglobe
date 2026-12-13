#include <mapglobe/core/globe_atlas.hpp>
#include <mapglobe/core/globe_editing.hpp>
#include <mapglobe/core/globe_lines.hpp>
#include <mapglobe/core/globe_points.hpp>
#include <mapglobe/core/py.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>

namespace mapglobe::globe_editing {

std::string trimmed_number(double value, int decimals) {
    std::string text = py::fixed(value, decimals);
    if (text.find('.') != std::string::npos) {
        while (!text.empty() && text.back() == '0') {
            text.pop_back();
        }
        if (!text.empty() && text.back() == '.') {
            text.pop_back();
        }
    }
    return text == "-0" ? "0" : text;
}

std::string range_text(double metres) {
    if (std::abs(metres) >= 1000.0) {
        return trimmed_number(metres / 1000.0, 3) + " km";
    }
    return trimmed_number(metres, 1) + " m";
}

std::string azimuth_text(double azimuth) {
    azimuth = py::round(py::mod(azimuth, 360.0), 1);
    if (azimuth >= 360.0) {
        azimuth = 0.0;
    }
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%05.1f", azimuth); // f"{azimuth:05.1f}"
    std::string text = buffer;
    if (text.size() >= 2 && text.compare(text.size() - 2, 2, ".0") == 0) {
        text.resize(text.size() - 2);
    }
    return text + "\xC2\xB0"; // the degree sign
}

RulerMeasure ruler_measure(double lon1, double lat1, double lon2, double lat2) {
    const globe_lines::GeodesicInverse g = globe_lines::wgs84_inverse(lon1, lat1, lon2, lat2);
    double azimuth = py::mod(g.azimuth, 360.0);
    if (azimuth >= 360.0 || g.distance == 0.0) {
        azimuth = 0.0;
    }
    return {g.distance, azimuth};
}

std::string ruler_text(double distance, double azimuth) {
    std::string text = range_text(distance) + " (" +
                       trimmed_number(distance / METRES_PER_NAUTICAL_MILE, 3) + " nmi)";
    if (distance > 0.0) {
        text += "\n" + azimuth_text(azimuth);
    }
    return text;
}

globe_chunks::SetId handles_set_id(const std::string& symbol, bool selected) {
    return {"__editing", "handles/" + symbol + (selected ? "/1" : "/0"), true};
}

// ----------------------------------------------------------------- handles

void Editing::set_handles(
    const std::vector<std::tuple<std::string, double, double, std::string>>& list) {
    handles.clear();
    for (const auto& [handle_id, lon, lat, symbol] : list) {
        // As a dict: a repeated id keeps its first place and takes the last values.
        auto it = std::find_if(handles.begin(), handles.end(),
                               [&](const Handle& h) { return h.handle_id == handle_id; });
        if (it != handles.end()) {
            *it = {handle_id, lon, lat, symbol};
        } else {
            handles.push_back({handle_id, lon, lat, symbol});
        }
    }
    dirty = true;
}

const Handle* Editing::find_handle(const std::string& handle_id) const {
    for (const Handle& h : handles) {
        if (h.handle_id == handle_id) {
            return &h;
        }
    }
    return nullptr;
}

void Editing::move_handle(const std::string& handle_id, double lon, double lat) {
    for (Handle& h : handles) {
        if (h.handle_id == handle_id) {
            h.lon = lon;
            h.lat = lat;
            dirty = true;
            return;
        }
    }
}

void Editing::set_selected(const std::string& handle_id) {
    if (handle_id != selected) {
        selected = handle_id;
        dirty = true;
    }
}

void Editing::set_fixed(const std::vector<std::string>& handle_ids) {
    fixed = std::set<std::string>(handle_ids.begin(), handle_ids.end());
    dirty = true;
}

void Editing::set_guides(std::vector<Guide> lines) {
    guides = std::move(lines);
    dirty = true;
}

// ----------------------------------------------------------------- the ruler

void Editing::set_ruler(int step, double lon1, double lat1, double lon2, double lat2) {
    ruler_step = step;
    if (step == RULER_EMPTY) {
        ruler_points = {0.0, 0.0, 0.0, 0.0};
    } else {
        ruler_points = {lon1, lat1, lon2, lat2};
    }
    dirty = true;
}

std::optional<Ruler> Editing::ruler() const {
    if (ruler_step == RULER_EMPTY) {
        return std::nullopt;
    }
    const auto [lon1, lat1, lon2, lat2] = ruler_points;
    const RulerMeasure m = ruler_measure(lon1, lat1, lon2, lat2);
    return Ruler{lon1, lat1, lon2, lat2, m.distance, m.azimuth};
}

// ----------------------------------------------------------------- drawing

std::vector<globe_objects::Part> Editing::build() const {
    namespace go = globe_objects;
    std::vector<go::Part> result;
    // (symbol, selected) -> lons, lats, in the order first seen
    std::vector<std::pair<std::string, bool>> order;
    std::vector<std::pair<std::vector<double>, std::vector<double>>> groups;
    for (const Handle& handle : handles) {
        const std::pair<std::string, bool> key = {handle.symbol, handle.handle_id == selected};
        auto it = std::find(order.begin(), order.end(), key);
        std::size_t g = static_cast<std::size_t>(it - order.begin());
        if (it == order.end()) {
            order.push_back(key);
            groups.emplace_back();
        }
        groups[g].first.push_back(handle.lon);
        groups[g].second.push_back(handle.lat);
    }
    const double zero[1] = {0.0};
    for (std::size_t g = 0; g < order.size(); ++g) {
        const auto& [symbol, is_selected] = order[g];
        const globe_device::Rgba fill = is_selected ? HANDLE_SELECTED_FILL : HANDLE_FILL;
        auto point_set = std::make_shared<globe_points::PointSet>(
            handles_set_id(symbol, is_selected), groups[g].first, groups[g].second, zero,
            globe_atlas::symbol_key(symbol, HANDLE_SIZE, fill, HANDLE_OUTLINE,
                                    HANDLE_OUTLINE_WIDTH));
        point_set->z = ON_TOP + (is_selected ? 1.0 : 0.0);
        result.push_back({go::PartKind::points, point_set});
    }
    if (!guides.empty()) {
        std::vector<double> lons;
        std::vector<double> lats;
        std::vector<std::int64_t> starts;
        for (const auto& [guide_lons, guide_lats] : guides) {
            if (guide_lons.size() < 2) {
                continue;
            }
            starts.push_back(static_cast<std::int64_t>(lons.size()));
            lons.insert(lons.end(), guide_lons.begin(), guide_lons.end());
            lats.insert(lats.end(), guide_lats.begin(), guide_lats.end());
        }
        if (!starts.empty()) {
            auto line_set = std::make_shared<globe_lines::LineSet>(
                SET_GUIDES, lons, lats, starts, GUIDE_STYLE, zero, DENSIFY_STEP, "geodesic");
            line_set->z = ON_TOP;
            result.push_back({go::PartKind::lines, line_set});
        }
    }
    if (ruler_step != RULER_EMPTY) {
        for (go::Part& part : ruler_sets()) {
            result.push_back(std::move(part));
        }
    }
    return result;
}

std::vector<globe_objects::Part> Editing::ruler_sets() const {
    namespace go = globe_objects;
    const Ruler r = *ruler();
    std::vector<go::Part> result;
    const double zero[1] = {0.0};
    const std::int64_t first[1] = {0};
    const globe_lines::LineStyle style = {RULER_COLOUR, RULER_WIDTH, 0.0, 0.0, 0.0, 0.0};
    if (r.distance > 0.0) {
        const double lons[2] = {r.lon1, r.lon2};
        const double lats[2] = {r.lat1, r.lat2};
        auto line = std::make_shared<globe_lines::LineSet>(SET_RULER_LINE, lons, lats, first, style,
                                                           zero, DENSIFY_STEP, "geodesic");
        line->z = ON_TOP + 2.0;
        result.push_back({go::PartKind::lines, line});
        std::vector<double> circle_lons;
        std::vector<double> circle_lats;
        for (int k = 0; k <= RULER_CIRCLE_POINTS; ++k) {
            const double azimuth = 360.0 * k / RULER_CIRCLE_POINTS;
            const globe_lines::LonLat p =
                globe_lines::wgs84_forward(r.lon1, r.lat1, azimuth, r.distance);
            circle_lons.push_back(p.lon);
            circle_lats.push_back(p.lat);
        }
        auto circle = std::make_shared<globe_lines::LineSet>(
            SET_RULER_CIRCLE, circle_lons, circle_lats, first,
            globe_lines::LineStyle{RULER_COLOUR, 1.0, 6.0, 4.0, 0.0, 0.0}, zero, DENSIFY_STEP,
            "geodesic");
        circle->z = ON_TOP + 1.0;
        result.push_back({go::PartKind::lines, circle});
    }
    const double end_lons[2] = {r.lon1, r.lon2};
    const double end_lats[2] = {r.lat1, r.lat2};
    auto ends = std::make_shared<globe_points::PointSet>(
        SET_RULER_ENDS, end_lons, end_lats, zero,
        globe_atlas::symbol_key("circle", RULER_END_SIZE, RULER_COLOUR, {1.0, 1.0, 1.0, 1.0}, 1.0));
    ends->z = ON_TOP + 3.0;
    result.push_back({go::PartKind::points, ends});
    // The label goes on the side of the end away from the start (a lon/lat guess of the
    // screen; the 2D map decides on the screen).
    const bool right = py::mod(r.lon2 - r.lon1 + 540.0, 360.0) - 180.0 >= 0.0;
    const bool below = r.lat2 <= r.lat1;
    const std::array<double, 2> anchor = {right ? 0.0 : 1.0, below ? 0.0 : 1.0};
    const std::array<double, 2> offset = {right ? RULER_LABEL_OFFSET : -RULER_LABEL_OFFSET,
                                          below ? RULER_LABEL_OFFSET : -RULER_LABEL_OFFSET};
    const globe_atlas::AtlasKey key =
        globe_atlas::label_key(ruler_text(r.distance, r.azimuth), RULER_FONT_SIZE,
                               {0.0, 0.0, 0.0, 1.0}, RULER_LABEL_BACKGROUND, LABEL_PADDING);
    const double label_lon[1] = {r.lon2};
    const double label_lat[1] = {r.lat2};
    auto label = std::make_shared<globe_points::PointSet>(SET_RULER_LABEL, label_lon, label_lat,
                                                          zero, key, anchor, offset);
    label->z = ON_TOP + 4.0;
    result.push_back({go::PartKind::points, label});
    return result;
}

double screen_distance(std::array<double, 2> a, std::array<double, 2> b) {
    return std::hypot(a[0] - b[0], a[1] - b[1]);
}

} // namespace mapglobe::globe_editing
