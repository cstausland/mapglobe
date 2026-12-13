#version 440
#extension GL_GOOGLE_include_directive : require
// Pipeline lit_mesh, fragment stage: a glTF material (globe_models).
// The base colour (linear) times COLOR_0, its texture (sRGB) and the copy's tint; alpha
// opaque, masked (below the cutoff not drawn) or blended. A face's back is drawn only for
// a double-sided material, its normal turned round. Lit as the meshes in the lit look
// (mesh.frag: the sky's light and the sun's unless something shades it, through the air,
// hazed), plus the emissive colour; in the flat look shaded by a light from over the
// viewer's left shoulder, so that its shape shows; unlit materials keep their colours.

layout(location = 0) in vec4 v_color;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in vec2 v_texcoord;
layout(location = 3) in float v_w;
layout(location = 4) in vec3 v_up;
layout(location = 5) in vec3 v_view;
layout(location = 6) flat in vec4 v_tint;
layout(location = 7) flat in float v_mirrored;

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
    vec4 base_colour;     // the material's, linear
    vec4 material;        // alpha mode (0 opaque, 1 mask, 2 blend), alpha cutoff,
                          // double-sided (0/1), unlit (0/1)
    vec4 extra;           // depth pull (0), the frame's near plane, cut near, cut far
    vec4 earth;           // the Earth's centre in view space
    vec4 eye_high;        // the eye, ECEF, split like the points
    vec4 eye_low;
    vec4 emissive;        // linear; w: textured (0/1)
    vec4 texturing;       // the wrapping in s and t (0 repeat, 1 clamp, 2 mirrored)
} draw;

layout(binding = 2) uniform sampler2D base_texture; // sampled with repeat and mipmaps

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

// The sampler repeats; clamping and mirroring are done here (texels: the texture's size)
float wrapped(float c, float mode, float texels)
{
    if (mode < 0.5)
        return c;
    if (mode < 1.5)
        return clamp(c, 0.5 / texels, 1.0 - 0.5 / texels);
    float m = mod(c, 2.0);
    return m > 1.0 ? 2.0 - m : m;
}

void main()
{
    // The depth slice's own part of the view (GlobeDepth).
    if (v_w < draw.extra.z || v_w >= draw.extra.w)
        discard;
    // The front is the side the triangle turns anticlockwise to (glTF), unless the copy's
    // map mirrors it
    bool front = gl_FrontFacing != (v_mirrored > 0.5);
    if (!front && draw.material.z < 0.5)
        discard;
    vec4 color = draw.base_colour * v_color;
    if (draw.emissive.w > 0.5) {
        vec2 size = vec2(textureSize(base_texture, 0));
        vec2 uv = vec2(wrapped(v_texcoord.x, draw.texturing.x, size.x),
                       wrapped(v_texcoord.y, draw.texturing.y, size.y));
        // The gradients of the coordinates as given, so that the mipmap does not jump
        // where they are wrapped
        vec4 t = textureGrad(base_texture, uv, dFdx(v_texcoord), dFdy(v_texcoord));
        color *= vec4(to_linear(t.rgb), t.a);
    }
    float alpha = color.a;
    if (draw.material.x < 0.5) {
        alpha = 1.0;
    } else if (draw.material.x < 1.5) {
        if (alpha < draw.material.y)
            discard;
        alpha = 1.0;
    }
    vec3 rgb = color.rgb * v_tint.rgb;
    alpha *= v_tint.a;
    if (draw.material.w < 0.5) {
        vec3 n = normalize(v_normal);
        if (!front)
            n = -n;
        if (frame.light.x > 0.5) {
            vec3 eye = frame.eye_high.xyz + frame.eye_low.xyz;
            float sunlit = sun_shadow(v_view, n, v_w);
            rgb = rgb * ground_light(eye + v_view, n, normalize(v_up), sunlit) + draw.emissive.rgb;
            rgb = haze(v_view, rgb);
        } else {
            vec3 l = transpose(mat3(frame.view)) * normalize(vec3(-0.4, 0.6, 0.7));
            rgb = rgb * (0.55 + 0.45 * max(dot(n, l), 0.0)) + draw.emissive.rgb;
        }
    }
    frag_color = vec4(to_srgb(clamp(rgb, vec3(0.0), vec3(1.0))), alpha);
}
