#include <mapglobe/core/globe_terrain.hpp>

#include <mapglobe/core/globe_heights.hpp>
#include <mapglobe/core/globe_math.hpp>

#include <algorithm>
#include <cmath>
#include <exception>
#include <limits>
#include <map>
#include <optional>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace mapglobe::globe_terrain {

namespace gh = globe_heights;

namespace {

constexpr double PI = 3.14159265358979323846;
constexpr double NEVER = std::numeric_limits<double>::infinity();
constexpr double NAN_D = std::numeric_limits<double>::quiet_NaN();

using Key = std::tuple<int, int, int>; // z, x, y

} // namespace

double tile_detail_m(const TileArea& tile) {
    return (tile.north - tile.south) / MESH_STEPS * PI / 180.0 * globe_math::WGS84_A;
}

std::array<double, 4> prepared_area(const TileArea& tile) {
    const auto wrap = [](double lon) { return lon < -180.0 ? lon + 360.0 : lon > 180.0 ? lon - 360.0 : lon; };
    const double step_lon = (tile.east - tile.west) / MESH_STEPS;
    const double step_lat = (tile.north - tile.south) / MESH_STEPS;
    double south = std::max(tile.south - step_lat, -90.0);
    double north = std::min(tile.north + step_lat, 90.0);
    // Past Web Mercator's limit: back over it, for the heights kept to the pole
    const double limit = globe_tiles::MERCATOR_LIMIT;
    if (tile.south < -limit) {
        north = std::max(north, -limit + step_lat);
    }
    if (tile.north > limit) {
        south = std::min(south, limit - step_lat);
    }
    return {wrap(tile.west - step_lon), south, wrap(tile.east + step_lon), north};
}

bool replaces(const TileSource& now, const TileSource& had) {
    return now.generation != had.generation || now.z > had.z ||
           (now.z == had.z && now.stamp > had.stamp);
}

struct HeightStore::State {
    struct Entry {
        TileArea area;
        gh::Handle ready = 0;   // the prepare whose heights are used
        gh::Handle pending = 0; // a prepare under way (the first, or a better one)
        std::array<double, 2> bounds = {NAN_D, NAN_D};
        double retry_at = 0.0; // when to prepare (again); NEVER: it has all its heights
        // Sea level's range over its area, when heights are exaggerated (asked once)
        std::array<double, 2> sea = {NAN_D, NAN_D};
        long long drawn = 0;   // the last frame it was drawn in, or drawn with
        long long stamp = 0;   // which prepare `ready` is (the store's count of them)
    };

    std::shared_ptr<gh::Heights> layer;
    globe_device::Host* host = nullptr;
    gh::Sea sea = gh::Sea::surface;
    bool download = true;
    double factor = 1.0; // the vertical exaggeration
    int revision = 0;
    int generation = 0;     // the layer's or the sea's change
    long long stamps = 0;   // prepares made ready
    double finest_m = 0.0;  // finest_detail_m()
    double now = 0.0;
    long long frame = 0; // the last frame update() was told of
    std::string error;
    std::map<Key, Entry> entries;
    int max_z = -1;          // the finest level with heights ready
    double max_height = 0.0; // the highest and lowest of those the last frame drew with,
    double min_height = 0.0; // and sea level's range
    // A prepare that finishes inside Heights::prepare (a Host that runs tasks at once)
    bool starting = false;
    Key starting_key;
    bool finished_early = false;

    void release(Entry& e) const {
        if (layer) {
            if (e.ready != 0) {
                layer->release(e.ready);
            }
            if (e.pending != 0) {
                layer->release(e.pending);
            }
        }
        e.ready = 0;
        e.pending = 0;
    }

    /// Sea level (the layer's geoid) at points; 0 without one.
    void sea_level(std::span<const double> lon, std::span<const double> lat,
                   std::span<double> out) const {
        std::fill(out.begin(), out.end(), 0.0);
        if (!layer || out.empty()) {
            return;
        }
        try {
            layer->geoid_height(lon, lat, out);
        } catch (const std::exception&) {
            std::fill(out.begin(), out.end(), 0.0); // no geoid
            return;
        }
        for (double& h : out) {
            if (std::isnan(h)) {
                h = 0.0;
            }
        }
    }

