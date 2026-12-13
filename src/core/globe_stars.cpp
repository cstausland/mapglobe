#include <mapglobe/core/globe_stars.hpp>

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/py.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <stdexcept>

namespace mapglobe::globe_stars {

namespace {

constexpr double UNIX_J2000 = 946728000.0; // 2000-01-01 12:00 UTC, as unix seconds
constexpr double SECONDS_PER_DAY = 86400.0;
constexpr double DAYS_PER_CENTURY = 36525.0;
constexpr double ARCSEC = 3.14159265358979323846 / (180.0 * 3600.0);
constexpr std::size_t COLUMNS = 8;

[[noreturn]] void fail(std::size_t line_no, const std::string& what) {
    throw std::runtime_error("star catalogue, line " + std::to_string(line_no) + ": " + what);
}

std::string_view trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r");
    if (first == std::string_view::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
}

std::vector<std::string_view> split(std::string_view text) {
    std::vector<std::string_view> fields;
    std::size_t start = 0;
    while (true) {
        const std::size_t comma = text.find(',', start);
        fields.push_back(trim(text.substr(start, comma - start)));
        if (comma == std::string_view::npos) {
            return fields;
        }
        start = comma + 1;
    }
}

double finite_number(std::string_view text, std::size_t line_no, const char* column) {
    const std::optional<double> value = py::parse_float(text);
    if (!value || !std::isfinite(*value)) {
        fail(line_no, std::string(column) + " is not a number: '" + std::string(text) + "'");
    }
    return *value;
}

// Rotations of the frame (not of the vector) about z and y by an angle in radians.
Mat3 frame_rotation_z(double angle) {
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    return Mat3::rows({c, s, 0.0}, {-s, c, 0.0}, {0.0, 0.0, 1.0});
}

Mat3 frame_rotation_y(double angle) {
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    return Mat3::rows({c, 0.0, -s}, {0.0, 1.0, 0.0}, {s, 0.0, c});
}

} // namespace

Catalogue read_catalogue(std::string_view text) {
    Catalogue catalogue;
    bool header_seen = false;
    std::size_t line_no = 0;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        const std::string_view line = trim(text.substr(start, end - start));
        start = end + 1;
        line_no += 1;
        if (line.empty()) {
            continue;
        }
        if (line.front() == '#') {
            catalogue.notes += std::string(trim(line.substr(1)));
            catalogue.notes += '\n';
            continue;
        }
        if (!header_seen) {
            if (line != CATALOGUE_HEADER) {
                fail(line_no, "the header should be '" + std::string(CATALOGUE_HEADER) + "'");
            }
            header_seen = true;
            continue;
        }
        const std::vector<std::string_view> fields = split(line);
        if (fields.size() != COLUMNS) {
            fail(line_no, std::to_string(fields.size()) + " columns, not " +
                              std::to_string(COLUMNS));
        }
        Star star;
        const std::optional<std::int64_t> hr = py::parse_int(fields[0]);
        if (!hr || *hr < 0 || *hr > 1000000000) {
            fail(line_no, "hr is not a number: '" + std::string(fields[0]) + "'");
        }
        star.hr = static_cast<int>(*hr);
        star.name = std::string(fields[1]);
        star.ra = finite_number(fields[2], line_no, "ra");
        star.dec = finite_number(fields[3], line_no, "dec");
        star.pm_ra = finite_number(fields[4], line_no, "pm_ra");
        star.pm_dec = finite_number(fields[5], line_no, "pm_dec");
        star.vmag = finite_number(fields[6], line_no, "vmag");
        if (!fields[7].empty()) {
            star.b_v = finite_number(fields[7], line_no, "b_v");
        }
        if (star.ra < 0.0 || star.ra >= 360.0 || star.dec < -90.0 || star.dec > 90.0) {
            fail(line_no, "the position is outside the sky");
        }
        catalogue.stars.push_back(std::move(star));
    }
    if (!header_seen) {
        fail(line_no, "no header ('" + std::string(CATALOGUE_HEADER) + "')");
    }
    return catalogue;
}

