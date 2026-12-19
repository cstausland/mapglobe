// The air: the tables globe_atmosphere.hpp
// computes, read as it reads them, the march through the air it makes, the light it gives
// the ground, and the haze in front of what is far away. Included by sky.frag, stars.vert,
// surface.frag and mesh.frag after their Frame block, whose light, atmosphere, eye and
// sun_direction it reads:
// - frame.light.z: the tables are bound at binding 3 (1), or not yet (0);
// - frame.atmosphere.z: the air's height scale (1 is the real air). A point's height counts
//   as its height / scale, and a metre along a ray as 1 / scale of one: the air is that
//   much taller and keeps its colours. globe_atmosphere::march does the same.
//
// Positions and directions are in the space where the ellipsoid is the sphere of radius
// AIR_BOTTOM: ECEF with z times TO_SPHERE. Light is relative to the sun's (1 in each colour
// at the top of the air); AIR_EXPOSURE turns it into colour (air_tone).

layout(binding = 3) uniform sampler2D air_tables;

// globe_atmosphere's Atmosphere and table layout.
const float AIR_BOTTOM = 6378137.0;
const float AIR_TOP = 6478137.0;                   // 100 km up
const float AIR_HORIZON = 1133855.1;               // sqrt(top^2 - bottom^2)
const vec3 TO_SPHERE = vec3(1.0, 1.0, 1.0033640898209764);
const vec3 RAYLEIGH_SCATTERING = vec3(5.802e-6, 13.558e-6, 33.1e-6);
const float RAYLEIGH_SCALE_HEIGHT = 8000.0;
const float MIE_SCATTERING = 3.996e-6;
const float MIE_EXTINCTION = 4.440e-6;
const float MIE_SCALE_HEIGHT = 1200.0;
const float MIE_G = 0.8;
const vec3 OZONE_ABSORPTION = vec3(0.650e-6, 1.881e-6, 0.085e-6);
const float OZONE_CENTRE = 25000.0;
const float OZONE_HALF_WIDTH = 15000.0;
const float SUN_ANGULAR_RADIUS = 0.004675;
const float AIR_PI = 3.14159265358979;
const vec2 TABLES_SIZE = vec2(256.0, 96.0);

// The look. White is the sun's light at sea level with the sun overhead: the light the air
// scatters becomes colour as 1 - exp(-AIR_EXPOSURE x light / that), in linear colour (sky,
// haze, stars; air_tone). The ground is lit as step 1 lit it, in strength: the sky's light
// on level ground and the sun's overhead as shares of the colour by day, each relative to
// its own with the sun overhead (ground_light).
const float AIR_EXPOSURE = 12.0;
const float SKY_LIGHT = 0.35;
const float SUN_LIGHT = 0.7;
const int HAZE_STEPS = 12;     // within 1.5 % of a fine march (globe_atmosphere's tests)

float air_scale()
{
    return max(frame.atmosphere.z, 1e-3);
}

// A table (its top left pixel and size in the texture) at a place in it (0 to 1, from
// the first texel's centre to the last's).
vec3 air_lookup(vec2 origin, vec2 size, vec2 xy)
{
    vec2 uv = (origin + 0.5 + clamp(xy, 0.0, 1.0) * (size - 1.0)) / TABLES_SIZE;
    return textureLod(air_tables, uv, 0.0).rgb;
}

float air_distance_to_top(float r, float mu)
{
    float disc = (AIR_TOP - r) * (AIR_TOP + r) + r * r * mu * mu;
    return max(0.0, -r * mu + sqrt(max(disc, 0.0)));
}

// sqrt(r^2 - bottom^2) over its value at the top: the tables' height coordinate.
float air_height_y(float r)
{
    return sqrt(max(0.0, (r - AIR_BOTTOM) * (r + AIR_BOTTOM))) / AIR_HORIZON;
}

// What is left of light from radius r, at mu, when it leaves the air (the ground not
// looked at).
vec3 air_transmittance(float r, float mu)
{
    r = clamp(r, AIR_BOTTOM, AIR_TOP);
    float rho = air_height_y(r) * AIR_HORIZON;
    float d_min = AIR_TOP - r;
    float d_max = rho + AIR_HORIZON;
    float x = d_max > d_min ? (air_distance_to_top(r, mu) - d_min) / (d_max - d_min) : 0.0;
    return air_lookup(vec2(0.0, 0.0), vec2(256.0, 64.0), vec2(x, rho / AIR_HORIZON));
}

vec3 air_multiple_scattering(float r, float mu_s)
{
    r = clamp(r, AIR_BOTTOM, AIR_TOP);
    return air_lookup(vec2(0.0, 64.0), vec2(32.0, 32.0), vec2(mu_s * 0.5 + 0.5, air_height_y(r)));
}

