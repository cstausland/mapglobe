#version 440
#extension GL_GOOGLE_include_directive : require
// Pipeline color_mesh, fragment stage: exact colours (the flat look), or lit in the lit
// look when the draw asks for it, in linear colour as the surface:
// day or night from the sun's height where the mesh is, the sky's light from above, and
// the sun's on the side in view when that side faces the sun (a wall seen from its
// shaded side is in shade) unless something casts a shadow on it (shadows.glsl), through
// the air (atmosphere.glsl's ground_light), and hazed by the air in front of it (haze).
// Ground fills are seen from above, so they are lit as the ground under them.

layout(location = 0) in vec4 v_color;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in float v_w;
layout(location = 3) in vec3 v_up;
layout(location = 4) in vec3 v_view;
layout(location = 5) in vec2 v_cut;             // below 0: outside the measure range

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
    vec4 tint;            // multiplies the vertex colours
    vec4 options;         // x: lit in the lit look (0/1); y: the side drawn (0 both,
                          // 1 the far one, 2 the near one; a volume seen through)
    vec4 extra;           // depth pull, the frame's near plane, cut near, cut far
    vec4 earth;           // the Earth's centre in view space; w: on the ground (0/1)
    vec4 eye_high;        // the eye, ECEF, split like the points
    vec4 eye_low;
    vec4 turn;            // a moved part's turn (mesh.vert)
    vec4 cut;             // the measures drawn (mesh.vert)
} draw;

#include "atmosphere.glsl"
#include "shadows.glsl"

vec3 to_linear(vec3 c)
{
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
}

vec3 to_srgb(vec3 c)
{
    return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), c));
}

void main()
{
    // A measured part's cut (mesh.vert's v_cut): soft over a pixel, as a triangle's edge is
    // with multisampling (a discard is not). Its derivatives are taken before any fragment
    // is left out. 1 for every other part.
    float inside = min(v_cut.x, v_cut.y);
    float cut_cover = clamp(0.5 + inside / max(fwidth(inside), 1e-30), 0.0, 1.0);
    // The depth slice's own part of the view (GlobeDepth).
    if (v_w < draw.extra.z || v_w >= draw.extra.w)
        discard;
    // Outside the measure range
    if (cut_cover <= 0.0)
        discard;
    // A closed volume seen through is drawn twice, its far side first: one side each time,
    // told apart by its outward normal.
    if (draw.options.y > 0.5 && (dot(v_normal, v_view) > 0.0) != (draw.options.y < 1.5))
        discard;
    vec4 color = v_color;
    if (frame.light.x > 0.5 && draw.options.x > 0.5) {
        vec3 n = normalize(v_normal);
        if (dot(n, v_view) > 0.0)
            n = -n;                     // the side in view
        vec3 eye = frame.eye_high.xyz + frame.eye_low.xyz;
        float sunlit = sun_shadow(v_view, n, v_w);
        vec3 lit = to_linear(color.rgb) * ground_light(eye + v_view, n, normalize(v_up), sunlit);
        color.rgb = to_srgb(min(haze(v_view, lit), vec3(1.0)));
    }
    frag_color = vec4(color.rgb, color.a * cut_cover);
}