    /// Heights at points as drawn: sea level + factor x (height - sea level).
    void exaggerate(std::span<const double> lon, std::span<const double> lat,
                    std::span<double> out) const {
        if (factor == 1.0 || out.empty()) {
            return;
        }
        std::vector<double> at_sea(out.size(), 0.0);
        sea_level(lon, lat, at_sea);
        for (std::size_t i = 0; i < out.size(); ++i) {
            out[i] = at_sea[i] + factor * (out[i] - at_sea[i]);
        }
    }

    /// Past Web Mercator's limit, where a prepare has no data (NaN in out, true heights
    /// above the ellipsoid): on each meridian, from the height at the limit to the pole's
    /// above sea level, evenly in latitude. Where the limit has no data either, NaN stays.
    void fill_poles(gh::Handle handle, std::span<const double> lon, std::span<const double> lat,
                    std::span<double> out) const {
        const double limit = globe_tiles::MERCATOR_LIMIT;
        std::vector<std::size_t> at;
        for (std::size_t i = 0; i < out.size(); ++i) {
            if (std::isnan(out[i]) && std::abs(lat[i]) > limit) {
                at.push_back(i);
            }
        }
        if (at.empty()) {
            return;
        }
        const std::size_t n = at.size();
        std::vector<double> lons(n);
        std::vector<double> lats(n);
        std::vector<double> edge_lats(n);
        for (std::size_t k = 0; k < n; ++k) {
            lons[k] = lon[at[k]];
            lats[k] = lat[at[k]];
            edge_lats[k] = std::copysign(limit, lats[k]);
        }
        std::vector<double> edge(n, NAN_D);
        for (std::size_t k = 0; k < n; ++k) {
            try {
                layer->sample(handle, std::span(lons).subspan(k, 1),
                              std::span(edge_lats).subspan(k, 1), std::span(edge).subspan(k, 1));
            } catch (const std::exception&) {
                edge[k] = NAN_D; // the limit not in what was prepared
            }
        }
        std::vector<double> edge_sea(n, 0.0);
        std::vector<double> here_sea(n, 0.0);
        sea_level(lons, edge_lats, edge_sea);
        sea_level(lons, lats, here_sea);
        for (std::size_t k = 0; k < n; ++k) {
            if (std::isnan(edge[k])) {
                continue;
            }
            const double t = (std::abs(lats[k]) - limit) / (90.0 - limit);
            const double pole = lats[k] < 0.0 ? SOUTH_POLE_HEIGHT : NORTH_POLE_HEIGHT;
            out[at[k]] = here_sea[k] + (1.0 - t) * (edge[k] - edge_sea[k]) + t * pole;
        }
    }

    /// The true range of what fill_poles() gives in an area (west, south, east, north) of
    /// what a prepare holds, if the area reaches past Web Mercator's limit: the heights at
    /// the limit and the pole's, with sea level anywhere in its range there.
    std::optional<std::array<double, 2>> pole_range(gh::Handle handle,
                                                    const std::array<double, 4>& area) const {
        const double limit = globe_tiles::MERCATOR_LIMIT;
        std::optional<std::array<double, 2>> range;
        for (const double side : {-1.0, 1.0}) {
            if (side < 0.0 ? area[1] >= -limit : area[3] <= limit) {
                continue;
            }
            const double edge_lat = side * limit;
            std::array<double, 2> edge = {NAN_D, NAN_D};
            try {
                edge = layer->lowest_highest(handle,
                                             {area[0], std::min(edge_lat, edge_lat - side * 1e-9),
                                              area[2], std::max(edge_lat, edge_lat - side * 1e-9)});
            } catch (const std::exception&) {
                continue;
            }
            if (std::isnan(edge[0])) {
                continue;
            }
            // Sea level's range from the limit to the area's end towards the pole
            std::array<double, 2> at_sea = {0.0, 0.0};
            try {
                at_sea = layer->geoid_range(
                    {area[0], std::min(area[1], edge_lat), area[2], std::max(area[3], edge_lat)});
            } catch (const std::exception&) {
                // no geoid: sea level at 0
            }
            const double pole = side < 0.0 ? SOUTH_POLE_HEIGHT : NORTH_POLE_HEIGHT;
            const double low = at_sea[0] + std::min(edge[0] - at_sea[1], pole);
            const double high = at_sea[1] + std::max(edge[1] - at_sea[0], pole);
            range = range ? std::array{std::min((*range)[0], low), std::max((*range)[1], high)}
                          : std::array{low, high};
        }
        return range;
    }

