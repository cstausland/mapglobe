#include <mapglobe/core/globe_atmosphere.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace mapglobe::globe_atmosphere {

namespace {

constexpr double PI = std::numbers::pi;

Rgb operator+(const Rgb& a, const Rgb& b) {
    return {a[0] + b[0], a[1] + b[1], a[2] + b[2]};
}
Rgb operator*(const Rgb& a, const Rgb& b) {
    return {a[0] * b[0], a[1] * b[1], a[2] * b[2]};
}
Rgb operator*(const Rgb& a, double s) {
    return {a[0] * s, a[1] * s, a[2] * s};
}
Rgb& operator+=(Rgb& a, const Rgb& b) {
    a = a + b;
    return a;
}

/// The densities at a height: molecules, aerosols, ozone (each 1 at its most).
struct Densities {
    double rayleigh;
    double mie;
    double ozone;
};

Densities densities(const Atmosphere& air, double height) {
    const double h = std::max(height, 0.0);
    return {std::exp(-h / air.rayleigh_scale_height), std::exp(-h / air.mie_scale_height),
            std::max(0.0, 1.0 - std::abs(h - air.ozone_centre) / air.ozone_half_width)};
}

Rgb extinction_of(const Atmosphere& air, const Densities& d) {
    Rgb e{};
    for (int c = 0; c < 3; ++c) {
        e[c] = air.rayleigh_scattering[c] * d.rayleigh + air.mie_extinction * d.mie +
               air.ozone_absorption[c] * d.ozone;
    }
    return e;
}

double clamp01(double v) {
    return std::clamp(v, 0.0, 1.0);
}

double smoothstep(double edge0, double edge1, double x) {
    const double t = clamp01((x - edge0) / (edge1 - edge0));
    return t * t * (3.0 - 2.0 * t);
}

/// sqrt(top^2 - bottom^2): the distance from the ground's horizon to the top of the air.
double horizon_length(const Atmosphere& air) {
    return std::sqrt(air.top_radius * air.top_radius - air.bottom_radius * air.bottom_radius);
}

double clamp_radius(const Atmosphere& air, double r) {
    return std::clamp(r, air.bottom_radius, air.top_radius);
}

/// The fraction of each step a ray keeps, and what its scattering adds over the step, for
/// light that scatters at the rate in per metre where the extinction is ext:
/// in * (1 - exp(-ext * dt)) / ext (Hillaire's integration over a step).
void step_through(const Rgb& ext, const Rgb& in, double dt, const Rgb& kept, Rgb& light,
                  Rgb& left) {
    for (int c = 0; c < 3; ++c) {
        const double lost = -std::expm1(-ext[c] * dt); // 1 - exp(-ext dt)
        light[c] += kept[c] * in[c] * (ext[c] > 0.0 ? lost / ext[c] : dt);
        left[c] = kept[c] * (1.0 - lost);
    }
}

void put(std::vector<float>& rgba, int x, int y, const Rgb& value) {
    const std::size_t i = (static_cast<std::size_t>(y) * TABLES_WIDTH + x) * 4;
    for (int c = 0; c < 3; ++c) {
        rgba[i + c] = static_cast<float>(value[static_cast<std::size_t>(c)]);
    }
    rgba[i + 3] = 1.0f;
}

/// The point at radius r on the z axis, a direction at cos(zenith) and azimuth from the
/// sun's side, and the sun at mu_s: the frame the tables are computed in.
Vec3 direction(double cos_zenith, double azimuth) {
    const double sin_zenith = std::sqrt(std::max(0.0, 1.0 - cos_zenith * cos_zenith));
    return {sin_zenith * std::cos(azimuth), sin_zenith * std::sin(azimuth), cos_zenith};
}

Vec3 sun_at(double mu_s) {
    return {std::sqrt(std::max(0.0, 1.0 - mu_s * mu_s)), 0.0, mu_s};
}

/// One ray of the multiple scattering's sphere (Hillaire, section 5.5): the sun's light
/// scattered once towards the point, as if the air scattered alike in every direction, with
/// the ground's light where the ray meets it; and the share of light the ray's air would
/// scatter towards the point (f_ms).
void second_order(const Tables& tables, double r, Vec3 view, Vec3 sun, int steps, Rgb& light,
                  Rgb& share) {
    const Atmosphere& air = tables.air;
    const double mu = view.z;
    const bool ground = meets_ground(air, r, mu);
    double length = distance_to_top(air, r, mu);
    if (ground) {
        const double disc = r * r * (mu * mu - 1.0) + air.bottom_radius * air.bottom_radius;
        length = std::max(0.0, -r * mu - std::sqrt(std::max(disc, 0.0)));
    }
    const Vec3 position = {0.0, 0.0, r};
    const double dt = length / steps;
    const double isotropic = 1.0 / (4.0 * PI);
    Rgb kept = {1.0, 1.0, 1.0};
    light = {0.0, 0.0, 0.0};
    share = {0.0, 0.0, 0.0};
    for (int i = 0; i < steps; ++i) {
        const Vec3 p = position + view * ((i + 0.5) * dt);
        const double rp = norm(p);
        const Densities d = densities(air, rp - air.bottom_radius);
        const Rgb sunlight = tables.sun_transmittance(rp, dot(p, sun) / rp);
        for (int c = 0; c < 3; ++c) {
            const double scat = air.rayleigh_scattering[c] * d.rayleigh + air.mie_scattering * d.mie;
            const double ext = air.rayleigh_scattering[c] * d.rayleigh + air.mie_extinction * d.mie +
                               air.ozone_absorption[c] * d.ozone;
            const double lost = -std::expm1(-ext * dt); // 1 - exp(-ext dt): see step_through
            const double over_step = kept[c] * lost / ext;
            share[c] += scat * over_step; // the share: scattering alone
            light[c] += scat * sunlight[c] * isotropic * over_step;
            kept[c] *= 1.0 - lost;
        }
    }
    if (ground) {
        const Vec3 p = position + view * length;
        const double mu_s = dot(p, sun) / norm(p);
        light += kept * tables.sun_transmittance(air.bottom_radius, mu_s) *
                 (std::max(mu_s, 0.0) * air.ground_albedo / PI);
    }
}

} // namespace

