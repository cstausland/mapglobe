#version 440
// Pipeline polyline, fragment stage: exact colours (lines are not lit), a soft one-pixel
// edge, and dashes in pixels.

layout(location = 0) in float v_across;   // times w (see line.vert)
layout(location = 1) in float v_along;    // times w
layout(location = 2) in float v_w;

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

layout(std140, binding = 1) uniform Draw {
    mat4 model_view;
    mat4 projection;
    vec4 color;
    vec4 style;
    vec4 extra;
    vec4 earth;
    vec4 eye_high;
    vec4 eye_low;
    vec4 pattern;         // a second dash and gap after the first (dash-dot), 0 = none
    vec4 range;           // the measures drawn (line.vert)
} draw;

void main()
{
    // The depth slice's own part of the view (GlobeDepth); v_w is the view depth.
    if (v_w < draw.extra.z || v_w >= draw.extra.w)
        discard;
    float across = v_across / v_w;            // linear on the screen
    float along = v_along / v_w;
    // Full cover inside half the width, fading out over one pixel.
    float cover = clamp(0.5 * draw.style.x + 0.5 - abs(across), 0.0, 1.0);
    float dash = draw.style.y;
    if (dash > 0.0) {
        float gap = draw.style.z;
        float dash2 = draw.pattern.x;
        float period = dash + gap + dash2 + draw.pattern.y;
        float p = mod(along, period);
        float on = clamp(dash + 0.5 - p, 0.0, 1.0) * clamp(p + 0.5, 0.0, 1.0);
        if (dash2 > 0.0) {
            float q = p - dash - gap;
            on = max(on, clamp(dash2 + 0.5 - q, 0.0, 1.0) * clamp(q + 0.5, 0.0, 1.0));
        }
        cover *= on;
    }
    if (cover <= 0.0)
        discard;
    frag_color = vec4(draw.color.rgb, draw.color.a * cover);
}
