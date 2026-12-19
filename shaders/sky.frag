#version 440
#extension GL_GOOGLE_include_directive : require
// Pipeline sky, fragment stage. The pixel's elevation above the visible horizon decides
// its colour:
// - near the horizon, the horizon colour (haze), fading out (quadratically) over the
//   angle the air takes up above the horizon: atan(glow height / distance to the
//   horizon). From the ground that is most of the sky; from space it is a thin glow
//   around the limb, at least a few pixels wide;
// - above that, the zenith colour, darkening towards space as the air above the camera
//   thins (the scale height).
// Both heights come from the frame block (atmosphere.x and .y): about 50 km and 8 km,
// times the scale the application sets to exaggerate the air.
// The horizon is found in the ellipsoid's scaled space, where the Earth is a unit sphere,
// so it lines up with the real limb.
// In the lit look the sky is the air's (atmosphere.glsl): the light it scatters along the
// pixel's ray, from the ground and from space, over the space colour, with the sun's disc
// where the ray leaves the air; until the tables are there, the gradient dims towards space
// where the sun is down (sky_day). The air's height scale is the frame's atmosphere.z.

layout(location = 0) in vec2 v_clip;

layout(location = 0) out vec4 frag_color;

layout(std140, binding = 0) uniform Frame {
    vec4 viewport;        // width, height (device pixels), pixel ratio, seconds since the start
    vec4 sun_direction;   // ECEF unit vector
    vec4 light;           // lit (0/1), night brightness, the air's tables bound (0/1)
    vec4 debug;           // tile edges (0/1)
    mat4 view;            // the view rotation: ECEF to view space, the eye at the origin
    vec4 eye_high;        // the eye, ECEF, float32 high part; w: its height above the ellipsoid
    vec4 eye_low;         // the eye's low part
    vec4 camera;          // tan(half fov) x aspect, tan(half fov), clip-space y sign (+1 or -1)
    vec4 sky_zenith;      // the sky gradient's colours (the flat look; the lit look's sky is the air)
    vec4 sky_horizon;
    vec4 space;
    vec4 atmosphere;      // the sky's glow height and scale height (m), the air's height scale, 0
    vec4 reserved1;
} frame;

#include "atmosphere.glsl"

const vec3 INVERSE_RADII = vec3(1.0 / 6378137.0, 1.0 / 6378137.0, 1.0 / 6356752.314245);
const float MEAN_RADIUS = 6371000.0;
const float MIN_GLOW_PIXELS = 4.0;
// From this height up the sky finds the horizon with atan2 (above_horizon)
const float FAR_SKY_HEIGHT = 4.0e7;
const int SKY_STEPS = 32;
// The sun's disc: its light (through the air) times this becomes its colour as the sky's
// does; it saturates to white by day and is orange near the horizon. At least this many
// device pixels wide.
const float SUN_DISC = 40.0;
const float MIN_SUN_PIXELS = 1.5;

vec3 to_linear(vec3 c)
{
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
}

vec3 to_srgb(vec3 c)
{
    return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), c));
}

// The ray's angle above the visible horizon (radians), in the ellipsoid's scaled space
// (unit vectors). Far out the horizon is near straight down, where asin loses it in float32:
// there, the ray's angle from straight down less the horizon's, with atan2. Nearer, asin's
// form, as the flat look has always been drawn (the two agree there).
float above_horizon(vec3 direction, vec3 up, float height, float horizon_distance)
{
    if (height > FAR_SKY_HEIGHT) {
        float from_nadir = atan(length(cross(direction, up)), -dot(direction, up));
        return from_nadir - atan(MEAN_RADIUS, horizon_distance);
    }
    float dip = atan(horizon_distance, MEAN_RADIUS);      // the horizon, below level
    return asin(clamp(dot(direction, up), -1.0, 1.0)) + dip;
}

