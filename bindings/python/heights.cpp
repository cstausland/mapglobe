// The height layer, in mapglobe._core.heights (no Qt): each Heights has its own
// file-only Host (globe_file_host::FileHost), which reads packages and caches and
// downloads nothing. Points go in and heights come out as NumPy arrays; sample, prepare
// and the geoid's heights let go of the GIL while they work.

#include "helpers.hpp"

#include <mapglobe/core/globe_file_host.hpp>
#include <mapglobe/core/globe_geoid.hpp>
#include <mapglobe/core/globe_heights.hpp>

#include <pybind11/numpy.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace py = pybind11;
namespace gh = mapglobe::globe_heights;
namespace gg = mapglobe::globe_geoid;

namespace {

using Doubles = py::array_t<double, py::array::c_style | py::array::forcecast>;

/// A layer with its own file-only Host (declared first: it outlives the layer).
struct Layer : std::enable_shared_from_this<Layer> {
    Layer(std::vector<gh::HeightSource> sources, std::string root,
          std::shared_ptr<const gg::Geoid> geoid)
        : heights(host, std::move(sources), std::move(root), std::move(geoid)) {}

    mapglobe::globe_file_host::FileHost host;
    gh::Heights heights;
};

/// What a prepare made ready: a handle with its layer. It lets go when released, at the
/// end of a with block, or when Python drops it.
class Prepared {
public:
    Prepared(std::shared_ptr<Layer> layer, gh::Handle handle)
        : layer_(std::move(layer)), handle_(handle) {}
    Prepared(const Prepared&) = delete;
    Prepared& operator=(const Prepared&) = delete;
    ~Prepared() { release(); }

    void release() {
        if (!released_) {
            released_ = true;
            layer_->heights.release(handle_);
        }
    }
    bool released() const { return released_; }
    gh::Handle handle() const { return handle_; }
    const gh::Heights& heights() const {
        if (released_) {
            throw std::invalid_argument("heights: the prepare " + std::to_string(handle_) +
                                        " has been released");
        }
        return layer_->heights;
    }

private:
    std::shared_ptr<Layer> layer_;
    gh::Handle handle_;
    bool released_ = false;
};

template <typename E>
E choice(const char* what, const std::string& value,
         std::initializer_list<std::pair<const char*, E>> options) {
    std::string names;
    for (const auto& [name, option] : options) {
        if (value == name) {
            return option;
        }
        names += (names.empty() ? "'" : " or '") + std::string(name) + "'";
    }
    throw std::invalid_argument("heights: " + std::string(what) + " must be " + names + ", not '" +
                                value + "'");
}

std::array<double, 4> area_of(const py::handle& area) {
    const auto values = py::cast<std::vector<double>>(area);
    if (values.size() != 4) {
        throw std::invalid_argument(
            "heights: an area is four numbers: west, south, east, north (degrees)");
    }
    return {values[0], values[1], values[2], values[3]};
}

std::vector<double> flat(const py::handle& values) {
    const Doubles array = py::cast<Doubles>(values);
    return {array.data(), array.data() + array.size()};
}

/// Points in: lon and lat, arrays of one shape (or two numbers).
struct Points {
    Doubles lon;
    Doubles lat;
    std::vector<py::ssize_t> shape;