    /// A range with pole_range() over an area added (NaN in b: none yet).
    std::array<double, 2> with_poles(std::array<double, 2> b, gh::Handle handle,
                                     const std::array<double, 4>& area) const {
        if (const auto poles = pole_range(handle, area)) {
            b = std::isnan(b[0])
                    ? *poles
                    : std::array{std::min(b[0], (*poles)[0]), std::max(b[1], (*poles)[1])};
        }
        return b;
    }

    /// Sea level's range over an entry's area (0 without a geoid).
    std::array<double, 2> sea_range(Entry& e) const {
        if (std::isnan(e.sea[0])) {
            try {
                e.sea = layer->geoid_range({e.area.west, e.area.south, e.area.east, e.area.north});
            } catch (const std::exception&) {
                e.sea = {0.0, 0.0}; // no geoid
            }
        }
        return e.sea;
    }

    /// An entry's range of heights as drawn: sea level + factor x (height - sea level),
    /// with sea level anywhere in its range over the entry's area.
    std::array<double, 2> drawn_range(const std::array<double, 2>& b, Entry& e) const {
        if (factor == 1.0) {
            return b;
        }
        const std::array<double, 2> at_sea = sea_range(e);
        const double low_sea = (1.0 - factor) * at_sea[0];
        const double high_sea = (1.0 - factor) * at_sea[1];
        return {factor * b[0] + std::min(low_sea, high_sea),
                factor * b[1] + std::max(low_sea, high_sea)};
    }

    void clear() {
        for (auto& [key, e] : entries) {
            release(e);
        }
        entries.clear();
        refresh();
    }

    void refresh() {
        max_z = -1;
        max_height = GEOID_HIGHEST;
        min_height = GEOID_LOWEST;
        for (auto& [key, e] : entries) {
            if (e.ready != 0) {
                max_z = std::max(max_z, std::get<0>(key));
                if (e.drawn == frame && !std::isnan(e.bounds[1])) {
                    const std::array<double, 2> b = drawn_range(e.bounds, e);
                    max_height = std::max(max_height, b[1]);
                    min_height = std::min(min_height, b[0]);
                }
            }
        }
    }

    /// The finest ready entry over the surface tile (z, x, y): itself or an ancestor.
    std::map<Key, Entry>::iterator finest_ready(int z, int x, int y) {
        for (int level = std::min(z, max_z); level >= 0; --level) {
            const int shift = z - level;
            const auto found = entries.find({level, x >> shift, y >> shift});
            if (found != entries.end() && found->second.ready != 0) {
                return found;
            }
        }
        return entries.end();
    }

    /// The ready entry a source names, or null.
    const Entry* entry(const TileSource& source) const {
        if (source.z < 0 || source.generation != generation) {
            return nullptr;
        }
        const auto found = entries.find({source.z, source.x, source.y});
        if (found == entries.end() || found->second.ready == 0 ||
            found->second.stamp != source.stamp) {
            return nullptr;
        }
        return &found->second;
    }

    void start(const std::shared_ptr<State>& self, const Key& key, Entry& e) {
        gh::Request r;
        r.area = prepared_area(e.area); // the mesh's normals look one step beyond the tile
        r.detail_m = tile_detail_m(e.area);
        r.missing = gh::Missing::coarser;
        r.network = download ? gh::Network::download : gh::Network::offline;
        r.reference = gh::Reference::ellipsoid;
        r.sea = sea;
        e.retry_at = NEVER; // until it has finished
        starting = true;
        starting_key = key;
        finished_early = false;
        try {
            const std::weak_ptr<State> weak = self;
            const std::shared_ptr<gh::Heights> asked = layer;
            const gh::Handle handle =
                layer->prepare(r, [weak, key, asked](gh::Handle h, const gh::Report& report) {
                    if (const std::shared_ptr<State> s = weak.lock()) {
                        s->finished(key, h, report, asked);
                    }
                });
            if (!finished_early) {
                e.pending = handle;
            }
        } catch (const std::exception& ex) {
            error = ex.what(); // a request the layer refuses (no geoid in it): later again
            e.retry_at = now + RETRY_SECONDS;
        }
        starting = false;
    }

