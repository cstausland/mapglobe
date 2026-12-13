// GlobeAtmosphere: the air's tables for the lit look.
//
// The method is Hillaire's ("A Scalable and Production Ready Sky and Atmosphere Rendering
// Technique", 2020): what is left of light that crosses the air (transmittance) and the
// light the air scatters more than once (multiple scattering) are kept in small tables, and
// the shaders march along each ray through the air with them (the sky, from the ground and
// from space; the haze over distant ground). A third table holds the sky's light on level
// ground (irradiance), as in Bruneton's model (2017). The tables depend on the air alone,
// not on the time or the view: they are computed once, on the CPU, and the shaders read
// them from one texture.
//
// The texture: TABLES_WIDTH x TABLES_HEIGHT RGBA pixels, top row first, kept as 16-bit
// floats. The tables lie side by side in it (their top left pixel, their size):
//   transmittance          (0, 0)    256 x 64   across: the ray's angle, down: the height
//   multiple scattering    (0, 64)    32 x 32   across: the sun's angle, down: the height
//   irradiance             (32, 64)   64 x 16   across: the sun's angle, down: the height
// Alpha is 1. A table's first and last texels hold its range's ends, and a lookup stays
// between their centres, so the filter never reaches the table beside it.
//
// The air is a spherical shell around a spherical Earth. The globe's ellipsoid becomes the
// sphere of radius a when ECEF z is multiplied by ELLIPSOID_TO_SPHERE (a / b), which the
// shaders do; a height there differs from the true height by at most 0.34 %. Below the sea
// (r < bottom_radius) the tables are read at the sea.
//
// Units: metres. Light is relative to the sun's: the sun's illuminance at the top of the
// air is 1 in each colour (r, g, b). r is a distance from the Earth's centre, mu the cosine
// of a ray's angle from the zenith, mu_s that of the sun's.

#pragma once

#include <mapglobe/core/vec.hpp>

#include <array>
#include <limits>
#include <memory>
#include <vector>

namespace mapglobe::globe_atmosphere {

/// Light, or a coefficient, per colour: r, g, b.
using Rgb = std::array<double, 3>;

constexpr double ELLIPSOID_TO_SPHERE = 6378137.0 / (6378137.0 * (1.0 - 1.0 / 298.257223563));
/// The sun's disc, as seen from the Earth: its radius, in radians (Bruneton 2017).
constexpr double SUN_ANGULAR_RADIUS = 0.004675;

/// The air: the Earth's, with Hillaire's values (which are Bruneton's). Coefficients per
/// metre, at sea level; the densities fall off with the height as exp(-h / scale height),
/// the ozone's as a tent.
struct Atmosphere {
    double bottom_radius = 6378137.0;          // the sea, where the ellipsoid is a sphere
    double top_radius = 6378137.0 + 100000.0; // above it the air is left out
    Rgb rayleigh_scattering = {5.802e-6, 13.558e-6, 33.1e-6}; // molecules: the blue sky
    double rayleigh_scale_height = 8000.0;
    double mie_scattering = 3.996e-6; // aerosols: the haze, the glow around the sun
    double mie_extinction = 4.440e-6; // scattered and absorbed
    double mie_scale_height = 1200.0;
    double mie_g = 0.8;                                    // aerosols scatter forward
    Rgb ozone_absorption = {0.650e-6, 1.881e-6, 0.085e-6}; // at the layer's peak
    double ozone_centre = 25000.0;     // the ozone's height: 0 at 10 km, the most at 25,
    double ozone_half_width = 15000.0; // 0 again at 40
    double ground_albedo = 0.3;        // the ground's light in the multiple scattering
};

// The tables' sizes and places in the texture.
constexpr int TRANSMITTANCE_WIDTH = 256;
constexpr int TRANSMITTANCE_HEIGHT = 64;
constexpr int SCATTERING_SIZE = 32;
constexpr int SCATTERING_X = 0;
constexpr int SCATTERING_Y = 64;
constexpr int IRRADIANCE_WIDTH = 64;
constexpr int IRRADIANCE_HEIGHT = 16;
constexpr int IRRADIANCE_X = 32;
constexpr int IRRADIANCE_Y = 64;
constexpr int TABLES_WIDTH = 256;
constexpr int TABLES_HEIGHT = 96;

// ----------------------------------------------------------------- the air itself

/// The air's extinction (scattering plus absorption) at a height above the sea.
Rgb extinction(const Atmosphere& air, double height);
/// The share of it that scatters (molecules and aerosols, without phase).
Rgb scattering(const Atmosphere& air, double height);
/// How the molecules scatter light by the cosine nu of the angle between the light's and
/// the ray's directions (per steradian).
double rayleigh_phase(double nu);
/// How the aerosols do (Cornette-Shanks, with the asymmetry g).
double mie_phase(double g, double nu);

/// Distance along a ray from radius r, at mu, to where it leaves the top of the air (r
/// inside it).
double distance_to_top(const Atmosphere& air, double r, double mu);
/// Whether a ray from radius r at mu meets the ground.
bool meets_ground(const Atmosphere& air, double r, double mu);
/// How much of the sun's disc is above the horizon seen from radius r (at least the
/// ground's) with the sun at mu_s: 0 to 1 over the disc's width (Bruneton 2017).
double sun_seen(const Atmosphere& air, double r, double mu_s);

/// What is left of light that crosses the air from radius r, at mu, to the top: the
/// optical depth integrated over this many steps (Simpson's rule; made even). The ground
/// is not looked at.
Rgb transmittance_to_top(const Atmosphere& air, double r, double mu, int steps);

// ----------------------------------------------------------------- the tables' coordinates

/// A place in a table, each from 0 to 1 over its range (the first texel's centre to the
/// last's): x across, y down.
struct TableXy {
    double x = 0.0;
    double y = 0.0;
};
/// The transmittance table's (Bruneton 2017): y from the height (sqrt(r^2 - bottom^2) over
/// its value at the top, which keeps more rows near the ground); x from the distance to the
/// top of the air, between the shortest and the longest that do not meet the ground.
TableXy transmittance_xy(const Atmosphere& air, double r, double mu);
/// The transmittance table's ray: r, then mu.
std::array<double, 2> transmittance_r_mu(const Atmosphere& air, TableXy xy);
/// The multiple scattering's and irradiance's: x from mu_s (-1 to 1), y from the height as
/// in the transmittance table.
TableXy sun_xy(const Atmosphere& air, double r, double mu_s);
/// Their r, then mu_s.
std::array<double, 2> sun_r_mu(const Atmosphere& air, TableXy xy);

// ----------------------------------------------------------------- the tables

/// The tables: what the shaders read, with the same lookups on the CPU (bilinear between
/// texel centres, from the float values; the GPU's are rounded to 16 bits).
class Tables {
public:
    Atmosphere air;
    std::vector<float> rgba; // TABLES_WIDTH x TABLES_HEIGHT pixels, top row first

