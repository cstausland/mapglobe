// GlobeGeoid: the bundled EGM2008 grid, against GeographicLib's test heights of the full
// model (tests/data/geoid_heights.csv, made by tools/make_geoid.py), and the
// interpolation and the decoder on small grids made here.

#include <mapglobe/core/globe_geoid.hpp>
#include <mapglobe/core/globe_terrain.hpp>

#include <doctest/doctest.h>
#include <lodepng.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace gg = mapglobe::globe_geoid;

namespace {

std::vector<std::uint8_t> read_bytes(const char* path) {
    std::ifstream file(path, std::ios::binary);
    REQUIRE(file.good());
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// Decoded once: it takes a moment (9 MB of PNG).
const gg::Geoid& bundled() {
    static const gg::Geoid geoid =
        gg::Geoid::decode(read_bytes(MAPGLOBE_REPOSITORY_DIR "/data/egm2008-5.png"));
    return geoid;
}

// A 16-bit greyscale PNG of the given values (row by row) with the given tEXt chunks.
std::vector<std::uint8_t> grid_png(unsigned columns, unsigned rows,
                                   const std::vector<std::uint16_t>& values,
                                   const std::vector<std::pair<std::string, std::string>>& texts,
                                   unsigned bitdepth = 16) {
    lodepng::State state;
    state.info_raw.colortype = LCT_GREY;
    state.info_raw.bitdepth = bitdepth;
    state.info_png.color.colortype = LCT_GREY;
    state.info_png.color.bitdepth = bitdepth;
    state.encoder.auto_convert = 0;
    for (const auto& [key, text] : texts) {
        REQUIRE(lodepng_add_text(&state.info_png, key.c_str(), text.c_str()) == 0);
    }
    std::vector<unsigned char> raw;
    for (const std::uint16_t v : values) {
        if (bitdepth == 16) {
            raw.push_back(static_cast<unsigned char>(v >> 8));
        }
        raw.push_back(static_cast<unsigned char>(v & 0xFF));
    }
    std::vector<unsigned char> png;
    REQUIRE(lodepng::encode(png, raw, columns, rows, state) == 0);
    return {png.begin(), png.end()};
}

// An 8 x 5 grid (45 degrees a step): value 1000 + 10 x row + column; height -10 + 0.5 x
// value.
gg::Geoid small_grid() {
    std::vector<std::uint16_t> values;
    for (int row = 0; row < 5; ++row) {
        for (int column = 0; column < 8; ++column) {
            values.push_back(static_cast<std::uint16_t>(1000 + 10 * row + column));
        }
    }
    return gg::Geoid::decode(
        grid_png(8, 5, values, {{"Title", "small"}, {"Offset", "-10"}, {"Scale", "0.5"}}));
}

std::string decode_error(const std::vector<std::uint8_t>& png) {
    try {
        gg::Geoid::decode(png);
    } catch (const std::runtime_error& e) {
        return e.what();
    }
    return "(no error)";
}

} // namespace

TEST_CASE("geoid: the bundled grid is GeographicLib's egm2008-5") {
    const gg::Geoid& geoid = bundled();
    CHECK(geoid.columns() == 4320);
    CHECK(geoid.rows() == 2161);
    CHECK(geoid.step() == doctest::Approx(5.0 / 60.0).epsilon(1e-15));
    CHECK(geoid.offset() == -108.0);
    CHECK(geoid.scale() == 0.003);
    CHECK(geoid.title() == "EGM2008 geoid heights, 5' grid");
    // Values of egm2008-5.pgm, read from it with tools/make_geoid.py's reader.
    CHECK(geoid.value(0, 0) == 40966);     // 90N
    CHECK(geoid.value(1080, 0) == 41742);  // 0N 0E
    CHECK(geoid.value(361, 129) == 49120); // 59 55'N 10 45'E (Oslo)
    CHECK(geoid.value(2160, 0) == 25950);  // 90S
    CHECK(geoid.height(0.0, 0.0) == doctest::Approx(17.226).epsilon(1e-12));
    // The poles: one height whatever the longitude.
    for (const double lon : {-180.0, -73.2, 0.0, 45.0, 179.99}) {
        CHECK(geoid.height(lon, 90.0) == doctest::Approx(14.898).epsilon(1e-12));
        CHECK(geoid.height(lon, -90.0) == doctest::Approx(-30.150).epsilon(1e-12));
    }
    // Sea level's range, which the terrain's bounds take before a mesh is made
    const std::array<double, 2> all = geoid.range(-180.0, -90.0, 180.0, 90.0);
    MESSAGE("EGM2008's range on its grid: " << all[0] << " to " << all[1] << " m");
    CHECK(all[0] >= mapglobe::globe_terrain::GEOID_LOWEST);
    CHECK(all[1] <= mapglobe::globe_terrain::GEOID_HIGHEST);
    CHECK(all[0] < mapglobe::globe_terrain::GEOID_LOWEST + 1.0);
    CHECK(all[1] > mapglobe::globe_terrain::GEOID_HIGHEST - 1.0);
}

TEST_CASE("geoid: against the full EGM2008 model (GeographicLib's GeoidHeights.dat)") {
    const gg::Geoid& geoid = bundled();
    std::ifstream file(MAPGLOBE_REPOSITORY_DIR "/tests/data/geoid_heights.csv");
    REQUIRE(file.good());
    std::string line;
    int points = 0;
    double sum_squares = 0.0;
    double largest = 0.0;
    while (std::getline(file, line)) {
        if (line.empty() || line[0] == '#' || line.rfind("lat,", 0) == 0) {
            continue;
        }
        std::istringstream fields(line);
        double lat = 0, lon = 0, full = 0, bilinear = 0;
        char comma = 0;
        fields >> lat >> comma >> lon >> comma >> full >> comma >> bilinear;
        REQUIRE(!fields.fail());
        const double h = geoid.height(lon, lat);
        // The same interpolation as the tool's (and GeographicLib's)...
        REQUIRE(std::abs(h - bilinear) < 1e-8);
        // ...and as close to the full model as GeographicLib says the grid is: at most
        // 0.478 m, 12 mm RMS (over 5 million points).
        const double error = std::abs(h - full);
        largest = std::max(largest, error);
        sum_squares += error * error;
        ++points;
    }
    CHECK(points == 2000);
    CHECK(largest <= 0.478);
    CHECK(std::sqrt(sum_squares / points) < 0.015);
}

TEST_CASE("geoid: longitudes wrap, and the heights are continuous at 0 and 180") {
    const gg::Geoid& geoid = bundled();
    for (const double lat : {-89.99, -60.3, -0.01, 0.0, 12.345, 59.91, 89.5}) {
        for (const double lon : {-179.97, -33.3, 0.0, 10.75, 179.97}) {
            CHECK(geoid.height(lon + 360.0, lat) == doctest::Approx(geoid.height(lon, lat)).epsilon(1e-9));
            CHECK(geoid.height(lon - 720.0, lat) == doctest::Approx(geoid.height(lon, lat)).epsilon(1e-9));
        }
        CHECK(geoid.height(180.0, lat) == doctest::Approx(geoid.height(-180.0, lat)).epsilon(1e-12));
        CHECK(std::abs(geoid.height(-1e-9, lat) - geoid.height(1e-9, lat)) < 1e-6);
        CHECK(std::abs(geoid.height(359.999999999, lat) - geoid.height(0.0, lat)) < 1e-6);
    }
}

TEST_CASE("geoid: bilinear in the cell, on a small grid") {
    const gg::Geoid geoid = small_grid();
    CHECK(geoid.columns() == 8);
    CHECK(geoid.rows() == 5);
    CHECK(geoid.step() == 45.0);
    CHECK(geoid.title() == "small");
    // At the grid's points: the values.
    CHECK(geoid.height(45.0, 45.0) == doctest::Approx(-10 + 0.5 * 1011));
    CHECK(geoid.height(-45.0, 0.0) == doctest::Approx(-10 + 0.5 * 1027));   // column 7
    CHECK(geoid.height(90.0, -90.0) == doctest::Approx(-10 + 0.5 * 1042));  // the last row
    // In a cell: the mean of its corners at its centre; along an edge, linear.
    CHECK(geoid.height(22.5, 67.5) == doctest::Approx(-10 + 0.5 * (1000 + 1001 + 1010 + 1011) / 4.0));
    CHECK(geoid.height(56.25, 45.0) == doctest::Approx(-10 + 0.5 * (0.75 * 1011 + 0.25 * 1012)));
    CHECK(geoid.height(0.0, -56.25) == doctest::Approx(-10 + 0.5 * (0.75 * 1030 + 0.25 * 1040)));
    // Across the 180th meridian's other side, the last column to the first.
    CHECK(geoid.height(337.5, 0.0) == doctest::Approx(-10 + 0.5 * (1027 + 1020) / 2.0));
    CHECK(geoid.height(-22.5, 0.0) == doctest::Approx(-10 + 0.5 * (1027 + 1020) / 2.0));
}

TEST_CASE("geoid: NaN, latitudes outside -90..90 and arrays") {
    const gg::Geoid geoid = small_grid();
    CHECK(std::isnan(geoid.height(std::nan(""), 10.0)));
    CHECK(std::isnan(geoid.height(10.0, std::nan(""))));
    CHECK(std::isnan(geoid.height(INFINITY, 10.0)));
    CHECK_THROWS_WITH_AS(geoid.height(0.0, 90.5), "geoid height: latitude 90.5 is outside -90..90",
                         std::invalid_argument);
    CHECK_THROWS_AS(geoid.height(0.0, -INFINITY), std::invalid_argument);

    const std::vector<double> lon = {45.0, 22.5, -45.0, std::nan("")};
    const std::vector<double> lat = {45.0, 67.5, 0.0, 0.0};
    std::vector<double> out(4);
    geoid.heights(lon, lat, out);
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK(out[i] == geoid.height(lon[i], lat[i]));
    }
    CHECK(std::isnan(out[3]));
    std::vector<double> short_out(3);
    CHECK_THROWS_WITH_AS(geoid.heights(lon, lat, short_out),
                         "geoid heights: 4 longitudes, 4 latitudes and room for 3 heights",
                         std::invalid_argument);
    const std::vector<double> bad_lat = {0.0, 0.0, -91.0, 0.0};
    CHECK_THROWS_WITH_AS(geoid.heights(lon, bad_lat, out),
                         "geoid heights: latitude -91.0 (point 2) is outside -90..90",
                         std::invalid_argument);
}