double greenwich_mean_sidereal_time(double unix_seconds) {
    const double days = (unix_seconds - UNIX_J2000) / SECONDS_PER_DAY;
    const double t = days / DAYS_PER_CENTURY;
    // Meeus, Astronomical Algorithms, (12.4).
    const double degrees = 280.46061837 + 360.98564736629 * days + 0.000387933 * t * t -
                           t * t * t / 38710000.0;
    return py::mod(degrees, 360.0);
}

Mat3 precession(double unix_seconds) {
    const double t = (unix_seconds - UNIX_J2000) / SECONDS_PER_DAY / DAYS_PER_CENTURY;
    // Lieske et al. 1977 from the fixed epoch J2000 (Meeus (21.3)), arcseconds.
    const double zeta = ((0.017998 * t + 0.30188) * t + 2306.2181) * t;
    const double z = ((0.018203 * t + 1.09468) * t + 2306.2181) * t;
    const double theta = ((-0.041833 * t - 0.42665) * t + 2004.3109) * t;
    return frame_rotation_z(-z * ARCSEC) * frame_rotation_y(theta * ARCSEC) *
           frame_rotation_z(-zeta * ARCSEC);
}

Mat3 j2000_to_ecef(double unix_seconds) {
    return frame_rotation_z(py::radians(greenwich_mean_sidereal_time(unix_seconds))) *
           precession(unix_seconds);
}

Vec3 direction(double ra, double dec) {
    const double a = py::radians(ra);
    const double d = py::radians(dec);
    return {std::cos(d) * std::cos(a), std::cos(d) * std::sin(a), std::sin(d)};
}

std::array<float, 3> star_colour(double b_v) {
    if (std::isnan(b_v)) {
        return {1.0f, 1.0f, 1.0f};
    }
    const double bv = std::clamp(b_v, -0.4, 2.0);
    // Ballesteros 2012: the temperature of a black body of this B-V.
    const double kelvin = 4600.0 * (1.0 / (0.92 * bv + 1.7) + 1.0 / (0.92 * bv + 0.62));
    // Tanner Helland's fit of the black body colours (0..255).
    const double h = kelvin / 100.0;
    double r = 255.0;
    double g = 0.0;
    double b = 255.0;
    if (h <= 66.0) {
        g = 99.4708025861 * std::log(h) - 161.1195681661;
        b = h <= 19.0 ? 0.0 : 138.5177312231 * std::log(h - 10.0) - 305.0447927307;
    } else {
        r = 329.698727446 * std::pow(h - 60.0, -0.1332047592);
        g = 288.1221695283 * std::pow(h - 60.0, -0.0755148492);
    }
    const double channels[3] = {std::clamp(r, 0.0, 255.0), std::clamp(g, 0.0, 255.0),
                                std::clamp(b, 0.0, 255.0)};
    const double brightest = std::max({channels[0], channels[1], channels[2], 1.0});
    // Mostly white: stars look nearly white to the eye, apart from the reddest.
    constexpr double SATURATION = 0.45;
    std::array<float, 3> colour{};
    for (int k = 0; k < 3; ++k) {
        colour[static_cast<std::size_t>(k)] =
            static_cast<float>(1.0 - SATURATION + SATURATION * channels[k] / brightest);
    }
    const float top = std::max({colour[0], colour[1], colour[2]});
    for (float& c : colour) {
        c /= top;
    }
    return colour;
}

std::vector<float> star_instances(const Catalogue& catalogue) {
    std::vector<float> data;
    data.reserve(catalogue.stars.size() * globe_device::STAR_INSTANCE_FLOATS);
    for (const Star& star : catalogue.stars) {
        const Vec3 d = direction(star.ra, star.dec);
        const std::array<float, 3> tint = star_colour(star.b_v);
        data.insert(data.end(), {static_cast<float>(d.x), static_cast<float>(d.y),
                                 static_cast<float>(d.z), tint[0], tint[1], tint[2],
                                 static_cast<float>(star.vmag)});
    }
    return data;
}

} // namespace mapglobe::globe_stars
