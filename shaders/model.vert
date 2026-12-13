#version 440
// Pipeline lit_mesh: glTF models
// (globe_models). Each vertex is in its node's space; each instance is one copy of the
// model, for that node: its origin (ECEF, float32 high and low parts, made relative to the
// eye as in mesh.vert), the linear map from the node's space to ECEF (glTF's axes turned
// into place, the node's transform and the copy's scale), the node's offset from the origin
// (ECEF metres), its sizing and its tint. A copy is drawn size_factor times larger (the
// minimum pixel size), about its origin. The same stage draws the shadow maps (with
// shadow.frag): the Draw block then holds the sun's view, and the frame block is the
// screen's.

layout(location = 0) in vec3 position;          // the node's space
layout(location = 1) in vec3 normal;
layout(location = 2) in vec2 texcoord;          // the base colour texture's
layout(location = 3) in vec4 color;             // COLOR_0, linear
layout(location = 4) in vec3 origin_high;       // per instance: floats 0 to 2
layout(location = 5) in vec3 origin_low;        // 3 to 5
layout(location = 6) in vec3 axis_x;            // 6 to 14: the linear map, column by column
layout(location = 7) in vec3 axis_y;
layout(location = 8) in vec3 axis_z;
layout(location = 9) in vec3 offset;            // 15 to 17
layout(location = 10) in vec3 sizing;           // 18 to 20: radius (m), minimum size
                                                // (logical pixels; 0: none), largest factor
layout(location = 11) in vec4 tint;             // 21 to 24: as given (sRGB)

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec3 v_normal;         // ECEF
layout(location = 2) out vec2 v_texcoord;
layout(location = 3) out float v_w;             // the view depth (the slice's cut)
layout(location = 4) out vec3 v_up;             // up at the vertex
layout(location = 5) out vec3 v_view;           // from the eye to the vertex, ECEF
layout(location = 6) flat out vec4 v_tint;      // linear
layout(location = 7) flat out float v_mirrored; // the map turns the faces inside out (1)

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
    mat4 model_view;      // the view rotation (the sun's, for a shadow map)
    mat4 projection;
    vec4 base_colour;     // the material's, linear
    vec4 material;        // alpha mode (0 opaque, 1 mask, 2 blend), alpha cutoff,
                          // double-sided (0/1), unlit (0/1)
    vec4 extra;           // depth pull (0), the frame's near plane, cut near, cut far
    vec4 earth;           // the Earth's centre in view space
    vec4 eye_high;        // the eye, ECEF, split like the points (the screen's, for a shadow map)
    vec4 eye_low;
    vec4 emissive;        // linear; w: textured (0/1)
    vec4 texturing;       // the wrapping in s and t (0 repeat, 1 clamp, 2 mirrored)
} draw;

vec3 to_linear(vec3 c)
{
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
}

// globe_models::size_factor: enough for the bounding sphere to span the minimum size
float size_factor(float distance)
{
    float factor = 1.0;
    float minimum = sizing.y * frame.viewport.z;
    if (minimum > 0.0 && sizing.x > 0.0) {
        float pixels = sizing.x * frame.viewport.y / (max(distance, 1e-3) * frame.camera.y);
        if (pixels < minimum)
            factor = minimum / pixels;
    }
    return min(factor, sizing.z);
}

void main()
{
    precise vec3 high_part = origin_high - draw.eye_high.xyz;
    precise vec3 low_part = origin_low - draw.eye_low.xyz;
    precise vec3 to_origin = high_part + low_part;
    float factor = size_factor(length(to_origin));
    mat3 m = mat3(axis_x, axis_y, axis_z);
    vec3 relative = to_origin + factor * (m * position + offset);
    vec4 p = draw.model_view * vec4(relative, 1.0);
    gl_Position = draw.projection * p;
    // Normals by the cofactors (the inverse transposed, times the determinant)
    float det = dot(axis_x, cross(axis_y, axis_z));
    vec3 n = cross(axis_y, axis_z) * normal.x + cross(axis_z, axis_x) * normal.y
             + cross(axis_x, axis_y) * normal.z;
    v_normal = det < 0.0 ? -n : n;
    v_mirrored = det < 0.0 ? 1.0 : 0.0;
    v_color = color;
    v_texcoord = texcoord;
    v_tint = vec4(to_linear(tint.rgb), tint.a);
    v_w = gl_Position.w;
    v_up = normalize(frame.eye_high.xyz + relative);
    v_view = relative;
}