    /// What is left of light from radius r, at mu, when it leaves the air. The ground is not
    /// looked at.
    Rgb transmittance(double r, double mu) const;
    /// The sun's light at radius r with the sun at mu_s: 0 where the Earth hides it.
    Rgb sun_transmittance(double r, double mu_s) const;
    /// The light scattered more than once (Hillaire's Psi_ms): multiplied by the air's
    /// scattering, it is what a point adds to a ray besides the sun's light it scatters.
    Rgb multiple_scattering(double r, double mu_s) const;
    /// The sky's light on level ground at radius r (illuminance; the sun's own not in it).
    Rgb irradiance(double r, double mu_s) const;
    /// A pixel of the texture.
    Rgb pixel(int x, int y) const;

    /// A table as the shaders read it: its top left pixel and size, and a place in it.
    Rgb lookup(int left, int top, int width, int height, TableXy xy) const;
};

/// The light the air scatters towards a point along a ray, and what is left of the light
/// from behind the stretch: the march the sky's and the haze's shaders make.
struct Scattered {
    Rgb light = {0.0, 0.0, 0.0};
    Rgb transmittance = {1.0, 1.0, 1.0};
};

/// Along the ray from position (from the Earth's centre, in the space where the ellipsoid
/// is a sphere) in the unit direction view, with the sun in the unit direction sun: from
/// where the ray enters the air (the position, or where it reaches the top of the air from
/// space) to where it leaves, meets the ground, or reaches max_distance; in this many
/// steps, which crowd towards the ray's lowest point, where the air is thickest (the start
/// of a ray going up, the ground at the end of one going down, the point nearest the Earth
/// on one through the rim). The ground's own light is not in it.
/// height_scale makes the air taller (1 is the real air): a point's height counts as its
/// height / height_scale, and a metre along the ray as 1 / height_scale of one, so the
/// light through the whole air keeps its colours. The Earth's shadow is the true one.
Scattered march(const Tables& tables, Vec3 position, Vec3 view, Vec3 sun, int steps,
                double max_distance = std::numeric_limits<double>::infinity(),
                double height_scale = 1.0);

/// How finely the tables are computed: the steps along a ray through the air, and the
/// directions (cosines of the zenith angle, by azimuths over half the circle: the light is
/// the same on both sides of the plane through the zenith and the sun) over the whole
/// sphere for the multiple scattering, over the sky for the irradiance. The multiple
/// scattering's zenith angles crowd towards the horizon, half above it and half below. The
/// defaults keep the tables within a few percent of far finer ones (the tests); the
/// azimuths matter least.
struct Steps {
    int transmittance = 80;
    int scattering = 16;
    int scattering_zeniths = 24;
    int scattering_azimuths = 2;
    int irradiance = 12;
    int irradiance_zeniths = 6;
    int irradiance_azimuths = 4;
};

/// Compute the tables.
Tables compute_tables(const Atmosphere& air, const Steps& steps = {});

/// The Earth's tables, computed on the first call (by whichever thread makes it) and kept.
std::shared_ptr<const Tables> earth_tables();

} // namespace mapglobe::globe_atmosphere
