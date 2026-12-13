// GlobeStars: the catalogue, sidereal time, precession and the stars' tints. Reference
// values from Meeus, Astronomical
// Algorithms (2nd ed.), examples 12.a, 12.b and 21.b.

#include <mapglobe/core/globe_device.hpp>
#include <mapglobe/core/globe_stars.hpp>
#include <mapglobe/core/py.hpp>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace gs = mapglobe::globe_stars;
using mapglobe::Mat3;
using mapglobe::Vec3;

namespace {

std::string bundled_text() {
    std::ifstream file(MAPGLOBE_REPOSITORY_DIR "/data/bsc5_stars.csv", std::ios::binary);
    REQUIRE(file.good());
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

// The right ascension and declination (degrees) of a unit vector.
void ra_dec(Vec3 v, double& ra, double& dec) {
    ra = mapglobe::py::mod(mapglobe::py::degrees(std::atan2(v.y, v.x)), 360.0);
    dec = mapglobe::py::degrees(std::asin(v.z));
}

std::string error_of(const std::string& text) {
    try {
        gs::read_catalogue(text);
    } catch (const std::runtime_error& e) {
        return e.what();
    }
    return "";
}

} // namespace

TEST_CASE("stars: Greenwich mean sidereal time (Meeus 12.a, 12.b)") {
    // 1987 April 10, 0h UT: 13h10m46.3668s.
    // Meeus gives them to 0.0001 s of time (4e-7 degrees).
    CHECK(std::abs(gs::greenwich_mean_sidereal_time(545011200.0) - 197.693195) < 1e-6);
    // 1987 April 10, 19h21m UT: 8h34m57.0896s.
    CHECK(std::abs(gs::greenwich_mean_sidereal_time(545080860.0) - 128.73787333) < 1e-6);
    // J2000.0 (2000 January 1, 12h).
    CHECK(std::abs(gs::greenwich_mean_sidereal_time(946728000.0) - 280.46061837) < 1e-9);
}

TEST_CASE("stars: precession from J2000 (Meeus 21.b, theta Persei)") {
    // The J2000 position moved by its proper motion to JD 2462088.69 (2028 November 13.19).
    const double when = (2462088.69 - 2440587.5) * 86400.0;
    const Vec3 moved = gs::precession(when) * gs::direction(41.054063, 49.227750);
    double ra = 0.0;
    double dec = 0.0;
    ra_dec(moved, ra, dec);
    // 2h46m11.331s, +49 20' 54.54"; within 0.1 arcseconds.
    CHECK(std::abs(ra - 41.547214) * std::cos(mapglobe::py::radians(dec)) < 0.1 / 3600.0);
    CHECK(std::abs(dec - 49.348483) < 0.1 / 3600.0);

    // None at J2000.0 itself.
    const Mat3 none = gs::precession(946728000.0);
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            CHECK(none.m[i][j] == doctest::Approx(i == j ? 1.0 : 0.0));
        }
    }
}

TEST_CASE("stars: J2000 to ECEF turns by the sidereal time") {
    // At J2000.0 the star on Greenwich's meridian on the equator has the sidereal time as
    // its right ascension.
    const Vec3 v = gs::j2000_to_ecef(946728000.0) * gs::direction(280.46061837, 0.0);
    CHECK(v.x == doctest::Approx(1.0));
    CHECK(v.y == doctest::Approx(0.0).epsilon(1e-12));
    CHECK(v.z == doctest::Approx(0.0).epsilon(1e-12));

    // A rotation at any time: its rows are orthonormal.
    const Mat3 m = gs::j2000_to_ecef(1.8e9);
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            CHECK(dot(m.row(i), m.row(j)) == doctest::Approx(i == j ? 1.0 : 0.0));
        }
    }
    CHECK(dot(cross(m.row(0), m.row(1)), m.row(2)) == doctest::Approx(1.0));

    // The celestial pole of the date is the Earth's axis.
    const Vec3 pole = transpose(gs::precession(1.8e9)) * Vec3{0.0, 0.0, 1.0};
    const Vec3 axis = m * pole;
    CHECK(axis.z == doctest::Approx(1.0));
}