    /// A prepare has finished, on the Host's thread.
    void finished(const Key& key, gh::Handle handle, const gh::Report& report,
                  const std::shared_ptr<gh::Heights>& asked) {
        if (asked != layer) {
            asked->release(handle); // a layer the store has left
            return;
        }
        const auto found = entries.find(key);
        const bool early = starting && starting_key == key;
        if (found == entries.end() || (found->second.pending != handle && !early)) {
            layer->release(handle); // the tile was let go meanwhile
            return;
        }
        Entry& e = found->second;
        finished_early = early;
        e.pending = 0;
        if (!report.ok) {
            layer->release(handle);
            error = report.error;
            e.retry_at = now + RETRY_SECONDS;
            return;
        }
        if (e.ready != 0) {
            layer->release(e.ready); // a better one now
        }
        e.ready = handle;
        e.stamp = ++stamps;
        const std::array<double, 4> area = {e.area.west, e.area.south, e.area.east, e.area.north};
        try {
            e.bounds = layer->lowest_highest(handle, area);
        } catch (const std::exception&) {
            e.bounds = {NAN_D, NAN_D};
        }
        e.bounds = with_poles(e.bounds, handle, area);
        const bool missing = std::any_of(report.sources.begin(), report.sources.end(),
                                         [](const gh::SourceReport& s) { return s.tiles_missing > 0; });
        e.retry_at = missing ? now + RETRY_SECONDS : NEVER;
        revision += 1;
        refresh();
        if (host != nullptr) {
            host->request_redraw();
        }
    }
};

HeightStore::HeightStore() : state_(std::make_shared<State>()) {}

HeightStore::~HeightStore() {
    state_->clear();
}

int HeightStore::revision() const {
    return state_->revision;
}

double HeightStore::ground_height(double lon, double lat) const {
    const State& s = *state_;
    if (!s.layer) {
        return 0.0;
    }
    lon = std::fmod(lon + 180.0, 360.0);
    lon = (lon < 0.0 ? lon + 360.0 : lon) - 180.0;
    lat = std::clamp(lat, -90.0, 90.0);
    for (int z = s.max_z; z >= 0; --z) {
        const double size = std::ldexp(180.0, -z);
        const int columns = 2 << z;
        const int rows = 1 << z;
        const int x = std::clamp(static_cast<int>(std::floor((lon + 180.0) / size)), 0, columns - 1);
        const int y = std::clamp(static_cast<int>(std::floor((90.0 - lat) / size)), 0, rows - 1);
        const auto found = s.entries.find({z, x, y});
        if (found == s.entries.end() || found->second.ready == 0) {
            continue;
        }
        const std::array<double, 1> lons = {lon};
        const std::array<double, 1> lats = {lat};
        std::array<double, 1> out = {NAN_D};
        try {
            s.layer->sample(found->second.ready, lons, lats, out);
        } catch (const std::exception&) {
            continue;
        }
        s.fill_poles(found->second.ready, lons, lats, out);
        if (!std::isnan(out[0])) {
            s.exaggerate(lons, lats, out);
            return out[0];
        }
    }
    // No terrain here yet: sea level
    try {
        const std::array<double, 1> lons = {lon};
        const std::array<double, 1> lats = {lat};
        std::array<double, 1> out = {0.0};
        s.layer->geoid_height(lons, lats, out);
        return out[0];
    } catch (const std::exception&) {
        return 0.0;
    }
}

