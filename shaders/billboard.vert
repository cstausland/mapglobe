#version 440
// Pipeline billboard: an image from the atlas
// (a symbol, an icon or a label) facing the screen at its size in pixels, one quad per
// point. Points come as float32 high and low parts of their ECEF position and are made
// relative to the eye, as in line.vert. Points behind the Earth are hidden by a horizon
// test, not only by depth. The layout of the instances and the Draw block is in
// GlobeDevice.py.

layout(location = 0) in vec2 corner;           // -1 or +1 across and up
layout(location = 1) in vec3 position_high;
layout(location = 2) in vec3 position_low;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out float v_w;            // the view depth (the slice's cut)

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
    vec4 earth;           // the Earth's centre in view space; w: on the ground (0/1), and
                          // on terrain 1 + how steeply the ground may rise beside the point
    vec4 eye_high;        // the eye, ECEF, split like the points
    vec4 eye_low;
    vec4 quad;            // width, height, centre from the point (x, y up): device pixels
    vec4 horizon;         // the eye in the ellipsoid's scaled space, and |that|^2 - 1
} draw;

const vec3 INVERSE_RADII = vec3(1.0 / 6378137.0, 1.0 / 6378137.0, 1.0 / 6356752.314245);

// See line.vert: exact near the eye, `precise` so the sums are not regrouped.
vec3 relative_to_eye(vec3 high, vec3 low)
{
    precise vec3 high_part = high - draw.eye_high.xyz;
    precise vec3 low_part = low - draw.eye_low.xyz;
    precise vec3 relative = high_part + low_part;
    return relative;
}

// Cesium's ellipsoidal occluder, as GlobeMath.scaled_point_occluded, with the point
// relative to the eye: behind the plane of the horizon, and inside the Earth's shadow
// cone seen from the eye.
bool behind_the_earth(vec3 relative)
{
    vec3 vt = relative * INVERSE_RADII;
    float vt_dot_vc = -dot(vt, draw.horizon.xyz);
    float vh2 = draw.horizon.w;
    return vt_dot_vc > vh2 && vt_dot_vc * vt_dot_vc / dot(vt, vt) > vh2;
}

// Device pixels from the bottom left (y up on the screen) to clip-space x and y. The
// clip-space y sign is -1 where the backend's y runs down (Vulkan).
vec2 ndc_of(vec2 px)
{
    vec2 ndc = px / frame.viewport.xy * 2.0 - 1.0;
    return vec2(ndc.x, ndc.y * frame.camera.z);
}

vec3 ray_of(vec2 ndc)
{
    return vec3(ndc.x / draw.projection[0][0], ndc.y / draw.projection[1][1], -1.0);
}

void main()
{
    vec3 relative = relative_to_eye(position_high, position_low);
    vec4 p = draw.model_view * vec4(relative, 1.0);
    // The camera looks down -z. Points at the near plane or behind the Earth: not drawn.
    if (p.z > -draw.extra.y * 1.002 || behind_the_earth(relative)) {
        gl_Position = vec4(0.0, 0.0, 2.0, 1.0);
        v_uv = vec2(0.0);
        v_w = 1.0;
        return;
    }
    // The quad in device pixels, its bottom left on a pixel boundary so that the image's
    // pixels land on the screen's (sharp text).
    vec4 c = draw.projection * p;
    vec2 point_px = (vec2(c.x, c.y * frame.camera.z) / c.w * 0.5 + 0.5) * frame.viewport.xy;
    vec2 size = draw.quad.xy;
    vec2 low = floor(point_px + draw.quad.zw - 0.5 * size + 0.5);

    // The image faces the screen at one depth. A point on the ground would sink halfway
    // into it when seen at a grazing angle, so such an image comes forward to the nearest
    // place where the rays through its corners meet the ground plane through the point:
    // the ground under every pixel of it is at least that far. Every corner computes the
    // same depth, so the quad is flat.
    float depth = -p.z;
    if (draw.earth.w > 0.5) {
        vec3 up = normalize(p.xyz - draw.earth.xyz);
        for (int k = 0; k < 4; k++) {
            vec2 at = low + vec2(float(k & 1), float((k >> 1) & 1)) * size;
            vec3 ray = ray_of(ndc_of(at));
            float facing = dot(ray, up);
            if (facing < -1e-6)
                depth = min(depth, max(dot(p.xyz, up) / facing, draw.extra.y * 1.01));
        }
        // Terrain rises above that plane beside the point, and would cut the image off there:
        // so much nearer as it can rise within the image's reach, and no more than mountains do.
        float rise = draw.earth.w - 1.0;
        if (rise > 0.0) {
            vec2 reach = max(abs(low - point_px), abs(low + size - point_px));
            float metres = length(reach) * 2.0 * -p.z
                           / (draw.projection[1][1] * frame.viewport.y);
            depth = max(depth - rise * min(metres, 9000.0), min(depth, draw.extra.y * 1.01));
        }
    }
    vec2 here = low + (corner * 0.5 + 0.5) * size;
    vec3 v = ray_of(ndc_of(here)) * depth;
    // Towards the eye in depth only: the screen position does not change.
    v *= 1.0 - draw.extra.x;
    gl_Position = draw.projection * vec4(v, 1.0);
    v_uv = vec2(mix(draw.uv_rect.x, draw.uv_rect.z, corner.x * 0.5 + 0.5),
                mix(draw.uv_rect.w, draw.uv_rect.y, corner.y * 0.5 + 0.5));
    v_w = gl_Position.w;
}