// ----------------------------------------------------------------- the air itself

Rgb extinction(const Atmosphere& air, double height) {
    return extinction_of(air, densities(air, height));
}

Rgb scattering(const Atmosphere& air, double height) {
    const Densities d = densities(air, height);
    Rgb s{};
    for (int c = 0; c < 3; ++c) {
        s[c] = air.rayleigh_scattering[c] * d.rayleigh + air.mie_scattering * d.mie;
    }
    return s;
}

double rayleigh_phase(double nu) {
    return 3.0 / (16.0 * PI) * (1.0 + nu * nu);
}

double mie_phase(double g, double nu) {
    const double k = 3.0 / (8.0 * PI) * (1.0 - g * g) / (2.0 + g * g);
    return k * (1.0 + nu * nu) / std::pow(1.0 + g * g - 2.0 * g * nu, 1.5);
}

double distance_to_top(const Atmosphere& air, double r, double mu) {
    const double disc = r * r * (mu * mu - 1.0) + air.top_radius * air.top_radius;
    return std::max(0.0, -r * mu + std::sqrt(std::max(disc, 0.0)));
}

bool meets_ground(const Atmosphere& air, double r, double mu) {
    return mu < 0.0 && r * r * (mu * mu - 1.0) + air.bottom_radius * air.bottom_radius >= 0.0;
}

double sun_seen(const Atmosphere& air, double r, double mu_s) {
    r = std::max(r, air.bottom_radius);
    const double sin_h = air.bottom_radius / r;
    const double cos_h = -std::sqrt(std::max(0.0, 1.0 - sin_h * sin_h));
    const double edge = sin_h * SUN_ANGULAR_RADIUS;
    return smoothstep(-edge, edge, mu_s - cos_h);
}

Rgb transmittance_to_top(const Atmosphere& air, double r, double mu, int steps) {
    r = clamp_radius(air, r);
    steps += steps % 2;
    const double length = distance_to_top(air, r, mu);
    const double dt = length / steps;
    Rgb depth = {0.0, 0.0, 0.0};
    for (int i = 0; i <= steps; ++i) {
        const double t = i * dt;
        const double ri = std::sqrt(t * t + 2.0 * r * mu * t + r * r);
        const double weight = (i == 0 || i == steps) ? 1.0 : (i % 2 == 1 ? 4.0 : 2.0);
        depth += extinction(air, ri - air.bottom_radius) * weight;
    }
    const double scale = dt / 3.0;
    return {std::exp(-depth[0] * scale), std::exp(-depth[1] * scale),
            std::exp(-depth[2] * scale)};
}

