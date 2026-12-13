#version 440
#extension GL_GOOGLE_include_directive : require
// Pipeline textured_surface, fragment stage. Flat look by default (exact tile colours,
// as in 2D). The lit look lights the colours in linear colour: the
// sky's light and the sun's through the air there (day, twilight and night; ground_light
// in atmosphere.glsl), and the terrain's relief as strongly as the layer's shading
// (Draw.light.w) says, with the sun's light kept from what lies in shadow (sun_shadow in
// shadows.glsl); then the air between the eye and the ground hazes it (haze).
//
// Imagery draws sample their tile, discard what lies outside the tile's own part
// (clip), and Web Mercator draws fade out over the last `feather` degrees before the
// limit (85.05). The fill draw is the background, turning into the cap colours over
// the same band.
//
// Modes (tex_t.z): 0 EPSG:4326, 1 Web Mercator, 2 the fill, 3 a Web Mercator layer's cap
// colour beyond its limit, 4 polar imagery, 5 an image.
//   1 with params.w = 1: over the band, the imagery turns into cap_north or cap_south
//     (as opaque as that colour) instead of fading out, and stops at the limit, where
//     its mode 3 draw takes over.
//   4: v_st is (longitude, latitude); fill holds the projection (k, lon0, sign of the
//     pole, equal-area 0/1), cap_north the texture's top left corner (projected metres)
//     and 1 / its size; lat.z is where the cap starts (degrees towards the pole), and
//     the imagery fades in over the feather from there.
//   5: an image (globe_images). fill, cap_north and cap_south hold
//     the rows of a homography from v_st (a tile's u, v, or an image's own s, t) to the
//     image's s, t; outside clip, and where w is not above 0, nothing is drawn; its alpha
//     times the opacity.
//   6: a grid's cells (globe_grids). The texture holds 32-bit words,
//     one a texel: the cells' levels (float bits; none: all ones), the colour table (row
//     fill.z: fill.w colours, then the below colour) and a raster. v_st is the cell
//     position, or a position in the raster (fill.y 1: of cell positions; 2: of east and
//     north metres from a polar frame's centre, cap_south its range0, drange, azimuth0 and
//     dazimuth, cap_north.w where its azimuths are taken round from); clip is (cols, rows,
//     wrap cols, wrap rows); cap_north.xyz the raster's first row and points across and
//     down; without a raster, cap_south.y above 0 takes a lon/lat frame's cell position
//     round its seam (from cap_south.x, cap_south.y cells a turn). The nearest cell's level,
//     or with fill.x the levels of the four nearest cells that have one blended, picks the
//     colour: floor(level x n), the below colour below 0; a cell without a level is not
//     drawn. The colour's alpha times the opacity.

layout(location = 0) centroid in vec2 v_st;
layout(location = 1) in vec2 v_tile_uv;
layout(location = 2) in vec3 v_normal;
layout(location = 3) in float v_depth;
layout(location = 4) in vec3 v_up;
layout(location = 5) in vec3 v_relative;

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
    mat4 mvp;
    vec4 tex_s;
    vec4 tex_t;
    vec4 lat;
    vec4 clip;
    vec4 fill;
    vec4 cap_north;
    vec4 cap_south;
    vec4 params;
    vec4 light;
    vec4 relative;
} draw;

layout(binding = 2) uniform sampler2D tile_texture;

#include "atmosphere.glsl"
#include "shadows.glsl"

const float E = 0.0818191908426215;   // WGS 84's eccentricity
const float E2 = 0.00669437999014132; // its square

// The fragment's ECEF position is v_up times the radii squared (surface.vert).
const vec3 RADII_SQUARED = vec3(6378137.0 * 6378137.0, 6378137.0 * 6378137.0,
                                6356752.314245 * 6356752.314245);

vec3 to_linear(vec3 c)
{
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
}

vec3 to_srgb(vec3 c)
{
    return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), c));
}

// GlobeTiles' polar_xy(): metres in the polar projection, written from the colatitude so
// that nothing cancels near the pole.
vec2 polar_xy(float lon, float lat)
{
    float pole = draw.fill.z; // +1 north, -1 south
    float chi = radians(90.0 - pole * lat);
    float s = cos(chi);
    float rho;
    if (draw.fill.w < 0.5) {
        rho = draw.fill.x * tan(0.5 * chi) * pow((1.0 + E * s) / (1.0 - E * s), 0.5 * E);
    } else {
        float half_chi = sin(0.5 * chi);
        float d = 2.0 * half_chi * half_chi;
        float y = E * d / (1.0 - E2 * s);
        float y2 = y * y; // atanh(y), y < 0.17
        float atanh_y = y * (1.0 + y2 * (1.0 / 3.0 + y2 * (1.0 / 5.0 + y2 * (1.0 / 7.0
                        + y2 * (1.0 / 9.0 + y2 / 11.0)))));
        float q = d * (1.0 + E2 * s) / (1.0 - E2 * s * s) + (1.0 - E2) / E * atanh_y;
        rho = draw.fill.x * sqrt(max(q, 0.0));
    }
    float theta = radians(lon - draw.fill.y);
    return vec2(rho * sin(theta), -pole * rho * cos(theta));
}