void HeightStore::ground_heights(std::span<const double> lon, std::span<const double> lat,
                                 std::span<double> out) const {
    const State& s = *state_;
    if (!s.layer) {
        std::fill(out.begin(), out.end(), 0.0);
        return;
    }
    // As ground_height: from the finest tile ready at each point, else a coarser one, else
    // sea level; each tile's points in one sample
    const std::size_t n = out.size();
    std::vector<double> lons(n);
    std::vector<double> lats(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double wrapped = std::fmod(lon[i] + 180.0, 360.0);
        lons[i] = (wrapped < 0.0 ? wrapped + 360.0 : wrapped) - 180.0;
        lats[i] = std::clamp(lat[i], -90.0, 90.0);
    }
    std::fill(out.begin(), out.end(), NAN_D);
    std::vector<std::size_t> left(n);
    for (std::size_t i = 0; i < n; ++i) {
        left[i] = i;
    }
    for (int z = s.max_z; z >= 0 && !left.empty(); --z) {
        const double size = std::ldexp(180.0, -z);
        const int columns = 2 << z;
        const int rows = 1 << z;
        std::map<gh::Handle, std::vector<std::size_t>> groups;
        for (const std::size_t i : left) {
            const int x = std::clamp(static_cast<int>(std::floor((lons[i] + 180.0) / size)), 0,
                                     columns - 1);
            const int y =
                std::clamp(static_cast<int>(std::floor((90.0 - lats[i]) / size)), 0, rows - 1);
            const auto found = s.entries.find({z, x, y});
            if (found != s.entries.end() && found->second.ready != 0) {
                groups[found->second.ready].push_back(i);
            }
        }
        for (const auto& [handle, points] : groups) {
            std::vector<double> group_lons;
            std::vector<double> group_lats;
            for (const std::size_t i : points) {
                group_lons.push_back(lons[i]);
                group_lats.push_back(lats[i]);
            }
            std::vector<double> got(points.size(), NAN_D);
            try {
                s.layer->sample(handle, group_lons, group_lats, got);
            } catch (const std::exception&) {
                for (std::size_t k = 0; k < points.size(); ++k) {
                    try {
                        s.layer->sample(handle, std::span(group_lons).subspan(k, 1),
                                        std::span(group_lats).subspan(k, 1),
                                        std::span(got).subspan(k, 1));
                    } catch (const std::exception&) {
                        got[k] = NAN_D;
                    }
                }
            }
            s.fill_poles(handle, group_lons, group_lats, got);
            for (std::size_t k = 0; k < points.size(); ++k) {
                out[points[k]] = got[k];
            }
        }
        std::erase_if(left, [&](std::size_t i) { return !std::isnan(out[i]); });
    }
    // As drawn; sea level stays where it is
    s.exaggerate(lons, lats, out);
    if (left.empty()) {
        return;
    }
    // No terrain there yet: sea level
    std::vector<double> sea_lons;
    std::vector<double> sea_lats;
    for (const std::size_t i : left) {
        sea_lons.push_back(lons[i]);
        sea_lats.push_back(lats[i]);
    }
    std::vector<double> sea(left.size(), 0.0);
    sea_level(sea_lons, sea_lats, sea);
    for (std::size_t k = 0; k < left.size(); ++k) {
        out[left[k]] = sea[k];
    }
}

void HeightStore::sea_level(std::span<const double> lon, std::span<const double> lat,
                            std::span<double> out) const {
    state_->sea_level(lon, lat, out);
}

double HeightStore::max_height() const {
    return state_->layer ? state_->max_height : 0.0;
}

double HeightStore::min_height() const {
    return state_->layer ? state_->min_height : 0.0;
}

int HeightStore::generation() const {
    return state_->generation;
}

TileSource HeightStore::source(int z, int x, int y) const {
    const State& s = *state_;
    TileSource source;
    source.generation = s.generation;
    if (!s.layer) {
        return source;
    }
    const auto found = state_->finest_ready(z, x, y);
    if (found != s.entries.end()) {
        std::tie(source.z, source.x, source.y) = found->first;
        source.stamp = found->second.stamp;
    }
    return source;
}

