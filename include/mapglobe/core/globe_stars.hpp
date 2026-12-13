// GlobeStars: the bright stars, as data and as the view's night sky.
//
// The catalogue is the Yale Bright Star Catalogue, 5th revised edition (Hoffleit and
// Warren 1991, CDS catalogue V/50), bundled as data/bsc5_stars.csv (made by
// tools/make_stars.py). Its values are the catalogue's own: J2000 positions, proper
// motions, magnitudes and B-V colours. Frames are left to the user; the view turns the
// stars to ECEF for its time with j2000_to_ecef().

#pragma once

#include <mapglobe/core/vec.hpp>

#include <array>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace mapglobe::globe_stars {

struct Star {
    int hr = 0;          // the catalogue's number (HR)
    std::string name;    // Flamsteed number, Bayer letter, constellation ("58 Alp Ori"); may be ""
    double ra = 0.0;     // J2000 right ascension, degrees (FK5, equinox and epoch J2000.0)
    double dec = 0.0;    // J2000 declination, degrees
    double pm_ra = 0.0;  // proper motion on the sky, cos(dec) d(ra)/dt, arcsec per year
    double pm_dec = 0.0; // proper motion in declination, arcsec per year
    double vmag = 0.0;   // visual magnitude
    double b_v = std::numeric_limits<double>::quiet_NaN(); // B-V colour index; NaN: unknown
};

struct Catalogue {
    std::string notes;        // the file's # lines (the source and its credit), one per line
    std::vector<Star> stars;  // in the file's order (by HR)
};

/// The columns a star file has, in this order, on its first line that is not a note.
constexpr std::string_view CATALOGUE_HEADER = "hr,name,ra,dec,pm_ra,pm_dec,vmag,b_v";

/// A star file's text -> its stars (the format of tools/make_stars.py: # lines are notes,
/// then the header, then one row per star; b_v may be empty). Throws std::runtime_error
/// naming the line when the text is not such a file.
Catalogue read_catalogue(std::string_view text);

/// Greenwich mean sidereal time (IAU 1982), degrees in [0, 360). The time is taken as UT1
/// (UT1 - UTC, at most 0.9 s, is left out).
double greenwich_mean_sidereal_time(double unix_seconds);

/// Precession (IAU 1976): J2000 mean equator and equinox -> mean equator and equinox of
/// the date. The time is taken as TT (TT - UTC, about a minute, moves a star by less than
/// 0.001 arcseconds).
Mat3 precession(double unix_seconds);

/// J2000 directions -> ECEF for the time: precession, then the Earth's rotation by the
/// sidereal time. Nutation (up to 17 arcseconds), aberration (20), polar motion and
/// UT1 - UTC are left out: each is well under a pixel in a normal view.
Mat3 j2000_to_ecef(double unix_seconds);

/// The unit vector of a right ascension and declination (degrees): x towards ra 0, z north.
Vec3 direction(double ra, double dec);

/// A star's tint from its B-V colour, mostly white: the colour of its temperature
/// (Ballesteros 2012, then Tanner Helland's fit of the black body colours), mixed with
/// white. Its brightest channel is 1. White when b_v is NaN.
std::array<float, 3> star_colour(double b_v);

/// The view's instances: per star its J2000 direction (x, y, z), its tint (r, g, b) and
/// its visual magnitude, as float32 (globe_device::STAR_INSTANCE_FLOATS per star).
std::vector<float> star_instances(const Catalogue& catalogue);

} // namespace mapglobe::globe_stars