// Mode 6: the texture's 32-bit word at an index (texels left to right, row by row).
const uint GRID_NONE = 0xFFFFFFFFu;

uint grid_word(int index)
{
    int width = textureSize(tile_texture, 0).x;
    uvec4 b = uvec4(texelFetch(tile_texture, ivec2(index % width, index / width), 0) * 255.0
                    + 0.5);
    return b.x | (b.y << 8u) | (b.z << 16u) | (b.w << 24u);
}

// The level of a cell inside the grid; false for none.
bool grid_level(vec2 cell, out float level)
{
    uint bits = grid_word(int(cell.y) * int(draw.clip.x + 0.5) + int(cell.x));
    level = uintBitsToFloat(bits);
    return bits != GRID_NONE;
}

// The cell at a fractional position (round the seam of a frame that closes round), and
// whether it is inside the grid.
bool grid_cell(vec2 f, out vec2 cell)
{
    cell = floor(f + 0.5);
    if (draw.clip.z > 0.5)
        cell.x = mod(cell.x, draw.clip.x);
    if (draw.clip.w > 0.5)
        cell.y = mod(cell.y, draw.clip.y);
    return cell.x >= 0.0 && cell.y >= 0.0 && cell.x < draw.clip.x && cell.y < draw.clip.y;
}

// The cell position at v_st, from the raster (bilinear between its points round v_st);
// false where there is none.
bool grid_position(out vec2 f)
{
    f = v_st;
    int raster = int(draw.fill.y + 0.5);
    if (raster == 0) {
        if (draw.cap_south.y > 0.0)
            f.x = draw.cap_south.x + mod(f.x - draw.cap_south.x, draw.cap_south.y);
        return true;
    }
    vec2 size = draw.cap_north.yz;
    if (v_st.x < 0.0 || v_st.y < 0.0 || v_st.x > size.x - 1.0 || v_st.y > size.y - 1.0)
        return false;
    vec2 c = min(floor(v_st), size - 2.0);
    vec2 w = v_st - c;
    int first = int(draw.cap_north.x + 0.5) * textureSize(tile_texture, 0).x;
    int across = int(size.x + 0.5);
    vec2 v[4];
    for (int k = 0; k < 4; ++k) {
        int index = first + 2 * ((int(c.y) + k / 2) * across + int(c.x) + k % 2);
        uint a = grid_word(index);
        uint b = grid_word(index + 1);
        if (a == GRID_NONE || b == GRID_NONE)
            return false;
        v[k] = vec2(uintBitsToFloat(a), uintBitsToFloat(b));
    }
    f = mix(mix(v[0], v[1], w.x), mix(v[2], v[3], w.x), w.y);
    if (raster == 2) {
        // east and north metres from a polar frame's centre: its range and azimuth
        float range = length(f);
        float azimuth = range > 0.0 ? degrees(atan(f.x, f.y)) : 0.0;
        vec4 polar = draw.cap_south;
        float start = draw.cap_north.w;
        float u = mod(sign(polar.w) * (azimuth - polar.z) + start, 360.0) - start;
        f = vec2((range - polar.x) / polar.y, u / abs(polar.w));
    }
    return true;
}

// The colour of a grid at v_st; false where it draws nothing.
bool grid_colour(out vec4 color)
{
    color = vec4(0.0);
    vec2 f;
    vec2 cell;
    float level;
    if (!grid_position(f) || !grid_cell(f, cell))
        return false;
    if (!grid_level(cell, level))
        return false;
    if (draw.fill.x > 0.5) {
        // smooth: the levels of the four nearest cells that have one, blended (as the
        // nearest's and the others' differences from it, so that equal levels stay exact)
        vec2 c0 = clamp(floor(f), vec2(-1.0), draw.clip.xy - 1.0);
        vec2 w = clamp(f - c0, 0.0, 1.0);
        float nearest = level;
        float total = 0.0;
        float weight = 0.0;
        for (int k = 0; k < 4; ++k) {
            vec2 c = c0 + vec2(float(k % 2), float(k / 2));
            if (draw.clip.z > 0.5)
                c.x = mod(c.x, draw.clip.x);
            if (draw.clip.w > 0.5)
                c.y = mod(c.y, draw.clip.y);
            if (c.x < 0.0 || c.y < 0.0 || c.x >= draw.clip.x || c.y >= draw.clip.y)
                continue;
            float value;
            if (grid_level(c, value)) {
                float wk = (k % 2 == 1 ? w.x : 1.0 - w.x) * (k / 2 == 1 ? w.y : 1.0 - w.y);
                total += wk * (value - nearest);
                weight += wk;
            }
        }
        if (weight > 0.0)
            level = nearest + total / weight;
    }
    int n = int(draw.fill.w + 0.5);
    int index = level < 0.0 ? n : min(int(floor(min(level, 2.0) * float(n))), n - 1);
    color = texelFetch(tile_texture, ivec2(index, int(draw.fill.z + 0.5)), 0);
    color.a *= draw.tex_t.w;
    return color.a > 0.0;
}