TEST_CASE("geoid: what the decoder refuses") {
    const std::vector<std::uint16_t> values(8 * 5, 1000);
    const std::vector<std::pair<std::string, std::string>> texts = {{"Offset", "-10"},
                                                                    {"Scale", "0.5"}};
    const std::string not_png = decode_error({'n', 'o', 't', ' ', 'a', ' ', 'P', 'N', 'G'});
    CHECK(not_png.rfind("geoid grid: not a PNG file (", 0) == 0);
    CHECK(decode_error(grid_png(8, 5, values, texts, 8)) ==
          "geoid grid: the PNG must be 16-bit greyscale, not colour type 0 with 8 bits");
    CHECK(decode_error(grid_png(8, 4, std::vector<std::uint16_t>(32, 1000), texts)) ==
          "geoid grid: 8 x 4 values is not a grid over the whole Earth (columns a multiple of "
          "4, at most 21600, and half as many rows plus one)");
    CHECK(decode_error(grid_png(6, 4, std::vector<std::uint16_t>(24, 1000), texts)).find(
              "6 x 4 values is not a grid") != std::string::npos);
    CHECK(decode_error(grid_png(8, 5, values, {{"Scale", "0.5"}})) ==
          "geoid grid: no tEXt chunk Offset (a file of tools/make_geoid.py has one)");
    CHECK(decode_error(grid_png(8, 5, values, {{"Offset", "-10"}, {"Scale", "x"}})) ==
          "geoid grid: Scale is not a number: 'x'");
    CHECK(decode_error(grid_png(8, 5, values, {{"Offset", "-10"}, {"Scale", "0"}})) ==
          "geoid grid: Scale must be above 0");
    // A PNG cut short: its header is whole, its data is not.
    std::vector<std::uint8_t> cut = grid_png(8, 5, values, texts);
    cut.resize(cut.size() - 20);
    CHECK(decode_error(cut).rfind("geoid grid: the PNG could not be decoded (", 0) == 0);
}

