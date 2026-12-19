#version 440
#extension GL_GOOGLE_include_directive : require
// Pipeline stars: the bright
// stars, one small disc per star, drawn just after the sky without depth test or writes
// and added to it. The globe and everything else is drawn over them.
//
// A star is a J2000 direction, turned to ECEF for the time by the Draw block's to_ecef
// (precession and the sidereal time), then to view space by the frame's view rotation.
// It lies at infinity (w = 0). Its size and brightness come from its magnitude and the
// brightness setting, its tint from its B-V colour (globe_stars::star_colour).
//
// Where the sky is lit, a star fades by the share of space in the sky's colour in its
// direction: the haze and air terms of sky.frag, (1 - haze) x (1 - sqrt(air above)). So
// stars show from space, and not under the blue sky seen from the ground. In the lit look
// the sky dims at night (sky.frag's sky_day), and the stars come out by as much; with the
// air's tables (atmosphere.glsl), a star's light is what the air leaves of it, and it fades
// as the sky in its direction brightens (STAR_GLARE), from the ground and from space. With
// the sky off (settings.y = 0), they show everywhere.

layout(location = 0) in vec2 corner;            // -1 or +1 across and up
layout(location = 1) in vec3 direction;         // J2000 unit vector
layout(location = 2) in vec4 tint_magnitude;    // tint (r, g, b), visual magnitude

layout(location = 0) out vec2 v_offset;         // the pixel from the star's centre (device pixels)
layout(location = 1) out vec4 v_light;          // the light added: colour, the disc's radius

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

layout(std140, binding = 1) uniform Draw {
    mat4 to_ecef;         // J2000 to ECEF for the time (a rotation)
    mat4 projection;      // the far slice's projection
    vec4 settings;        // brightness, the sky on (0/1), 0, 0
} draw;

#include "atmosphere.glsl"

const vec3 INVERSE_RADII = vec3(1.0 / 6378137.0, 1.0 / 6378137.0, 1.0 / 6356752.314245);
const float MEAN_RADIUS = 6371000.0;
const float MIN_GLOW_PIXELS = 4.0;
const float FAR_SKY_HEIGHT = 4.0e7;       // as sky.frag
// A star of this magnitude (at brightness 1) is drawn at full strength in one pixel's
// disc; fainter ones are dimmer, brighter ones larger.
const float FULL_MAGNITUDE = 3.0;
const float MIN_RADIUS = 0.9;        // device pixels per pixel ratio
const float RADIUS_PER_MAGNITUDE = 0.45;
const float MAX_RADIUS = 4.0;
// With the air's tables: a star is seen by exp(-STAR_GLARE x the sky's luminance there),
// the sky's as sky.frag draws it (linear, 0 to 1), marched in STAR_STEPS.
const float STAR_GLARE = 40.0;
const int STAR_STEPS = 12;

// The share of space in the sky's colour in this direction (ECEF), as sky.frag mixes it.
float darkness(vec3 ecef_direction)
{
    vec3 eye = frame.eye_high.xyz + frame.eye_low.xyz;
    vec3 up = normalize(eye * INVERSE_RADII);
    vec3 dir = normalize(ecef_direction * INVERSE_RADII);
    float height = max(frame.eye_high.w, 0.0);
    float horizon_distance = sqrt(height * (2.0 * MEAN_RADIUS + height));
    float elevation;                   // as sky.frag's above_horizon
    if (height > FAR_SKY_HEIGHT) {
        elevation = atan(length(cross(dir, up)), -dot(dir, up))
                    - atan(MEAN_RADIUS, horizon_distance);
    } else {
        elevation = asin(clamp(dot(dir, up), -1.0, 1.0)) + atan(horizon_distance, MEAN_RADIUS);
    }
    float pixel = 2.0 * frame.camera.y / frame.viewport.y;
    float glow_height = max(frame.atmosphere.x, 1.0);
    float scale_height = max(frame.atmosphere.y, 1.0);
    float band = max(atan(glow_height, max(horizon_distance, 1.0)), MIN_GLOW_PIXELS * pixel);
    float t = clamp(max(elevation, 0.0) / band, 0.0, 1.0);
    float haze = (1.0 - t) * (1.0 - t);
    float air_above = exp(-height / scale_height);
    return (1.0 - haze) * (1.0 - sqrt(air_above));
}

// As sky.frag's: how much of the day's sky there is along this ray (lit look).
float sky_day(vec3 eye, vec3 ray, float horizon_distance)
{
    vec3 nearest = eye + ray * clamp(-dot(eye, ray), 0.0, horizon_distance);
    return smoothstep(-0.21, 0.10, dot(normalize(nearest), frame.sun_direction.xyz));
}

void main()
{
    vec3 ecef = mat3(draw.to_ecef) * direction;
    vec4 clip = draw.projection * vec4(mat3(frame.view) * ecef, 0.0);
    vec3 visible = vec3(1.0);
    if (draw.settings.y > 0.5 && frame.light.x > 0.5 && frame.light.z > 0.5) {
        vec3 eye = frame.eye_high.xyz + frame.eye_low.xyz;
        vec3 transmittance;
        vec3 light = air_march(eye * TO_SPHERE, normalize(ecef * TO_SPHERE),
                               normalize(frame.sun_direction.xyz * TO_SPHERE), STAR_STEPS, 1e30,
                               transmittance);
        float glare = dot(air_tone(light), vec3(0.2126, 0.7152, 0.0722));
        visible = transmittance * exp(-STAR_GLARE * glare);
    } else if (draw.settings.y > 0.5) {
        visible = vec3(darkness(ecef));
        if (frame.light.x > 0.5) {
            vec3 eye = frame.eye_high.xyz + frame.eye_low.xyz;
            float height = max(frame.eye_high.w, 0.0);
            float horizon_distance = sqrt(height * (2.0 * MEAN_RADIUS + height));
            visible = mix(vec3(1.0), visible, sky_day(eye, normalize(ecef), horizon_distance));
        }
    }
    // The magnitude the brightness setting makes it look like.
    float magnitude = tint_magnitude.w - 2.5 * log(max(draw.settings.x, 1e-6)) / log(10.0);
    vec3 seen = clamp(pow(10.0, -0.2 * (magnitude - FULL_MAGNITUDE)), 0.0, 1.0) * visible;
    float strength = max(seen.r, max(seen.g, seen.b));
    if (clip.w <= 0.0 || strength < 1.0 / 512.0) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);   // behind the eye, or too faint: nothing
        v_offset = vec2(0.0);
        v_light = vec4(0.0);
        return;
    }
    float ratio = frame.viewport.z;
    float radius = ratio * clamp(MIN_RADIUS + RADIUS_PER_MAGNITUDE * (FULL_MAGNITUDE - magnitude),
                                 MIN_RADIUS, MAX_RADIUS);
    float half_size = radius + 1.0;             // a pixel more for the soft edge
    v_offset = corner * half_size;
    v_light = vec4(tint_magnitude.rgb * seen, radius);
    vec2 ndc = clip.xy / clip.w + corner * half_size * 2.0 / frame.viewport.xy;
    gl_Position = vec4(ndc, 0.5, 1.0);
}