// ----------------------------------------------------------------- the tables' coordinates

TableXy transmittance_xy(const Atmosphere& air, double r, double mu) {
    r = clamp_radius(air, r);
    const double h = horizon_length(air);
    const double rho = std::sqrt(std::max(0.0, r * r - air.bottom_radius * air.bottom_radius));
    const double d = distance_to_top(air, r, mu);
    const double d_min = air.top_radius - r;
    const double d_max = rho + h;
    return {d_max > d_min ? clamp01((d - d_min) / (d_max - d_min)) : 0.0, clamp01(rho / h)};
}

std::array<double, 2> transmittance_r_mu(const Atmosphere& air, TableXy xy) {
    const double h = horizon_length(air);
    const double rho = h * xy.y;
    const double r = std::sqrt(rho * rho + air.bottom_radius * air.bottom_radius);
    const double d_min = air.top_radius - r;
    const double d_max = rho + h;
    const double d = d_min + xy.x * (d_max - d_min);
    const double mu = d == 0.0 ? 1.0 : (h * h - rho * rho - d * d) / (2.0 * r * d);
    return {r, std::clamp(mu, -1.0, 1.0)};
}

TableXy sun_xy(const Atmosphere& air, double r, double mu_s) {
    r = clamp_radius(air, r);
    const double rho = std::sqrt(std::max(0.0, r * r - air.bottom_radius * air.bottom_radius));
    return {clamp01(mu_s * 0.5 + 0.5), clamp01(rho / horizon_length(air))};
}

std::array<double, 2> sun_r_mu(const Atmosphere& air, TableXy xy) {
    const double rho = horizon_length(air) * xy.y;
    return {std::sqrt(rho * rho + air.bottom_radius * air.bottom_radius), xy.x * 2.0 - 1.0};
}

// ----------------------------------------------------------------- the tables

Rgb Tables::pixel(int x, int y) const {
    const std::size_t i = (static_cast<std::size_t>(y) * TABLES_WIDTH + x) * 4;
    return {rgba[i], rgba[i + 1], rgba[i + 2]};
}

Rgb Tables::lookup(int left, int top, int width, int height, TableXy xy) const {
    const double fx = clamp01(xy.x) * (width - 1);
    const double fy = clamp01(xy.y) * (height - 1);
    const int i = std::min(static_cast<int>(fx), width - 2);
    const int j = std::min(static_cast<int>(fy), height - 2);
    const double tx = fx - i;
    const double ty = fy - j;
    const Rgb a = pixel(left + i, top + j);
    const Rgb b = pixel(left + i + 1, top + j);
    const Rgb c = pixel(left + i, top + j + 1);
    const Rgb d = pixel(left + i + 1, top + j + 1);
    return (a * (1.0 - tx) + b * tx) * (1.0 - ty) + (c * (1.0 - tx) + d * tx) * ty;
}

Rgb Tables::transmittance(double r, double mu) const {
    return lookup(0, 0, TRANSMITTANCE_WIDTH, TRANSMITTANCE_HEIGHT, transmittance_xy(air, r, mu));
}

Rgb Tables::sun_transmittance(double r, double mu_s) const {
    r = clamp_radius(air, r);
    const double seen = sun_seen(air, r, mu_s);
    if (seen <= 0.0) {
        return {0.0, 0.0, 0.0};
    }
    return transmittance(r, mu_s) * seen;
}

Rgb Tables::multiple_scattering(double r, double mu_s) const {
    return lookup(SCATTERING_X, SCATTERING_Y, SCATTERING_SIZE, SCATTERING_SIZE,
                  sun_xy(air, r, mu_s));
}

Rgb Tables::irradiance(double r, double mu_s) const {
    return lookup(IRRADIANCE_X, IRRADIANCE_Y, IRRADIANCE_WIDTH, IRRADIANCE_HEIGHT,
                  sun_xy(air, r, mu_s));
}