    std::span<const double> lons() const {
        return {lon.data(), static_cast<std::size_t>(lon.size())};
    }
    std::span<const double> lats() const {
        return {lat.data(), static_cast<std::size_t>(lat.size())};
    }
};

Points points_of(const py::handle& lon, const py::handle& lat) {
    Points p{py::cast<Doubles>(lon), py::cast<Doubles>(lat), {}};
    const bool same = p.lon.ndim() == p.lat.ndim() &&
                      std::equal(p.lon.shape(), p.lon.shape() + p.lon.ndim(), p.lat.shape());
    if (!same) {
        throw std::invalid_argument("heights: lon and lat must have the same shape");
    }
    p.shape.assign(p.lon.shape(), p.lon.shape() + p.lon.ndim());
    return p;
}

/// Heights out: an array of the points' shape, or a number for two numbers.
py::object heights_out(const Points& p, const std::function<void(std::span<double>)>& fill) {
    py::array_t<double> out(p.shape);
    const std::span<double> values(out.mutable_data(), static_cast<std::size_t>(out.size()));
    {
        py::gil_scoped_release release;
        fill(values);
    }
    if (p.shape.empty()) {
        return py::float_(values[0]);
    }
    return std::move(out);
}

gh::Request request_of(const py::object& area, const py::object& lon, const py::object& lat,
                       const py::object& detail_m, const py::object& level,
                       const py::object& sources, const std::string& surface,
                       const std::string& missing, const std::string& network,
                       const std::string& reference, const std::string& sea,
                       const py::object& budget_bytes) {
    gh::Request r;
    if (!area.is_none()) {
        r.area = area_of(area);
    }
    if (!lon.is_none() || !lat.is_none()) {
        if (lon.is_none() || lat.is_none()) {
            throw std::invalid_argument("heights: points need both lon and lat");
        }
        const Points p = points_of(lon, lat);
        r.lon.assign(p.lons().begin(), p.lons().end());
        r.lat.assign(p.lats().begin(), p.lats().end());
        if (r.lon.empty() && !r.area) {
            throw std::invalid_argument("heights: no points were given");
        }
    }
    if (!detail_m.is_none()) {
        r.detail_m = py::cast<double>(detail_m);
    }
    if (!level.is_none()) {
        r.level = py::cast<int>(level);
        if (r.level < 0) {
            throw std::invalid_argument("heights: a level is 0 or more");
        }
    }
    if (!sources.is_none()) {
        if (py::isinstance<py::str>(sources)) {
            r.sources = {py::cast<std::string>(sources)};
        } else {
            r.sources = py::cast<std::vector<std::string>>(sources);
        }
    }
    r.surface = choice<gh::Surface>(
        "surface", surface, {{"terrain", gh::Surface::terrain}, {"surface", gh::Surface::surface}});
    r.missing = choice<gh::Missing>(
        "missing", missing, {{"fail", gh::Missing::fail}, {"coarser", gh::Missing::coarser}});
    r.network = choice<gh::Network>("network", network,
                                    {{"download", gh::Network::download},
                                     {"offline", gh::Network::offline},
                                     {"packages", gh::Network::packages}});
    r.reference = choice<gh::Reference>(
        "reference", reference,
        {{"ellipsoid", gh::Reference::ellipsoid}, {"msl", gh::Reference::msl}});
    r.sea = choice<gh::Sea>("sea", sea, {{"surface", gh::Sea::surface}, {"floor", gh::Sea::floor}});
    if (!budget_bytes.is_none()) {
        r.budget_bytes = py::cast<std::int64_t>(budget_bytes);
    }
    return r;
}

/// need() and prepare() take the same keyword arguments.
template <typename Class, typename F>
void def_request(Class& c, const char* name, F&& f, const char* doc) {
    c.def(name, std::forward<F>(f), py::kw_only(), py::arg("area") = py::none(),
          py::arg("lon") = py::none(), py::arg("lat") = py::none(),
          py::arg("detail_m") = py::none(), py::arg("level") = py::none(),
          py::arg("sources") = py::none(), py::arg("surface") = "terrain",
          py::arg("missing") = "fail", py::arg("network") = "download",
          py::arg("reference") = "ellipsoid", py::arg("sea") = "surface",
          py::arg("budget_bytes") = py::none(), doc);
}

const char* encoding_name(gh::Encoding e) {
    return e == gh::Encoding::terrarium ? "terrarium" : "gpkg_coverage";
}
const char* surface_name(gh::Surface s) {
    return s == gh::Surface::terrain ? "terrain" : "surface";
}

py::dict need_dict(const gh::Need& need) {
    py::list sources;
    for (const gh::SourceNeed& s : need.sources) {
        sources.append(py::dict(py::arg("name") = s.name, py::arg("level") = s.level,
                                py::arg("pixel_m") = s.pixel_m, py::arg("tiles") = s.tiles));
    }
    return py::dict(py::arg("tiles") = need.tiles, py::arg("bytes") = need.bytes,
                    py::arg("sources") = sources);
}

py::dict source_report_dict(const gh::SourceReport& s) {
    py::dict d;
    d["name"] = s.name;
    d["title"] = s.title;
    d["attribution"] = s.attribution;
    d["height_reference"] = s.height_reference;
    d["encoding"] = encoding_name(s.encoding);
    d["surface"] = surface_name(s.surface);
    d["level"] = s.level;
    d["pixel_m"] = s.pixel_m;
    d["levels_used"] = s.levels_used;
    d["tiles_used"] = s.tiles_used;
    d["tiles_no_data"] = s.tiles_no_data;
    d["tiles_missing"] = s.tiles_missing;
    d["tiles_not_needed"] = s.tiles_not_needed;
    d["stores"] = s.stores;
    d["downloaded"] = s.downloaded;
    return d;
}

py::dict report_dict(const gh::Report& r) {
    py::list sources;
    for (const gh::SourceReport& s : r.sources) {
        sources.append(source_report_dict(s));
    }
    py::dict d;
    d["ok"] = r.ok;
    d["error"] = r.error;
    d["need"] = need_dict(r.need);
    d["sources"] = sources;
    d["geoid"] = r.geoid;
    d["problems"] = r.problems;
    return d;
}

std::shared_ptr<gg::Geoid> read_geoid(const std::string& path) {
    std::ifstream file(std::filesystem::path(std::u8string(path.begin(), path.end())),
                       std::ios::binary);
    if (!file) {
        throw std::runtime_error("geoid grid: " + path + " cannot be read");
    }
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file),
                                          std::istreambuf_iterator<char>()};
    return std::make_shared<gg::Geoid>(gg::Geoid::decode(bytes));
}

