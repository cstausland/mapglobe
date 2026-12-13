#include <mapglobe/core/globe_geoid.hpp>

#include <mapglobe/core/py.hpp>

#include <lodepng.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>

namespace mapglobe::globe_geoid {

namespace {

// The finest grid taken: 1' (21600 x 10801 values, 467 MB in memory). A finer one would be
// a mistake, and a PNG that claims one would make the decoder ask for gigabytes.
constexpr unsigned MOST_COLUMNS = 21600;

[[noreturn]] void fail(const std::string& what) {
    throw std::runtime_error("geoid grid: " + what);
}

std::optional<std::string> text_chunk(const LodePNGInfo& info, std::string_view key) {
    for (std::size_t i = 0; i < info.text_num; ++i) {
        if (key == info.text_keys[i]) {
            return std::string(info.text_strings[i]);
        }
    }
    return std::nullopt;
}

double number_chunk(const LodePNGInfo& info, std::string_view key) {
    const std::optional<std::string> text = text_chunk(info, key);
    if (!text) {
        fail("no tEXt chunk " + std::string(key) + " (a file of tools/make_geoid.py has one)");
    }
    const std::optional<double> value = py::parse_float(*text);
    if (!value || !std::isfinite(*value)) {
        fail(std::string(key) + " is not a number: '" + *text + "'");
    }
    return *value;
}

} // namespace

Geoid Geoid::decode(std::span<const std::uint8_t> png) {
    lodepng::State state;
    unsigned columns = 0;
    unsigned rows = 0;
    // The header first, so that a file of the wrong kind or size is refused before it is
    // decoded.
    if (const unsigned error = lodepng_inspect(&columns, &rows, &state, png.data(), png.size())) {
        fail(std::string("not a PNG file (") + lodepng_error_text(error) + ")");
    }
    const LodePNGColorMode& colour = state.info_png.color;
    if (colour.colortype != LCT_GREY || colour.bitdepth != 16) {
        fail("the PNG must be 16-bit greyscale, not colour type " +
             std::to_string(colour.colortype) + " with " + std::to_string(colour.bitdepth) +
             " bits");
    }
    if (columns < 4 || columns > MOST_COLUMNS || columns % 4 != 0 || rows != columns / 2 + 1) {
        fail(std::to_string(columns) + " x " + std::to_string(rows) +
             " values is not a grid over the whole Earth (columns a multiple of 4, at most " +
             std::to_string(MOST_COLUMNS) + ", and half as many rows plus one)");
    }

    state.info_raw.colortype = LCT_GREY;
    state.info_raw.bitdepth = 16;
    std::vector<unsigned char> bytes;
    if (const unsigned error = lodepng::decode(bytes, columns, rows, state, png.data(), png.size())) {
        fail(std::string("the PNG could not be decoded (") + lodepng_error_text(error) + ")");
    }

    Geoid geoid;
    geoid.columns_ = static_cast<int>(columns);
    geoid.rows_ = static_cast<int>(rows);
    geoid.offset_ = number_chunk(state.info_png, "Offset");
    geoid.scale_ = number_chunk(state.info_png, "Scale");
    geoid.title_ = text_chunk(state.info_png, "Title").value_or("");
    if (!(geoid.scale_ > 0.0)) {
        fail("Scale must be above 0");
    }
    // PNG stores 16-bit values with the high byte first.
    const std::size_t count = static_cast<std::size_t>(columns) * rows;
    geoid.values_.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        geoid.values_[i] = static_cast<std::uint16_t>(bytes[2 * i] << 8 | bytes[2 * i + 1]);
    }
    return geoid;
}

double Geoid::height(double lon, double lat) const {
    if (std::isnan(lon) || std::isnan(lat)) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    if (!(lat >= -90.0 && lat <= 90.0)) {
        throw std::invalid_argument("geoid height: latitude " + py::repr(lat) +
                                    " is outside -90..90");
    }
    if (!std::isfinite(lon)) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    // As GeographicLib's Geoid::height without the cubic fit: the cell's four values,
    // weighted by the position in it. The rows' middle is the equator; the last cell
    // reaches the south pole.
    const int half = (rows_ - 1) / 2;
    double fx = std::remainder(lon, 360.0) * (columns_ / 360.0);
    double fy = -lat * ((rows_ - 1) / 180.0);
    int ix = static_cast<int>(std::floor(fx));
    int iy = std::min(half - 1, static_cast<int>(std::floor(fy)));
    fx -= ix;
    fy -= iy;
    iy += half;
    ix += ix < 0 ? columns_ : (ix >= columns_ ? -columns_ : 0);
    const int ix1 = ix + 1 == columns_ ? 0 : ix + 1;
    const double v00 = value(iy, ix);
    const double v01 = value(iy, ix1);
    const double v10 = value(iy + 1, ix);
    const double v11 = value(iy + 1, ix1);
    const double a = (1 - fx) * v00 + fx * v01;
    const double b = (1 - fx) * v10 + fx * v11;
    return offset_ + scale_ * ((1 - fy) * a + fy * b);
}

void Geoid::heights(std::span<const double> lon, std::span<const double> lat,
                    std::span<double> out) const {
    if (lon.size() != lat.size() || out.size() != lon.size()) {
        throw std::invalid_argument("geoid heights: " + std::to_string(lon.size()) +
                                    " longitudes, " + std::to_string(lat.size()) +
                                    " latitudes and room for " + std::to_string(out.size()) +
                                    " heights");
    }
    for (std::size_t i = 0; i < lon.size(); ++i) {
        if (lat[i] < -90.0 || lat[i] > 90.0) {
            throw std::invalid_argument("geoid heights: latitude " + py::repr(lat[i]) +
                                        " (point " + std::to_string(i) +
                                        ") is outside -90..90");
        }
        out[i] = height(lon[i], lat[i]);
    }
}

std::array<double, 2> Geoid::range(double west, double south, double east, double north) const {
    const double per_degree = columns_ / 360.0;
    const int r0 = std::clamp(static_cast<int>(std::floor((90.0 - north) * per_degree)), 0, rows_ - 1);
    const int r1 = std::clamp(static_cast<int>(std::ceil((90.0 - south) * per_degree)), 0, rows_ - 1);
    double width = east - west;
    if (width < 0.0) {
        width += 360.0;
    }
    const double w = west - 360.0 * std::floor(west / 360.0); // 0..360
    const long long c0 = static_cast<long long>(std::floor(w * per_degree));
    const long long c1 = static_cast<long long>(std::ceil((w + width) * per_degree));
    const long long count = std::min<long long>(c1 - c0 + 1, columns_);
    std::uint16_t lowest = 65535;
    std::uint16_t highest = 0;
    for (int r = r0; r <= r1; ++r) {
        for (long long i = 0; i < count; ++i) {
            const std::uint16_t v = value(r, static_cast<int>((c0 + i) % columns_));
            lowest = std::min(lowest, v);
            highest = std::max(highest, v);
        }
    }
    return {offset_ + scale_ * lowest, offset_ + scale_ * highest};
}

} // namespace mapglobe::globe_geoid