Scattered march(const Tables& tables, Vec3 position, Vec3 view, Vec3 sun, int steps,
                double max_distance, double height_scale) {
    const Atmosphere& air = tables.air;
    Scattered out;
    double r = norm(position);
    if (r < air.bottom_radius) {
        position = position * (air.bottom_radius / r); // below the sea: read at the sea
        r = air.bottom_radius;
    }
    const double scale = std::max(height_scale, 1e-3);
    const double top_radius = air.bottom_radius + (air.top_radius - air.bottom_radius) * scale;
    const double b = dot(position, view);
    const double top = b * b - (r * r - top_radius * top_radius);
    if (top < 0.0) {
        return out; // the ray passes the air by
    }
    const double t_exit = -b + std::sqrt(top);
    if (t_exit <= 0.0) {
        return out; // the air is behind
    }
    const double t0 = std::max(-b - std::sqrt(top), 0.0);
    double t1 = t_exit;
    const double ground = b * b - (r * r - air.bottom_radius * air.bottom_radius);
    if (ground >= 0.0) {
        const double t_ground = -b - std::sqrt(ground);
        if (t_ground > 0.0) {
            t1 = std::min(t1, t_ground);
        }
    }
    t1 = std::min(t1, max_distance);
    if (!(t1 > t0)) {
        return out;
    }
    // The steps crowd towards the ray's lowest point, where the air is thickest: the start
    // of a ray going up, the end of one going down to the ground, the point nearest the
    // Earth on one through the rim. On each side of it the k-th step of n ends at (k / n)^2
    // of the way from it. The point moves smoothly as the ray turns and as the eye leaves
    // the air, and so do the steps.
    const double lowest = std::clamp(-b, t0, t1);
    const double before = (lowest - t0) / (t1 - t0); // the share of the steps before it
    auto along = [&](double u) {                     // 0 to 1: the distance along the ray
        if (u < before) {
            const double v = (before - u) / before;
            return lowest - (lowest - t0) * v * v;
        }
        if (before >= 1.0) {
            return t1;
        }
        const double v = (u - before) / (1.0 - before);
        return lowest + (t1 - lowest) * v * v;
    };
    const double nu = dot(view, sun);
    const double phase_r = rayleigh_phase(nu);
    const double phase_m = mie_phase(air.mie_g, nu);
    for (int i = 0; i < steps; ++i) {
        const double start = along(static_cast<double>(i) / steps);
        const double end = along(static_cast<double>(i + 1) / steps);
        const double dt = (end - start) / scale;
        const Vec3 p = position + view * along((i + 0.5) / steps);
        const double rp = norm(p);
        const double mu_s = dot(p, sun) / rp;
        const double height = std::max(rp - air.bottom_radius, 0.0) / scale;
        const double r_air = air.bottom_radius + height;
        const Densities d = densities(air, height);
        const Rgb ext = extinction_of(air, d);
        Rgb in{};
        const Rgb sunlight = tables.transmittance(r_air, mu_s) * sun_seen(air, rp, mu_s);
        const Rgb more = tables.multiple_scattering(r_air, mu_s);
        for (int c = 0; c < 3; ++c) {
            const double rayleigh = air.rayleigh_scattering[c] * d.rayleigh;
            const double mie = air.mie_scattering * d.mie;
            in[c] = (rayleigh * phase_r + mie * phase_m) * sunlight[c] + (rayleigh + mie) * more[c];
        }
        Rgb left{};
        step_through(ext, in, dt, out.transmittance, out.light, left);
        out.transmittance = left;
    }
    return out;
}