void HeightStore::sample(const TileSource& source, std::span<const double> lon,
                         std::span<const double> lat, std::span<double> out) const {
    const State& s = *state_;
    std::fill(out.begin(), out.end(), NAN_D);
    if (!s.layer) {
        std::fill(out.begin(), out.end(), 0.0);
        return;
    }
    if (const State::Entry* e = s.entry(source)) {
        try {
            s.layer->sample(e->ready, lon, lat, out);
        } catch (const std::exception&) {
            // A point just outside what was prepared: the others still count
            for (std::size_t i = 0; i < out.size(); ++i) {
                try {
                    s.layer->sample(e->ready, lon.subspan(i, 1), lat.subspan(i, 1), out.subspan(i, 1));
                } catch (const std::exception&) {
                    out[i] = NAN_D;
                }
            }
        }
        s.fill_poles(e->ready, lon, lat, out);
    }
    // As drawn (a point without data stays NaN); sea level stays where it is
    s.exaggerate(lon, lat, out);
    // Sea level where the heights have no data
    std::vector<double> lons;
    std::vector<double> lats;
    std::vector<std::size_t> at;
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (std::isnan(out[i])) {
            lons.push_back(lon[i]);
            lats.push_back(lat[i]);
            at.push_back(i);
        }
    }
    if (at.empty()) {
        return;
    }
    std::vector<double> sea(at.size(), 0.0);
    try {
        s.layer->geoid_height(lons, lats, sea);
    } catch (const std::exception&) {
        std::fill(sea.begin(), sea.end(), 0.0); // no geoid
    }
    for (std::size_t k = 0; k < at.size(); ++k) {
        out[at[k]] = std::isnan(sea[k]) ? 0.0 : sea[k];
    }
}

std::array<double, 2> HeightStore::bounds(const TileSource& source,
                                          const std::array<double, 4>& area) const {
    State& s = *state_;
    if (!s.layer) {
        return {0.0, 0.0};
    }
    std::array<double, 2> b = {GEOID_LOWEST, GEOID_HIGHEST};
    if (const State::Entry* found_entry = s.entry(source)) {
        // As drawn, with sea level over the entry's area (the tile's or an ancestor's)
        State::Entry& e = const_cast<State::Entry&>(*found_entry);
        try {
            const std::array<double, 2> found =
                s.with_poles(s.layer->lowest_highest(e.ready, area), e.ready, area);
            if (!std::isnan(found[0])) {
                const std::array<double, 2> drawn = s.drawn_range(found, e);
                b = {std::min(b[0], drawn[0]), std::max(b[1], drawn[1])};
            }
        } catch (const std::exception&) {
            // The tile's own bounds (an area not in what was prepared): a NaN is left out
            const std::array<double, 2> drawn = s.drawn_range(e.bounds, e);
            b = {std::min(b[0], drawn[0]), std::max(b[1], drawn[1])};
        }
    }
    return b;
}

double HeightStore::finest_detail_m() const {
    return state_->layer ? state_->finest_m : 0.0;
}

void HeightStore::set_layer(std::shared_ptr<gh::Heights> layer, globe_device::Host* host) {
    State& s = *state_;
    s.host = host;
    if (layer == s.layer) {
        return;
    }
    s.clear();
    s.layer = std::move(layer);
    s.error.clear();
    s.revision += 1;
    s.generation += 1;
    s.finest_m = 0.0;
    if (s.layer) {
        for (const gh::HeightSource& source : s.layer->sources()) {
            const globe_tiles::TileSet& ts = source.tile_set;
            double pixel = std::ldexp(ts.resolution_z0, -ts.max_zoom);
            if (ts.kind() == globe_tiles::KIND_GEOGRAPHIC) {
                pixel *= PI / 180.0 * globe_math::WGS84_A; // degrees: north-south metres
            }
            if (pixel > 0.0 && (s.finest_m == 0.0 || pixel < s.finest_m)) {
                s.finest_m = pixel;
            }
        }
    }
}

const std::shared_ptr<gh::Heights>& HeightStore::layer() const {
    return state_->layer;
}

void HeightStore::set_sea(gh::Sea sea) {
    State& s = *state_;
    if (sea == s.sea) {
        return;
    }
    s.sea = sea;
    s.clear();
    s.revision += 1;
    s.generation += 1;
}