TEST_CASE("stars: reading a star file") {
    const gs::Catalogue c = gs::read_catalogue(
        "# A note\r\n#second\r\n\r\nhr,name,ra,dec,pm_ra,pm_dec,vmag,b_v\r\n"
        "7,,1.5,-2.25,0.001,-0.002,6.10,\r\n"
        "2491,9 Alp CMa,101.28708,-16.71611,-0.553,-1.205,-1.46,0.00\n");
    CHECK(c.notes == "A note\nsecond\n");
    REQUIRE(c.stars.size() == 2);
    CHECK(c.stars[0].hr == 7);
    CHECK(c.stars[0].name.empty());
    CHECK(c.stars[0].ra == 1.5);
    CHECK(c.stars[0].dec == -2.25);
    CHECK(c.stars[0].pm_ra == 0.001);
    CHECK(c.stars[0].pm_dec == -0.002);
    CHECK(c.stars[0].vmag == doctest::Approx(6.1));
    CHECK(std::isnan(c.stars[0].b_v));
    CHECK(c.stars[1].name == "9 Alp CMa");
    CHECK(c.stars[1].b_v == 0.0);

    CHECK(error_of("hr,name\n") == "star catalogue, line 1: the header should be "
                                   "'hr,name,ra,dec,pm_ra,pm_dec,vmag,b_v'");
    CHECK(error_of("# only notes\n") ==
          "star catalogue, line 1: no header ('hr,name,ra,dec,pm_ra,pm_dec,vmag,b_v')");
    CHECK(error_of("hr,name,ra,dec,pm_ra,pm_dec,vmag,b_v\n1,a,2,3\n") ==
          "star catalogue, line 2: 4 columns, not 8");
    CHECK(error_of("hr,name,ra,dec,pm_ra,pm_dec,vmag,b_v\n\n1,a,2,x,0,0,5,\n") ==
          "star catalogue, line 3: dec is not a number: 'x'");
    CHECK(error_of("hr,name,ra,dec,pm_ra,pm_dec,vmag,b_v\n1,a,2,3,0,0,nan,\n") ==
          "star catalogue, line 2: vmag is not a number: 'nan'");
    CHECK(error_of("hr,name,ra,dec,pm_ra,pm_dec,vmag,b_v\n1,a,360,3,0,0,5,\n") ==
          "star catalogue, line 2: the position is outside the sky");
}

TEST_CASE("stars: the bundled catalogue") {
    const gs::Catalogue c = gs::read_catalogue(bundled_text());
    CHECK(c.stars.size() == 9096);
    CHECK(c.notes.find("Hoffleit & Warren 1991") != std::string::npos);
    const gs::Star* sirius = nullptr;
    const gs::Star* brightest = &c.stars.front();
    int no_colour = 0;
    for (const gs::Star& star : c.stars) {
        if (star.hr == 2491) {
            sirius = &star;
        }
        if (star.vmag < brightest->vmag) {
            brightest = &star;
        }
        no_colour += std::isnan(star.b_v) ? 1 : 0;
    }
    REQUIRE(sirius != nullptr);
    CHECK(brightest == sirius);
    CHECK(sirius->name == "9 Alp CMa");
    // 06h45m08.9s, -16 42' 58"
    CHECK(sirius->ra == doctest::Approx((6.0 + 45.0 / 60.0 + 8.9 / 3600.0) * 15.0).epsilon(1e-7));
    CHECK(sirius->dec == doctest::Approx(-(16.0 + 42.0 / 60.0 + 58.0 / 3600.0)).epsilon(1e-7));
    CHECK(sirius->pm_ra == -0.553);
    CHECK(sirius->pm_dec == -1.205);
    CHECK(sirius->vmag == -1.46);
    CHECK(sirius->b_v == 0.0);
    CHECK(no_colour == 310); // the catalogue has no B-V for these

    const std::vector<float> instances = gs::star_instances(c);
    REQUIRE(instances.size() == c.stars.size() * mapglobe::globe_device::STAR_INSTANCE_FLOATS);
    const Vec3 d = gs::direction(c.stars[0].ra, c.stars[0].dec);
    CHECK(instances[0] == doctest::Approx(d.x));
    CHECK(instances[2] == doctest::Approx(d.z));
    CHECK(instances[6] == doctest::Approx(c.stars[0].vmag));
}

TEST_CASE("stars: tints") {
    const auto white = gs::star_colour(std::nan(""));
    CHECK(white == std::array<float, 3>{1.0f, 1.0f, 1.0f});
    const double colours[] = {-0.4, -0.2, 0.0, 0.3, 0.65, 1.0, 1.5, 1.85, 2.5};
    for (double b_v : colours) {
        const auto c = gs::star_colour(b_v);
        CHECK(std::max({c[0], c[1], c[2]}) == doctest::Approx(1.0));
        CHECK(std::min({c[0], c[1], c[2]}) > 0.5f); // mostly white
    }
    const auto blue = gs::star_colour(-0.2);  // Rigel-like
    const auto red = gs::star_colour(1.85);   // Betelgeuse
    CHECK(blue[2] > blue[0]);
    CHECK(red[0] > red[2]);
    CHECK(red[2] < red[0] - 0.15f);
}