Tables compute_tables(const Atmosphere& air, const Steps& steps) {
    Tables tables;
    tables.air = air;
    tables.rgba.assign(static_cast<std::size_t>(TABLES_WIDTH) * TABLES_HEIGHT * 4, 0.0f);

    // Transmittance: each texel's ray, integrated to the top of the air
    for (int j = 0; j < TRANSMITTANCE_HEIGHT; ++j) {
        for (int i = 0; i < TRANSMITTANCE_WIDTH; ++i) {
            const TableXy xy = {static_cast<double>(i) / (TRANSMITTANCE_WIDTH - 1),
                                static_cast<double>(j) / (TRANSMITTANCE_HEIGHT - 1)};
            const auto [r, mu] = transmittance_r_mu(air, xy);
            put(tables.rgba, i, j, transmittance_to_top(air, r, mu, steps.transmittance));
        }
    }

    // Multiple scattering (Hillaire, section 5.5): the second order's light and the share
    // f_ms averaged over the sphere; every order after it scatters f_ms of the one before,
    // so all of them together are the second order's light / (1 - f_ms).
    // The directions crowd towards the horizon (which dips below level as the point rises),
    // on both sides of it: the rays that graze it cross the most air, in a narrow band.
    const int above = std::max(steps.scattering_zeniths / 2, 1);
    const int below = std::max(steps.scattering_zeniths - above, 1);
    for (int j = 0; j < SCATTERING_SIZE; ++j) {
        for (int i = 0; i < SCATTERING_SIZE; ++i) {
            const TableXy xy = {static_cast<double>(i) / (SCATTERING_SIZE - 1),
                                static_cast<double>(j) / (SCATTERING_SIZE - 1)};
            const auto [r, mu_s] = sun_r_mu(air, xy);
            const Vec3 sun = sun_at(mu_s);
            const double ratio = air.bottom_radius / r;
            const double horizon = -std::sqrt(std::max(0.0, 1.0 - ratio * ratio));
            Rgb light = {0.0, 0.0, 0.0};
            Rgb share = {0.0, 0.0, 0.0};
            for (int a = 0; a < above + below; ++a) {
                // cos(zenith) = the horizon's +- its distance to the zenith or nadir x s^2,
                // s evenly spaced: the weight is that distance x 2 s ds, over the sphere's 2
                const bool up = a < above;
                const double s = ((up ? a : a - above) + 0.5) / (up ? above : below);
                const double span = up ? 1.0 - horizon : 1.0 + horizon;
                const double cos_zenith = horizon + (up ? 1.0 : -1.0) * span * s * s;
                const double weight =
                    span * 2.0 * s / (up ? above : below) * 0.5 / steps.scattering_azimuths;
                for (int b = 0; b < steps.scattering_azimuths; ++b) {
                    const double azimuth = PI * (b + 0.5) / steps.scattering_azimuths;
                    Rgb l{};
                    Rgb f{};
                    second_order(tables, r, direction(cos_zenith, azimuth), sun, steps.scattering,
                                 l, f);
                    light += l * weight;
                    share += f * weight;
                }
            }
            Rgb psi{};
            for (int c = 0; c < 3; ++c) {
                psi[c] = light[c] / (1.0 - share[c]);
            }
            put(tables.rgba, SCATTERING_X + i, SCATTERING_Y + j, psi);
        }
    }

    // Irradiance: the sky's light over the upper half of the sphere, on level ground
    const double solid_angle = 2.0 * PI / (steps.irradiance_zeniths * steps.irradiance_azimuths);
    for (int j = 0; j < IRRADIANCE_HEIGHT; ++j) {
        for (int i = 0; i < IRRADIANCE_WIDTH; ++i) {
            const TableXy xy = {static_cast<double>(i) / (IRRADIANCE_WIDTH - 1),
                                static_cast<double>(j) / (IRRADIANCE_HEIGHT - 1)};
            const auto [r, mu_s] = sun_r_mu(air, xy);
            const Vec3 position = {0.0, 0.0, r};
            const Vec3 sun = sun_at(mu_s);
            Rgb sum = {0.0, 0.0, 0.0};
            for (int a = 0; a < steps.irradiance_zeniths; ++a) {
                const double cos_zenith = (a + 0.5) / steps.irradiance_zeniths;
                for (int b = 0; b < steps.irradiance_azimuths; ++b) {
                    const double azimuth = PI * (b + 0.5) / steps.irradiance_azimuths;
                    const Scattered s = march(tables, position, direction(cos_zenith, azimuth),
                                              sun, steps.irradiance);
                    sum += s.light * (cos_zenith * solid_angle);
                }
            }
            put(tables.rgba, IRRADIANCE_X + i, IRRADIANCE_Y + j, sum);
        }
    }
    return tables;
}

std::shared_ptr<const Tables> earth_tables() {
    static const std::shared_ptr<const Tables> tables =
        std::make_shared<const Tables>(compute_tables(Atmosphere{}));
    return tables;
}

} // namespace mapglobe::globe_atmosphere
