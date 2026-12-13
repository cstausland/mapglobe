#version 440
// Pipeline textured_surface: surface tiles.
// Positions are float32 offsets from the tile centre; the mvp is already relative to
// that centre (RTC), so all numbers here are small. One draw per imagery tile (or the
// fill) per surface tile; the layout of the Draw block is in GlobeDevice.py.

layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec2 tile_uv;      // east and south fractions across the tile
layout(location = 3) in float mercator_v;  // Web Mercator fraction from the north edge

// centroid: with MSAA, edge pixels are shaded at a point the triangle covers, so the
// clip test never sees a coordinate extrapolated past the tile edge.
layout(location = 0) centroid out vec2 v_st;   // into the imagery texture
layout(location = 1) out vec2 v_tile_uv;
layout(location = 2) out vec3 v_normal;    // ECEF
layout(location = 3) out float v_depth;    // view depth, for the depth slice's cut
layout(location = 4) out vec3 v_up;        // the ellipsoid's normal, not normalized (lit look)
layout(location = 5) out vec3 v_relative;  // from the eye, ECEF (lit look: the shadows)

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
    mat4 mvp;
    vec4 tex_s;           // s = x * u + y
    vec4 tex_t;           // t = x * v + y; z = mode (surface.frag); w = opacity
    vec4 lat;             // north, span, Mercator limit (0 = none), fade width (degrees)
    vec4 clip;            // s min, s max, t min, t max
    vec4 fill;
    vec4 cap_north;
    vec4 cap_south;
    vec4 params;          // level; y, z: the slice keeps cut near <= view depth < cut far;
                          // w: a Web Mercator draw turns into its cap colours (surface.frag)
    vec4 light;           // the lit look only (else 0): the tile's centre (ECEF), the
                          // layer's shading
    vec4 relative;        // the lit look only: the tile's centre from the eye (ECEF), for
                          // the shadows
} draw;

const vec3 INVERSE_RADII = vec3(1.0 / 6378137.0, 1.0 / 6378137.0, 1.0 / 6356752.314245);

void main()
{
    float v = (abs(draw.tex_t.z - 1.0) < 0.5) ? mercator_v : tile_uv.y;
    v_st = vec2(draw.tex_s.x * tile_uv.x + draw.tex_s.y, draw.tex_t.x * v + draw.tex_t.y);
    v_tile_uv = tile_uv;
    v_normal = normal;
    v_up = (draw.light.xyz + position) * INVERSE_RADII * INVERSE_RADII;
    v_relative = draw.relative.xyz + position;
    gl_Position = draw.mvp * vec4(position, 1.0);
    // Clip w is the view depth. Only the projection's z row differs between depth
    // slices, so a fragment gets the same value in both and lands in exactly one.
    v_depth = gl_Position.w;
}
