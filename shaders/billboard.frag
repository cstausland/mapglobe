#version 440
// Pipeline billboard, fragment stage: the image as drawn by the Host (exact colours;
// billboards are not lit), or its shape in the tint colour (a highlight halo).

layout(location = 0) in vec2 v_uv;
layout(location = 1) in float v_w;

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
    mat4 model_view;      // the view rotation
    mat4 projection;
    vec4 tint;            // alpha 0: the image; otherwise its shape in this colour (a halo)
    vec4 uv_rect;         // the image in the atlas: u0, v0 (top), u1, v1
    vec4 extra;           // depth pull, the frame's near plane, cut near, cut far
    vec4 earth;           // the Earth's centre in view space; w: on the ground (0/1)
    vec4 eye_high;        // the eye, ECEF, split like the points
    vec4 eye_low;
    vec4 quad;            // width, height, centre from the point (x, y up): device pixels
    vec4 horizon;         // the eye in the ellipsoid's scaled space, and |that|^2 - 1
} draw;

layout(binding = 2) uniform sampler2D atlas;

void main()
{
    // The depth slice's own part of the view (GlobeDepth); v_w is the view depth.
    if (v_w < draw.extra.z || v_w >= draw.extra.w)
        discard;
    vec4 texel = texture(atlas, v_uv);
    vec4 color = draw.tint.a > 0.0 ? vec4(draw.tint.rgb, draw.tint.a * texel.a) : texel;
    if (color.a <= 0.0)
        discard;
    frag_color = color;
}
