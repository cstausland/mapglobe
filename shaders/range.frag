#version 440
// Pipeline range: each pixel's distance from the eye, from the depth target the camera's
// depth pass drew a slice into (at 7, read with texelFetch at this pixel). The view depth t
// of a depth d is k1 / (d - k2), the slice's constants (the Draw block); along the pixel's
// ray the distance is t times the ray's length per unit of view depth. Written as the
// float32's bits, red the lowest byte, into an RGBA8 target; where the slice drew nothing
// (a depth of 1) the pixel is left as it is.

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

layout(std140, binding = 1) uniform Draw {
    vec4 depth;       // k1, k2: the view depth at a depth d is k1 / (d - k2)
} draw;

layout(binding = 7) uniform sampler2D scene_depth;

void main()
{
    ivec2 size = textureSize(scene_depth, 0);
    ivec2 pixel = clamp(ivec2(gl_FragCoord.xy), ivec2(0), size - 1);
    float d = texelFetch(scene_depth, pixel, 0).r;
    if (d >= 1.0)
        discard;
    float t = draw.depth.x / (d - draw.depth.y);
    vec3 ray_view = vec3(v_clip.x * frame.camera.x, v_clip.y * frame.camera.z * frame.camera.y,
                         -1.0);
    uint bits = floatBitsToUint(t * length(ray_view));
    frag_color = vec4(float(bits & 0xffu), float((bits >> 8) & 0xffu),
                      float((bits >> 16) & 0xffu), float(bits >> 24)) / 255.0;
}