void main()
{
    // The depth slice's own part of the view (GlobeDepth).
    if (v_depth < draw.params.y || v_depth >= draw.params.z)
        discard;
    float latitude = draw.lat.x - v_tile_uv.y * draw.lat.y;
    float limit = draw.lat.z;
    float feather = max(draw.lat.w, 1e-4);
    int mode = int(draw.tex_t.z + 0.5);
    vec4 color;
    if (mode == 2) {
        color = draw.fill;
        if (limit > 0.0) {
            color = mix(color, draw.cap_north, smoothstep(limit - feather, limit, latitude));
            color = mix(color, draw.cap_south, smoothstep(limit - feather, limit, -latitude));
        }
        color.a = 1.0;
    } else if (mode == 3) {
        if (abs(latitude) < limit)
            discard;
        color = (latitude > 0.0) ? draw.cap_north : draw.cap_south;
        color.a *= draw.tex_t.w;
    } else if (mode == 4) {
        float towards_pole = draw.fill.z * latitude;
        if (towards_pole < limit)
            discard;
        vec2 xy = polar_xy(v_st.x, v_st.y);
        vec2 st = vec2(xy.x - draw.cap_north.x, draw.cap_north.y - xy.y) * draw.cap_north.z;
        if (st.x < draw.clip.x || st.x > draw.clip.y || st.y < draw.clip.z || st.y > draw.clip.w)
            discard;
        color = texture(tile_texture, st);
        color.a = draw.tex_t.w * smoothstep(limit, limit + feather, towards_pole);
    } else if (mode == 5) {
        vec3 uv = vec3(v_st, 1.0);
        vec3 h = vec3(dot(draw.fill.xyz, uv), dot(draw.cap_north.xyz, uv),
                      dot(draw.cap_south.xyz, uv));
        vec2 st = h.xy / max(h.z, 1e-30);
        color = texture(tile_texture, st);
        color.a *= draw.tex_t.w;
        if (h.z <= 0.0 || st.x < draw.clip.x || st.x > draw.clip.y || st.y < draw.clip.z
                || st.y > draw.clip.w || color.a <= 0.0)
            discard;
    } else if (mode == 6) {
        if (!grid_colour(color))
            discard;
    } else {
        if (v_st.x < draw.clip.x || v_st.x > draw.clip.y
                || v_st.y < draw.clip.z || v_st.y > draw.clip.w)
            discard;
        color = texture(tile_texture, v_st);
        color.a = draw.tex_t.w;
        if (limit > 0.0) {
            float band = smoothstep(limit - feather, limit, abs(latitude));
            if (draw.params.w > 0.5) {
                if (abs(latitude) >= limit)
                    discard;
                vec4 cap = (latitude > 0.0) ? draw.cap_north : draw.cap_south;
                color.rgb = mix(color.rgb, cap.rgb, band * cap.a);
                color.a *= 1.0 - band * (1.0 - cap.a);
            } else {
                color.a *= 1.0 - band;
            }
        }
    }
    if (frame.light.x > 0.5) {
        vec3 up = normalize(v_up);
        vec3 n = normalize(mix(up, normalize(v_normal), draw.light.w));
        vec3 position = v_up * RADII_SQUARED;
        float sunlit = sun_shadow(v_relative, normalize(v_normal), v_depth);
        vec3 lit = to_linear(color.rgb) * ground_light(position, n, up, sunlit);
        vec3 eye = frame.eye_high.xyz + frame.eye_low.xyz;
        color.rgb = to_srgb(min(haze(position - eye, lit), vec3(1.0)));
    }
    if (frame.debug.x > 0.5) {
        vec2 dist = min(v_tile_uv, vec2(1.0) - v_tile_uv);
        vec2 width = fwidth(v_tile_uv) * 1.5;
        vec2 inside = smoothstep(vec2(0.0), width, dist);
        float edge = 1.0 - min(inside.x, inside.y);
        color.rgb = mix(color.rgb, vec3(1.0, 0.25, 0.1), edge);
    }
    frag_color = color;
}
