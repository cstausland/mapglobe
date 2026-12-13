// GlobeGeoid: the height of mean sea level above the WGS84 ellipsoid.
//
// The model is EGM2008, bundled as one grid of 5' (data/egm2008-5.png, made by
// tools/make_geoid.py from GeographicLib's egm2008-5 grid). Heights between the grid's
// points are interpolated bilinearly, as GeographicLib's Geoid class does without its
// cubic fit: against the full model that is at most 0.48 m off, 12 mm RMS. The grid is
// held whole in memory (17.8 MB), so a height is answered at once.
//
// A height above mean sea level is a height above the ellipsoid minus the geoid's height:
// msl = ellipsoid - height(lon, lat).

#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace mapglobe::globe_geoid {

/// The bundled grid's file name, in mapglobe/data.
inline constexpr const char* GEOID_FILE = "egm2008-5.png";

/// A geoid grid: one value at each point of a grid over the whole Earth, rows from 90N to
/// 90S (both poles included), each row from 0E eastwards, as many rows as half the
/// columns plus one. Height = offset + scale x value.
class Geoid {
public:
    /// A grid from a 16-bit greyscale PNG as tools/make_geoid.py writes it: tEXt chunks
    /// Offset and Scale give the heights, and Title names the grid. Throws
    /// std::runtime_error ("geoid grid: ...") for anything else.
    static Geoid decode(std::span<const std::uint8_t> png);

    /// The geoid's height above the WGS84 ellipsoid in metres, at a longitude and latitude
    /// in degrees. Any longitude is taken (it wraps); NaN in either gives NaN. Throws
    /// std::invalid_argument for a latitude outside -90..90.
    double height(double lon, double lat) const;

    /// height() for arrays of points: out[i] = height(lon[i], lat[i]). Throws
    /// std::invalid_argument when the sizes differ, or naming the first latitude outside
    /// -90..90 (out is then partly written).
    void heights(std::span<const double> lon, std::span<const double> lat,
                 std::span<double> out) const;

    /// The lowest and highest height of the grid's points in the cells over an area
    /// (degrees; an east below the west crosses 180): true bounds of height() in it.
    std::array<double, 2> range(double west, double south, double east, double north) const;

    int columns() const { return columns_; }
    int rows() const { return rows_; }
    double step() const { return 360.0 / columns_; } // degrees between the grid's points
    double offset() const { return offset_; }
    double scale() const { return scale_; }
    const std::string& title() const { return title_; } // as the file names the grid
    /// The grid's raw value at a row (0 at 90N) and column (0 at 0E).
    std::uint16_t value(int row, int column) const {
        return values_[static_cast<std::size_t>(row) * columns_ + column];
    }

private:
    Geoid() = default;

    std::vector<std::uint16_t> values_; // row by row
    int columns_ = 0;
    int rows_ = 0;
    double offset_ = 0.0;
    double scale_ = 0.0;
    std::string title_;
};

} // namespace mapglobe::globe_geoid