// The sky's light on level ground (the sun's own not in it).
vec3 air_irradiance(float r, float mu_s)
{
    r = clamp(r, AIR_BOTTOM, AIR_TOP);
    return air_lookup(vec2(32.0, 64.0), vec2(64.0, 16.0), vec2(mu_s * 0.5 + 0.5, air_height_y(r)));
}

// How much of the sun's disc is above the horizon seen from radius r (the true one).
float air_sun_seen(float r, float mu_s)
{
    r = max(r, AIR_BOTTOM);
    float sin_h = AIR_BOTTOM / r;
    float cos_h = -sqrt(max(0.0, (r - AIR_BOTTOM) * (r + AIR_BOTTOM))) / r;
    float edge = sin_h * SUN_ANGULAR_RADIUS;
    return smoothstep(-edge, edge, mu_s - cos_h);
}

vec3 air_tone(vec3 light)
{
    return 1.0 - exp(-AIR_EXPOSURE * light / air_transmittance(AIR_BOTTOM, 1.0));
}

// A step's end along the ray: u from 0 to 1 over the steps, which crowd towards the
// lowest point (at the share `before` of them), as globe_atmosphere::march has them.
float air_along(float u, float t0, float t1, float lowest, float before)
{
    if (u < before) {
        float v = (before - u) / before;
        return lowest - (lowest - t0) * v * v;
    }
    if (before >= 1.0)
        return t1;
    float v = (u - before) / (1.0 - before);
    return lowest + (t1 - lowest) * v * v;
}

// The light the air scatters towards position along the unit vector view, with the sun
// in the unit direction sun, and in transmittance what is left of the light from behind:
// from where the ray enters the air to where it leaves, meets the ground or reaches
// max_distance; in steps that crowd towards the ray's lowest point, where the air is
// thickest. As globe_atmosphere::march. It counts along the ray from that lowest point,
// found from the vector itself: from an eye far out (1e10 m), b * b - r * r and points at
// distances along the ray from the eye would be lost in float32.
vec3 air_march(vec3 position, vec3 view, vec3 sun, int steps, float max_distance,
               out vec3 transmittance)
{
    transmittance = vec3(1.0);
    vec3 light = vec3(0.0);
    float scale = air_scale();
    float r = length(position);
    if (r < AIR_BOTTOM) {
        position *= AIR_BOTTOM / r;    // below the sea: from the sea
        r = AIR_BOTTOM;
    }
    float top_radius = AIR_BOTTOM + (AIR_TOP - AIR_BOTTOM) * scale;
    // s: along the ray from its point nearest the centre (the eye at s = b)
    float b = dot(position, view);
    vec3 nearest = position - view * b;
    float d = length(nearest);
    float top = (top_radius - d) * (top_radius + d);
    if (top < 0.0)
        return light;                  // the ray passes the air by
    float s_exit = sqrt(top);
    if (s_exit <= b)
        return light;                  // the air is behind
    float s0 = max(-s_exit, b);
    float s1 = s_exit;
    float s_reach = max_distance + b;
    float ground = (AIR_BOTTOM - d) * (AIR_BOTTOM + d);
    if (ground >= 0.0) {
        float s_ground = -sqrt(ground);
        if (s_ground > b) {
            s1 = min(s1, s_ground);
            // A point on the ground, within what float32 keeps of its distance
            if (abs(s_reach - s_ground) < 1e-6 * max_distance)
                s_reach = s_ground;
        }
    }
    s1 = min(s1, s_reach);
    if (!(s1 > s0))
        return light;
    float lowest = clamp(0.0, s0, s1);
    float before = (lowest - s0) / (s1 - s0);
    float nu = dot(view, sun);
    float phase_r = 3.0 / (16.0 * AIR_PI) * (1.0 + nu * nu);
    float g2 = MIE_G * MIE_G;
    float phase_m = 3.0 / (8.0 * AIR_PI) * (1.0 - g2) / (2.0 + g2) * (1.0 + nu * nu)
                    / pow(1.0 + g2 - 2.0 * MIE_G * nu, 1.5);
    float n = float(steps);
    float start = s0;
    for (int i = 0; i < steps; ++i) {
        float end = air_along(float(i + 1) / n, s0, s1, lowest, before);
        float dt = (end - start) / scale;
        vec3 p = nearest + view * air_along((float(i) + 0.5) / n, s0, s1, lowest, before);
        start = end;
        float rp = length(p);
        float mu_s = dot(p, sun) / rp;
        float h = max(rp - AIR_BOTTOM, 0.0) / scale;
        float r_air = AIR_BOTTOM + h;
        float rayleigh_density = exp(-h / RAYLEIGH_SCALE_HEIGHT);
        float mie_density = exp(-h / MIE_SCALE_HEIGHT);
        float ozone_density = max(0.0, 1.0 - abs(h - OZONE_CENTRE) / OZONE_HALF_WIDTH);
        vec3 rayleigh = RAYLEIGH_SCATTERING * rayleigh_density;
        float mie = MIE_SCATTERING * mie_density;
        vec3 extinction = rayleigh + MIE_EXTINCTION * mie_density
                          + OZONE_ABSORPTION * ozone_density;
        vec3 sunlight = air_transmittance(r_air, mu_s) * air_sun_seen(rp, mu_s);
        vec3 more = air_multiple_scattering(r_air, mu_s);
        vec3 scattered = (rayleigh * phase_r + mie * phase_m) * sunlight + (rayleigh + mie) * more;
        // Over the step: scattered x (1 - exp(-extinction dt)) / extinction (Hillaire), its
        // series where float32 would lose it.
        vec3 x = extinction * dt;
        vec3 kept = exp(-x);
        vec3 over_step = mix(dt * (1.0 - 0.5 * x), (1.0 - kept) / extinction,
                             step(vec3(1e-3), x));
        light += transmittance * scattered * over_step;
        transmittance *= kept;
    }
    return light;
}