// The lit look: how much of the day's sky there is along this ray
// (ECEF, a unit vector), by the sun's height where the ray passes nearest the ground (the
// eye's own place for a ray going up, at most the horizon's distance away for one going
// down), from sunrise to the end of the twilight.
float sky_day(vec3 eye, vec3 ray, float horizon_distance)
{
    vec3 nearest = eye + ray * clamp(-dot(eye, ray), 0.0, horizon_distance);
    return smoothstep(-0.21, 0.10, dot(normalize(nearest), frame.sun_direction.xyz));
}

// The lit look with the air's tables: the sky along the ray from the eye (ECEF), in
// linear colour.
vec3 sky_through_air(vec3 eye, vec3 ray, float pixel)
{
    vec3 view = normalize(ray * TO_SPHERE);
    vec3 sun = normalize(frame.sun_direction.xyz * TO_SPHERE);
    vec3 transmittance;
    vec3 light = air_march(eye * TO_SPHERE, view, sun, SKY_STEPS, 1e30, transmittance);
    vec3 color = to_linear(frame.space.rgb) * transmittance + air_tone(light);
    // The sun's disc, where the ray leaves the air (the globe is drawn over the rest).
    vec3 p = eye * TO_SPHERE;
    float b = dot(p, view);
    bool ground = b < 0.0 && length(p - view * b) <= AIR_BOTTOM;   // (b * b - r * r: lost)
    if (!ground) {
        vec3 direction = normalize(ray);
        float angle = atan(length(cross(direction, frame.sun_direction.xyz)),
                           dot(direction, frame.sun_direction.xyz));
        float radius = max(SUN_ANGULAR_RADIUS, MIN_SUN_PIXELS * pixel);
        float disc = clamp((radius - angle) / pixel + 0.5, 0.0, 1.0);
        color += disc * (1.0 - exp(-SUN_DISC * transmittance / air_transmittance(AIR_BOTTOM, 1.0)));
    }
    return min(color, vec3(1.0));
}

void main()
{
    // The pixel's ray: in view space, then in ECEF (the view rotation's transpose).
    vec3 ray_view = vec3(v_clip.x * frame.camera.x, v_clip.y * frame.camera.z * frame.camera.y,
                         -1.0);
    vec3 ray = transpose(mat3(frame.view)) * ray_view;
    vec3 eye = frame.eye_high.xyz + frame.eye_low.xyz;
    vec3 up = normalize(eye * INVERSE_RADII);
    vec3 direction = normalize(ray * INVERSE_RADII);
    float height = max(frame.eye_high.w, 0.0);
    float horizon_distance = sqrt(height * (2.0 * MEAN_RADIUS + height));
    float elevation = above_horizon(direction, up, height, horizon_distance);
    // At least a few pixels wide, so the limb is soft even seen from far away.
    float pixel = 2.0 * frame.camera.y / frame.viewport.y;    // radians per device pixel
    if (frame.light.x > 0.5 && frame.light.z > 0.5) {
        frag_color = vec4(to_srgb(sky_through_air(eye, ray, pixel)), 1.0);
        return;
    }
    float glow_height = max(frame.atmosphere.x, 1.0);
    float scale_height = max(frame.atmosphere.y, 1.0);
    float band = max(atan(glow_height, max(horizon_distance, 1.0)), MIN_GLOW_PIXELS * pixel);
    float t = clamp(max(elevation, 0.0) / band, 0.0, 1.0);
    float haze = (1.0 - t) * (1.0 - t);
    float air_above = exp(-height / scale_height);
    vec3 high_sky = mix(frame.space.rgb, frame.sky_zenith.rgb, sqrt(air_above));
    vec3 sky = mix(high_sky, frame.sky_horizon.rgb, haze);
    if (frame.light.x > 0.5) {
        // Dimmed towards space at night (stars.vert follows it)
        float day = sky_day(eye, normalize(ray), horizon_distance);
        sky = to_srgb(mix(to_linear(frame.space.rgb), to_linear(sky), day));
    }
    frag_color = vec4(sky, 1.0);
}