void bind(py::module_& m) {
    m.doc() = "MapGlobe's height layer, without Qt (use the package mapglobe.heights).";
    // A point outside what was prepared: an error, never NaN (rule 14)
    py::register_local_exception<std::out_of_range>(m, "OutsideError", PyExc_ValueError);
    m.attr("DEFAULT_BUDGET") = gh::DEFAULT_BUDGET;

    // ----------------------------------------------------------------- sources
    py::class_<gh::HeightSource>(m, "HeightSource",
                                 "A height source: an entry like a basemap's, with how its "
                                 "tiles give heights (heights.json).")
        .def_property_readonly("name", [](const gh::HeightSource& s) { return s.tile_set.name; })
        .def_property_readonly("title", [](const gh::HeightSource& s) { return s.tile_set.title; })
        .def_property_readonly("attribution",
                               [](const gh::HeightSource& s) { return s.tile_set.attribution; })
        .def_property_readonly("projection",
                               [](const gh::HeightSource& s) { return s.tile_set.projection; })
        .def_property_readonly("encoding",
                               [](const gh::HeightSource& s) { return encoding_name(s.encoding); })
        .def_readonly("height_reference", &gh::HeightSource::height_reference)
        .def_property_readonly("surface",
                               [](const gh::HeightSource& s) { return surface_name(s.surface); })
        .def_readonly("no_data", &gh::HeightSource::no_data)
        .def_property_readonly("tile_size",
                               [](const gh::HeightSource& s) { return s.tile_set.tile_size; })
        .def_property_readonly("min_zoom",
                               [](const gh::HeightSource& s) { return s.tile_set.min_zoom; })
        .def_property_readonly("max_zoom",
                               [](const gh::HeightSource& s) { return s.tile_set.max_zoom; })
        .def_property_readonly("url_template",
                               [](const gh::HeightSource& s) { return s.tile_set.url_template; })
        .def_property_readonly("packages",
                               [](const gh::HeightSource& s) { return s.tile_set.packages; })
        .def_property_readonly("folder",
                               [](const gh::HeightSource& s) { return s.tile_set.folder; })
        .def_property_readonly("offline_allowed",
                               [](const gh::HeightSource& s) { return s.tile_set.offline_allowed; })
        .def_property_readonly(
            "entry", [](const gh::HeightSource& s) { return s.tile_set.entry; },
            "The entry, as JSON text.")
        .def("__repr__", [](const gh::HeightSource& s) {
            return "<HeightSource " + s.tile_set.name + " (" + encoding_name(s.encoding) + ", " +
                   s.height_reference + ", zoom " + std::to_string(s.tile_set.min_zoom) + "-" +
                   std::to_string(s.tile_set.max_zoom) + ")>";
        });
    m.def("parse_sources", &gh::parse_height_sources, py::arg("text"),
          "heights.json's text -> its sources, in the file's order.");
    m.def("parse_source", &gh::parse_height_source, py::arg("name"), py::arg("entry"),
          "One entry (a JSON object's text) -> its source.");
    m.def("package_source", &gh::package_source, py::arg("path"),
          "A store file (a package, such as one made with GDAL) as a source of its own, named "
          "after its table.");

    // ----------------------------------------------------------------- the geoid
    py::class_<gg::Geoid, std::shared_ptr<gg::Geoid>>(
        m, "Geoid", "A geoid grid: the height of mean sea level above the WGS84 ellipsoid.")
        .def_static("read", &read_geoid, py::arg("path"),
                    "Read a grid file (as tools/make_geoid.py makes it).")
        .def_static(
            "decode",
            [](const py::bytes& png) {
                const std::string_view bytes = png;
                return std::make_shared<gg::Geoid>(gg::Geoid::decode(std::span<const std::uint8_t>(
                    reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size())));
            },
            py::arg("png"), "A grid file's bytes -> its grid.")
        .def(
            "height",
            [](const gg::Geoid& g, const py::object& lon, const py::object& lat) {
                const Points p = points_of(lon, lat);
                return heights_out(
                    p, [&](std::span<double> out) { g.heights(p.lons(), p.lats(), out); });
            },
            py::arg("lon"), py::arg("lat"),
            "Heights (metres) at the points (degrees): arrays of one shape, or two numbers.")
        .def(
            "range",
            [](const gg::Geoid& g, const py::object& area) {
                const auto a = area_of(area);
                const auto r = g.range(a[0], a[1], a[2], a[3]);
                return py::make_tuple(r[0], r[1]);
            },
            py::arg("area"), "(lowest, highest) over an area (west, south, east, north).")
        .def_property_readonly("title", &gg::Geoid::title)
        .def_property_readonly("columns", &gg::Geoid::columns)
        .def_property_readonly("rows", &gg::Geoid::rows)
        .def_property_readonly("step", &gg::Geoid::step)
        .def("__repr__", [](const gg::Geoid& g) {
            return "<Geoid " + g.title() + ", " + std::to_string(g.columns()) + " x " +
                   std::to_string(g.rows()) + ">";
        });

    // ----------------------------------------------------------------- reports
    py::class_<gh::SourceNeed>(m, "SourceNeed", "What a request would need of one source.")
        .def_readonly("name", &gh::SourceNeed::name)
        .def_readonly("level", &gh::SourceNeed::level)
        .def_readonly("pixel_m", &gh::SourceNeed::pixel_m)
        .def_readonly("tiles", &gh::SourceNeed::tiles)
        .def("__repr__", [](const gh::SourceNeed& s) {
            return "<SourceNeed " + s.name + ": level " + std::to_string(s.level) + ", " +
                   std::to_string(s.tiles) + " tiles>";
        });
    py::class_<gh::Need>(m, "Need",
                         "What a request would need: tiles, and their memory decoded (bytes).")
        .def_readonly("tiles", &gh::Need::tiles)
        .def_readonly("bytes", &gh::Need::bytes)
        .def_readonly("sources", &gh::Need::sources)
        .def("as_dict", &need_dict)
        .def("__repr__", [](const gh::Need& n) {
            return "<Need " + std::to_string(n.tiles) + " tiles, " + std::to_string(n.bytes) +
                   " bytes>";
        });
    py::class_<gh::SourceReport>(m, "SourceReport", "What one source gave a prepare.")
        .def_readonly("name", &gh::SourceReport::name)
        .def_readonly("title", &gh::SourceReport::title)
        .def_readonly("attribution", &gh::SourceReport::attribution)
        .def_readonly("height_reference", &gh::SourceReport::height_reference)
        .def_property_readonly("encoding",
                               [](const gh::SourceReport& s) { return encoding_name(s.encoding); })
        .def_property_readonly("surface",
                               [](const gh::SourceReport& s) { return surface_name(s.surface); })
        .def_readonly("level", &gh::SourceReport::level)
        .def_readonly("pixel_m", &gh::SourceReport::pixel_m)
        .def_readonly("levels_used", &gh::SourceReport::levels_used)
        .def_readonly("tiles_used", &gh::SourceReport::tiles_used)
        .def_readonly("tiles_no_data", &gh::SourceReport::tiles_no_data)
        .def_readonly("tiles_missing", &gh::SourceReport::tiles_missing)
        .def_readonly("tiles_not_needed", &gh::SourceReport::tiles_not_needed)
        .def_readonly("stores", &gh::SourceReport::stores)
        .def_readonly("downloaded", &gh::SourceReport::downloaded)
        .def("as_dict", &source_report_dict)
        .def("__repr__", [](const gh::SourceReport& s) {
            return "<SourceReport " + s.name + ": level " + std::to_string(s.level) + ", " +
                   std::to_string(s.tiles_used) + " used, " + std::to_string(s.tiles_no_data) +
                   " no data, " + std::to_string(s.tiles_missing) + " missing>";
        });
    py::class_<gh::Report>(m, "Report", "What made a prepare's answer (rule 13), or why it failed.")
        .def_readonly("ok", &gh::Report::ok)
        .def_readonly("error", &gh::Report::error)
        .def_readonly("need", &gh::Report::need)
        .def_readonly("sources", &gh::Report::sources)
        .def_readonly("geoid", &gh::Report::geoid)
        .def_readonly("problems", &gh::Report::problems)
        .def("as_dict", &report_dict, "The report as plain values (for JSON).")
        .def("__repr__", [](const gh::Report& r) {
            std::string names;
            for (const gh::SourceReport& s : r.sources) {
                names += (names.empty() ? "" : ", ") + s.name;
            }
            return std::string("<Report ") + (r.ok ? "ok" : "failed: " + r.error) + "; " + names +
                   ">";
        });

    // ----------------------------------------------------------------- prepared
    py::class_<Prepared, std::shared_ptr<Prepared>>(
        m, "Prepared",
        "Heights made ready by Heights.prepare(). Sample them with sample(), grid() and "
        "lowest_highest(); release() lets go of them (as does the end of a with block).")
        .def_property_readonly("handle", &Prepared::handle)
        .def_property_readonly("released", &Prepared::released)
        .def_property_readonly("report",
                               [](const Prepared& p) { return p.heights().report(p.handle()); })
        .def_property_readonly("ok",
                               [](const Prepared& p) { return p.heights().report(p.handle()).ok; })
        .def(
            "sample",
            [](const Prepared& p, const py::object& lon, const py::object& lat) {
                const gh::Heights& heights = p.heights();
                const Points points = points_of(lon, lat);
                return heights_out(points, [&](std::span<double> out) {
                    heights.sample(p.handle(), points.lons(), points.lats(), out);
                });
            },
            py::arg("lon"), py::arg("lat"),
            "Heights (metres, float64) at the points (degrees): arrays of one shape, or two "
            "numbers. NaN where no source has data; OutsideError for a point outside what was "
            "prepared.")
        .def(
            "grid",
            [](const Prepared& p, const py::object& area, int columns, int rows) {
                const gh::Heights& heights = p.heights();
                const auto a = area_of(area);
                std::vector<float> values;
                {
                    py::gil_scoped_release release;
                    values = heights.grid(p.handle(), a, columns, rows);
                }
                py::array_t<float> out({rows, columns});
                std::memcpy(out.mutable_data(), values.data(), values.size() * sizeof(float));
                return out;
            },
            py::arg("area"), py::arg("columns"), py::arg("rows"),
            "Heights over an area (west, south, east, north) as a float32 array of rows x "
            "columns: row 0 the north edge, column 0 the west edge.")
        .def(
            "lowest_highest",
            [](const Prepared& p, const py::object& area) {
                const gh::Heights& heights = p.heights();
                const auto a = area_of(area);
                std::array<double, 2> bounds{};
                {
                    py::gil_scoped_release release;
                    bounds = heights.lowest_highest(p.handle(), a);
                }
                return py::make_tuple(bounds[0], bounds[1]);
            },
            py::arg("area"),
            "(lowest, highest): true bounds of sample() in an area of what was prepared; NaN "
            "where nothing there has data.")
        .def("release", &Prepared::release)
        .def("__enter__", [](const std::shared_ptr<Prepared>& p) { return p; })
        .def("__exit__",
             [](Prepared& p, const py::args&) {
                 p.release();
                 return false;
             })
        .def("__repr__", [](const Prepared& p) {
            return "<Prepared " + std::to_string(p.handle()) +
                   (p.released() ? " (released)>" : ">");
        });

    // ----------------------------------------------------------------- the layer
    py::class_<Layer, std::shared_ptr<Layer>> layer(
        m, "Heights",
        "The height layer with a Host that reads files only (use mapglobe.heights.Heights).");
    layer
        .def(py::init([](std::vector<gh::HeightSource> sources, std::string root,
                         std::shared_ptr<gg::Geoid> geoid) {
                 return std::make_shared<Layer>(std::move(sources), std::move(root),
                                                std::move(geoid));
             }),
             py::arg("sources"), py::arg("root"), py::arg("geoid"))
        .def_property_readonly("sources", [](const Layer& l) { return l.heights.sources(); });
    def_request(
        layer, "need",
        [](const Layer& l, const py::object& area, const py::object& lon, const py::object& lat,
           const py::object& detail_m, const py::object& level, const py::object& sources,
           const std::string& surface, const std::string& missing, const std::string& network,
           const std::string& reference, const std::string& sea, const py::object& budget_bytes) {
            return l.heights.need(request_of(area, lon, lat, detail_m, level, sources, surface,
                                             missing, network, reference, sea, budget_bytes));
        },
        "What a request would need, at once: its tiles and their memory decoded.");
    def_request(
        layer, "prepare",
        [](Layer& l, const py::object& area, const py::object& lon, const py::object& lat,
           const py::object& detail_m, const py::object& level, const py::object& sources,
           const std::string& surface, const std::string& missing, const std::string& network,
           const std::string& reference, const std::string& sea, const py::object& budget_bytes) {
            const gh::Request request =
                request_of(area, lon, lat, detail_m, level, sources, surface, missing, network,
                           reference, sea, budget_bytes);
            gh::Handle handle = 0;
            {
                py::gil_scoped_release release;
                handle = l.heights.prepare_and_wait(request);
            }
            return std::make_shared<Prepared>(l.shared_from_this(), handle);
        },
        "Read what a request needs, and wait until it is ready (or has failed): a Prepared.");
    layer.def(
        "geoid_height",
        [](const Layer& l, const py::object& lon, const py::object& lat) {
            const Points p = points_of(lon, lat);
            return heights_out(
                p, [&](std::span<double> out) { l.heights.geoid_height(p.lons(), p.lats(), out); });
        },
        py::arg("lon"), py::arg("lat"),
        "The geoid's height above the ellipsoid (metres) at the points (degrees).");
}

} // namespace

namespace mapglobe_python {

void bind_heights(py::module_& m) {
    bind(m);
}

} // namespace mapglobe_python
