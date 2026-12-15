#version 440
// Pipeline color_mesh: walls, polygon fills, prisms and free
// meshes. Positions come as float32 high and low parts of their ECEF position and are
// made relative to the eye, as in line.vert. Meshes on the ground are pulled towards the
// eye like ground lines. The layout of the vertices and the Draw block is in
// GlobeDevice.py.
//
// A part moved as a whole after it was built (an object given a new pose) keeps its
// vertices: its row's view is turned and its eye taken back by the motion, so `relative`
// and the normals are in the frame it was built in, and `turn` brings them to ECEF.
//
// A measured part (the wall under a track) draws only where its measures lie in the
// draw's range: v_cut, the measure's distance inside both ends of it, is below 0 where
// the fragment stages (mesh.frag, mesh_shadow.frag) leave a fragment out.

layout(location = 0) in vec3 position_high;
layout(location = 1) in vec3 position_low;
layout(location = 2) in vec3 normal;            // ECEF
layout(location = 3) in vec4 color;             // RGBA, 0..1
layout(location = 4) in float measure;          // from the part's measure origin

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec3 v_normal;
layout(location = 2) out float v_w;             // the view depth (the slice's cut)
layout(location = 3) out vec3 v_up;             // up at the vertex (day and night)
layout(location = 4) out vec3 v_view;           // from the eye to the vertex, ECEF (lit look)
layout(location = 5) out vec2 v_cut;            // the measure less from, to less the measure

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
    vec4 options;         // x: lit in the lit look (0/1); y: the side drawn (mesh.frag)
    vec4 extra;           // depth pull, the frame's near plane, cut near, cut far
    vec4 earth;           // the Earth's centre in view space; w: on the ground (0/1)
    vec4 eye_high;        // the eye, ECEF, split like the points
    vec4 eye_low;
    vec4 turn;            // a moved part's turn, a quaternion (x, y, z, w); 0: not turned
    vec4 cut;             // the measures drawn, from and to (from the origin); z: cut (0/1)
} draw;

// A vector turned by the quaternion (unchanged, to the bit, by a turn of 0).
vec3 turned(vec3 v)
{
    vec3 q = draw.turn.xyz;
    return v + 2.0 * cross(q, cross(q, v) + draw.turn.w * v);
}

void main()
{
    precise vec3 high_part = position_high - draw.eye_high.xyz;
    precise vec3 low_part = position_low - draw.eye_low.xyz;
    precise vec3 relative = high_part + low_part;
    vec4 p = draw.model_view * vec4(relative, 1.0);
    if (draw.earth.w > 0.5)
        p.xyz *= 1.0 - draw.extra.x;      // towards the eye in depth only
    gl_Position = draw.projection * p;
    v_color = color * draw.tint;
    v_normal = turned(normal);
    v_w = gl_Position.w;
    vec3 from_eye = turned(relative);
    v_up = normalize(frame.eye_high.xyz + from_eye);
    v_view = from_eye;
    v_cut = draw.cut.z > 0.5 ? vec2(measure - draw.cut.x, draw.cut.y - measure) : vec2(1.0);
}