TEST_CASE("geoid: lowest and highest over an area") {
    const gg::Geoid geoid = small_grid();
    // Rows 1 and 2 (45N and 0), columns 0 and 1 (0 and 45E): values 1010 to 1021
    CHECK(geoid.range(0.0, 0.0, 45.0, 45.0) == std::array{495.0, 500.5});
    // Across 180: columns 3 to 5 (135E to 135W), rows 1 to 3: values 1013 to 1035
    CHECK(geoid.range(170.0, -10.0, -170.0, 10.0) == std::array{496.5, 507.5});
    // The whole Earth
    CHECK(geoid.range(-180.0, -90.0, 180.0, 90.0) == std::array{490.0, 513.5});
    // True bounds of height() inside, on the bundled grid as well
    for (const gg::Geoid* g : {&geoid, &bundled()}) {
        for (const std::array<double, 4>& area :
             {std::array{4.0, 57.0, 32.0, 72.0}, std::array{-75.3, -12.1, -60.2, 5.7},
              std::array{175.5, -45.0, -170.25, -30.0}, std::array{10.01, 60.02, 10.03, 60.04}}) {
            const auto [lowest, highest] = g->range(area[0], area[1], area[2], area[3]);
            const double width = area[2] >= area[0] ? area[2] - area[0] : area[2] + 360.0 - area[0];
            for (int i = 0; i <= 40; ++i) {
                for (int j = 0; j <= 40; ++j) {
                    const double h = g->height(area[0] + width * i / 40.0,
                                               area[1] + (area[3] - area[1]) * j / 40.0);
                    CHECK(h >= lowest);
                    CHECK(h <= highest);
                }
            }
        }
    }
}