void HeightStore::set_download(bool on) {
    State& s = *state_;
    if (on && !s.download) {
        for (auto& [key, e] : s.entries) { // those with heights missing: at once
            if (e.pending == 0 && e.retry_at != NEVER) {
                e.retry_at = s.now;
            }
        }
    }
    s.download = on;
}

void HeightStore::set_exaggeration(double factor) {
    if (!(factor > 0.0) || !std::isfinite(factor)) {
        throw std::invalid_argument("the vertical exaggeration must be a number above 0");
    }
    State& s = *state_;
    if (factor == s.factor) {
        return;
    }
    s.factor = factor;
    s.revision += 1;
    s.generation += 1; // the meshes are made again; the heights prepared stay
    s.refresh();
}

double HeightStore::exaggeration() const {
    return state_->factor;
}

double HeightStore::drawn(double height, double sea) const {
    const double k = state_->factor;
    return k == 1.0 ? height : sea + k * (height - sea);
}

double HeightStore::true_height(double drawn_height, double sea) const {
    const double k = state_->factor;
    return k == 1.0 ? drawn_height : sea + (drawn_height - sea) / k;
}

void HeightStore::update(std::span<const TileArea> tiles, long long frame_no, double now) {
    State& s = *state_;
    s.now = now;
    if (!s.layer) {
        return;
    }
    std::vector<std::pair<int, Key>> due; // z, key
    for (const TileArea& t : tiles) {
        const Key key{t.z, t.x, t.y};
        const auto [it, made] = s.entries.try_emplace(key);
        State::Entry& e = it->second;
        if (made) {
            e.area = t;
            e.retry_at = now;
        }
        e.drawn = frame_no;
        if (e.pending == 0 && now >= e.retry_at) {
            due.emplace_back(t.z, key);
        }
        // The heights it is drawn with until its own come: kept, and in the bounds
        const auto source = s.finest_ready(t.z, t.x, t.y);
        if (source != s.entries.end()) {
            source->second.drawn = frame_no;
        }
    }
    s.frame = frame_no;
    std::stable_sort(due.begin(), due.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    int started = 0;
    for (const auto& [z, key] : due) {
        if (started == STARTS_PER_FRAME) {
            break;
        }
        const auto found = s.entries.find(key);
        if (found != s.entries.end()) {
            s.start(state_, key, found->second);
            started += 1;
        }
    }
    // Beyond MAX_TILES, the least recently drawn go
    if (s.entries.size() > MAX_TILES) {
        std::vector<std::pair<long long, Key>> old;
        for (const auto& [key, e] : s.entries) {
            if (e.drawn != frame_no) {
                old.emplace_back(e.drawn, key);
            }
        }
        std::sort(old.begin(), old.end());
        for (const auto& [drawn, key] : old) {
            if (s.entries.size() <= MAX_TILES) {
                break;
            }
            const auto found = s.entries.find(key);
            s.release(found->second);
            s.entries.erase(found);
        }
    }
    s.refresh();
}

std::optional<std::array<double, 2>> HeightStore::tile_bounds(int z, int x, int y) const {
    const auto found = state_->entries.find({z, x, y});
    if (found == state_->entries.end() || found->second.ready == 0) {
        return std::nullopt;
    }
    return state_->drawn_range(found->second.bounds, found->second);
}

int HeightStore::tile_count() const {
    return static_cast<int>(state_->entries.size());
}

int HeightStore::ready_count() const {
    return static_cast<int>(std::count_if(state_->entries.begin(), state_->entries.end(),
                                          [](const auto& item) { return item.second.ready != 0; }));
}

int HeightStore::loading() const {
    const State& s = *state_;
    // Under way, or drawn and waiting to start (STARTS_PER_FRAME a frame)
    return static_cast<int>(std::count_if(s.entries.begin(), s.entries.end(), [&s](const auto& item) {
        const State::Entry& e = item.second;
        return e.pending != 0 || (e.drawn == s.frame && e.retry_at <= s.now);
    }));
}

std::string HeightStore::last_error() const {
    return state_->error;
}

} // namespace mapglobe::globe_terrain