// The step 1 light (the lit look until the tables are there): the share of the colour by
// day, the same in each colour. n: the face's normal, up: the ellipsoid's there (unit
// vectors, ECEF). The sky's light comes from above and fades from sunrise to the end of
// the twilight (the sun 12 degrees down); the sun's falls on the faces turned to it while
// it is up, as much as sunlit (0 to 1) says: none in shadow.
float plain_light(vec3 n, vec3 up, float sunlit)
{
    vec3 sun = frame.sun_direction.xyz;
    float sun_height = dot(up, sun);    // the sine of the sun's elevation
    float sky = SKY_LIGHT * smoothstep(-0.21, 0.10, sun_height) * (0.75 + 0.25 * dot(n, up));
    float direct = SUN_LIGHT * max(dot(n, sun), 0.0) * smoothstep(-0.02, 0.04, sun_height)
                   * sunlit;
    return min(sky + direct, 1.0);
}

// The light on a face at position (ECEF), as a share of its colour by day in each colour:
// with the tables, the sun's light through the air on the faces turned to it, and the sky's
// from above, each relative to its own at sea level with the sun overhead; the night keeps
// its brightness (frame.light.y). sunlit (0 to 1): how much of the sun's light gets past
// what casts shadows (shadows.glsl). In linear colour.
vec3 ground_light(vec3 position, vec3 n, vec3 up, float sunlit)
{
    float night = frame.light.y;
    night = night < 0.04045 ? night / 12.92 : pow((night + 0.055) / 1.055, 2.4);
    if (frame.light.z < 0.5)
        return vec3(mix(night, 1.0, plain_light(n, up, sunlit)));
    vec3 p = position * TO_SPHERE;
    float r = length(p);
    vec3 sun = normalize(frame.sun_direction.xyz * TO_SPHERE);
    float mu_s = dot(p, sun) / r;
    float r_air = AIR_BOTTOM + max(r - AIR_BOTTOM, 0.0) / air_scale();
    vec3 sunlight = air_transmittance(r_air, mu_s) * air_sun_seen(r, mu_s)
                    / air_transmittance(AIR_BOTTOM, 1.0);
    vec3 skylight = air_irradiance(r_air, mu_s) / air_irradiance(AIR_BOTTOM, 1.0);
    vec3 day = SUN_LIGHT * max(dot(n, frame.sun_direction.xyz), 0.0) * sunlight * sunlit
               + SKY_LIGHT * (0.75 + 0.25 * dot(n, up)) * skylight;
    return mix(vec3(night), vec3(1.0), min(day, vec3(1.0)));
}

// The air between the eye and a point in front of a colour there (linear): what the air
// leaves of the colour, and the light it scatters towards the eye on the way (aerial
// perspective). to_point: from the eye to the point, ECEF. With the tables only.
// The ground's colours are lit as a map's: white is a white ground at noon, a light of
// (the sun's and the sky's on level ground) / pi, which the sky's look (air_tone) shows
// some five times brighter. So the light on the way counts as the ground's where the air
// lets the ground through, and as the sky's where it hides it: far ground turns into the
// sky above the horizon, and near ground keeps its colours.
vec3 haze(vec3 to_point, vec3 colour)
{
    if (frame.light.z < 0.5)
        return colour;
    vec3 ray = to_point * TO_SPHERE;
    float reach = length(ray);
    if (!(reach > 0.0))
        return colour;
    vec3 eye = (frame.eye_high.xyz + frame.eye_low.xyz) * TO_SPHERE;
    vec3 sun = normalize(frame.sun_direction.xyz * TO_SPHERE);
    vec3 transmittance;
    vec3 light = air_march(eye, ray / reach, sun, HAZE_STEPS, reach, transmittance);
    vec3 white = air_transmittance(AIR_BOTTOM, 1.0) + air_irradiance(AIR_BOTTOM, 1.0);
    vec3 as_ground = light * AIR_PI / white;
    return colour * transmittance + mix(air_tone(light), as_ground, transmittance);
}
