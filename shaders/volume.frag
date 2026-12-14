#version 440
#extension GL_GOOGLE_include_directive : require
// Pipeline volume, fragment stage: the pixel's ray marched through a 3D grid of values
// (globe_grids3d), front to back.
// - The ray: from the eye through the pixel, with t its view depth, as the slices cut it.
//   It enters and leaves the volume's box (its axes east, north and up at its middle), and
//   is kept to the slice's cut and stopped where the camera's depth pass drew the ground
//   or an object (the depth target at 7, read with texelFetch at this pixel).
// - Its steps: about half a cell along the ray, at most options.y, the first one moved
//   by a fixed dither against banding (R2: even, at the scale of a pixel).
// - Its places, exact every SEGMENT steps and linear between (a straight ray's height is
//   off by L^2 / 8R over L, 0.1 m over 2.4 km): the point's longitude, latitude and height
//   (Bowring's formula), and from them its place in the frame: a lon/lat frame's column and
//   row; a local frame's from its raster (the table's rows from raster_size.z, two float32s
//   a point, bilinear); a polar frame's east and north metres from its centre, from its
//   raster too.
// - The cell at a place: a polar frame's from the slant range and the elevation of the beam
//   through the point, on the 4/3 Earth, and the azimuth; its layer or sweep from the
//   table's row 1 (16 bits, filtered), and beyond the vertical range as the layers next to
//   it. The cells at a segment's ends and middle are exact; where the middle one is where
//   the ends' mean is (within BENT cells), the steps take their cells linear between the
//   ends' (taken round the seam of a frame that closes round), else each step's exact from
//   its place (near a radar's centre, where the layers' spacing changes).
// - Each step: the level from the 3D texture at 2 (red and green the level times the
//   coverage in 16 bits, blue the coverage; globe_grids3d: a frame that closes round has a
//   cell more at each end of that axis, so the seam filters as any cell), its colour from
//   the table's row 0, the coverage fading the edges. A colour's opacity a is that of the
//   opacity distance (cell.w) of it: a step of s true metres is 1 - (1 - a)^(s / distance)
//   opaque (the vertical exaggeration, heights.y, stretches the cloud, not what it holds).
// - Its colours are its own, unlit; in the lit look, with the air's tables, seen through the
//   haze (atmosphere.glsl) as other objects are, once, at the depth the ray's opacity
//   gathered at on average.
// The colour out is premultiplied; the pipeline blends it over what is there.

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
    vec4 rect;        // the rectangle drawn, in the device's clip space: x0, y0, x1, y1
    vec4 eye;         // the eye from the box's centre, ECEF axes, metres; w: the frame's kind
                      // (0 lon/lat, 1 local, 2 polar)
    vec4 centre;      // the box's centre, ECEF; w: the axis whose cells close round (0 none,
                      // 1 columns, 2 rows)
    vec4 axis_x;      // the box's axes (ECEF unit vectors: east, north and up at its middle),
    vec4 axis_y;      // and in w half its size along each, metres
    vec4 axis_z;
    vec4 cell;        // a cell's size along the box's axes (m); w: the opacity distance (m)
    vec4 frame;       // lon/lat: the first cell's longitude and latitude, the spacings
                      // (radians); polar: range0, drange (m), azimuth0, dazimuth (degrees)
    vec4 size;        // cols, rows, layers, smooth (0/1)
    vec4 vertical;    // the vertical range (heights, m; a polar frame's elevations, degrees),
                      // colours, the table's width
    vec4 depth;       // the view depth at a depth d: x / (d - y); the slice's cut near and far
    vec4 options;     // a depth target (0/1), most steps; lon/lat: the middle column's
                      // longitude (radians); polar: azimuth_start (degrees); cells in a turn
                      // (lon/lat: columns, polar: rows; 0: none)
    vec4 heights;     // drawn = x + y height; the antenna's height; the table's rows
    vec4 raster;      // a local or polar frame's raster: west, south, east, north (radians)
    vec4 raster_size; // its points across and down, its first row, its middle longitude
    vec4 wrap;        // the least cell position a turn from the seam gives (lon/lat: columns,
                      // polar: rows); the layers a unit of height (elevation) below and above
                      // the vertical range
} draw;

layout(binding = 2) uniform sampler3D levels;
layout(binding = 6) uniform sampler2D table;
layout(binding = 7) uniform sampler2D scene_depth;

#include "atmosphere.glsl"

vec3 to_linear(vec3 c)
{
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
}

vec3 to_srgb(vec3 c)
{
    return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), c));
}

const float A = 6378137.0;
const float B = 6356752.314245;
const float E2 = 0.00669437999014;   // the first eccentricity, squared
const float EP2 = 0.00673949674228;  // the second, squared
const float PI = 3.14159265358979;
const float KA = 8494666.666667;     // the 4/3 Earth's radius (4/3 x 6371 km)
const float STEP_CELLS = 0.5;
const int SEGMENT = 8;
const float BENT = 0.05;

// Longitude, latitude (radians) and height (m) of an ECEF point: Bowring's formula, the
// sines and cosines from the tangents' parts.
vec3 geodetic(vec3 p)
{
    float r = length(p.xy);
    float az = A * p.z;
    float br = B * r;
    float q = inversesqrt(az * az + br * br);
    float sb = az * q;
    float cb = br * q;
    float y = p.z + EP2 * B * sb * sb * sb;
    float x = r - E2 * A * cb * cb * cb;
    float k = inversesqrt(x * x + y * y);
    float sl = y * k;
    float cl = x * k;
    float h = r * cl + p.z * sl - A * sqrt(1.0 - E2 * sl * sl);
    return vec3(atan(p.y, p.x), atan(y, x), h);
}

// An angle taken round to within half a turn of a middle one (radians).
float round_from(float angle, float middle)
{
    float d = angle - middle;
    return middle + d - 2.0 * PI * floor((d + PI) / (2.0 * PI));
}

// The table's float at texel i of the raster (float32 bits in a texel's four bytes).
float raster_float(int i)
{
    int width = int(draw.vertical.w);
    ivec2 at = ivec2(i % width, int(draw.raster_size.z) + i / width);
    uvec4 b = uvec4(texelFetch(table, at, 0) * 255.0 + 0.5);
    return uintBitsToFloat(b.x | (b.y << 8u) | (b.z << 16u) | (b.w << 24u));
}

vec2 raster_point(int i, int j)
{
    int at = 2 * (j * int(draw.raster_size.x) + i);
    return vec2(raster_float(at), raster_float(at + 1));
}

// The raster's two values at a longitude and latitude (radians): bilinear between the four
// points round it, beyond its edge from the points at the edge.
vec2 raster_at(float lon, float lat)
{
    vec2 last = draw.raster_size.xy - 1.0;
    float x = (round_from(lon, draw.raster_size.w) - draw.raster.x) /
              (draw.raster.z - draw.raster.x) * last.x;
    float y = (draw.raster.w - lat) / (draw.raster.w - draw.raster.y) * last.y;
    ivec2 base = clamp(ivec2(floor(vec2(x, y))), ivec2(0), ivec2(last) - 1);
    vec2 f = vec2(x, y) - vec2(base);
    vec2 top = mix(raster_point(base.x, base.y), raster_point(base.x + 1, base.y), f.x);
    vec2 bottom = mix(raster_point(base.x, base.y + 1), raster_point(base.x + 1, base.y + 1), f.x);
    return mix(top, bottom, f.y);
}

// A point's place in the frame (lon/lat, local: its column and row; polar: east and north
// metres from the centre) and its drawn height.
vec3 place(vec3 from_centre, int kind)
{
    vec3 g = geodetic(draw.centre.xyz + from_centre);
    if (kind == 0) {
        float lon = round_from(g.x, draw.options.z);
        return vec3((lon - draw.frame.x) / draw.frame.z, (g.y - draw.frame.y) / draw.frame.w,
                    g.z);
    }
    return vec3(raster_at(g.x, g.y), g.z);
}

// The fractional layer (a polar frame: sweep) at a height (elevation); beyond the vertical
// range, as the layers next to it.
float layer_at(float v)
{
    float x = (v - draw.vertical.x) / (draw.vertical.y - draw.vertical.x);
    if (x < 0.0)
        return -0.5 + (v - draw.vertical.x) * draw.wrap.y;
    if (x > 1.0)
        return draw.size.z - 0.5 + (v - draw.vertical.y) * draw.wrap.z;
    float width = draw.vertical.w;
    vec4 t = textureLod(table, vec2((x * (width - 1.0) + 0.5) / width, 1.5 / draw.heights.w),
                        0.0);
    // 255 (256 red + green) / 65535 is the 16 bits over 65535
    return (256.0 * t.r + t.g) * (255.0 / 65535.0) * draw.size.z - 0.5;
}

// The fractional cell at a place.
vec3 cell_at(vec3 q, int kind)
{
    float h = (q.z - draw.heights.x) / draw.heights.y;
    if (kind != 2)
        return vec3(q.xy, layer_at(h));
    // A radar: the beam through the point on the 4/3 Earth, from its ground range and its
    // height above the antenna; the ray from the azimuth
    float s = length(q.xy);
    float above = h - draw.heights.z;
    float theta = s / KA;
    float half_angle = sin(0.5 * theta);
    float dx = (KA + above) * sin(theta);
    float dy = above * cos(theta) - 2.0 * KA * half_angle * half_angle;
    float range = length(vec2(dx, dy));
    float elevation = degrees(atan(dy, dx));
    float azimuth = degrees(atan(q.x, q.y));
    float width = abs(draw.frame.w);
    float turned = draw.frame.w > 0.0 ? azimuth - draw.frame.z : draw.frame.z - azimuth;
    float u = mod(turned + draw.options.z, 360.0) - draw.options.z;
    return vec3((range - draw.frame.x) / draw.frame.y, u / width, layer_at(elevation));
}

// A cell position along the axis that turns (lon/lat: columns, polar: rows) taken round to
// within a turn from the least one.
vec3 taken_round(vec3 cell, int kind)
{
    float turn = draw.options.w;
    if (turn <= 0.0 || kind == 1)
        return cell;
    if (kind == 0)
        cell.x = draw.wrap.x + mod(cell.x - draw.wrap.x, turn);
    else
        cell.y = draw.wrap.x + mod(cell.y - draw.wrap.x, turn);
    return cell;
}

// A cell position moved by whole turns to the nearest to another (for a straight line
// between them).
vec3 near_to(vec3 cell, vec3 other, int kind)
{
    float turn = draw.options.w;
    if (turn <= 0.0 || kind == 1)
        return cell;
    if (kind == 0)
        cell.x -= turn * floor((cell.x - other.x) / turn + 0.5);
    else
        cell.y -= turn * floor((cell.y - other.y) / turn + 0.5);
    return cell;
}

// The levels at a cell, blended (smooth) or the nearest cell's: the texture's texel is the
// cell's, moved by the padding of an axis that closes round (pad), its size `texture_size`.
vec4 levels_at(vec3 cell, vec3 pad, vec3 texture_size, bool smooth_levels)
{
    vec3 at = cell + pad;
    if (!smooth_levels)
        return texelFetch(levels, clamp(ivec3(floor(at + 0.5)), ivec3(0),
                                        ivec3(texture_size) - 1), 0);
    return textureLod(levels, (at + 0.5) / texture_size, 0.0);
}

void main()
{
    // The pixel's ray in ECEF; t along it is the view depth
    vec3 ray_view = vec3(v_clip.x * frame.camera.x, v_clip.y * frame.camera.z * frame.camera.y,
                         -1.0);
    vec3 ray = transpose(mat3(frame.view)) * ray_view;
    vec3 o = draw.eye.xyz;
    // Into and out of the box (slabs along its axes)
    vec3 ob = vec3(dot(o, draw.axis_x.xyz), dot(o, draw.axis_y.xyz), dot(o, draw.axis_z.xyz));
    vec3 db = vec3(dot(ray, draw.axis_x.xyz), dot(ray, draw.axis_y.xyz),
                   dot(ray, draw.axis_z.xyz));
    vec3 half_size = vec3(draw.axis_x.w, draw.axis_y.w, draw.axis_z.w);
    vec3 safe = mix(db, vec3(1e-12), lessThan(abs(db), vec3(1e-12)));
    vec3 t0 = (-half_size - ob) / safe;
    vec3 t1 = (half_size - ob) / safe;
    vec3 tn = min(t0, t1);
    vec3 tf = max(t0, t1);
    float t_in = max(max(max(tn.x, tn.y), tn.z), draw.depth.z);
    float t_out = min(min(min(tf.x, tf.y), tf.z), draw.depth.w);
    if (draw.options.x > 0.5) {
        // The ground or an object the depth pass drew
        ivec2 size = textureSize(scene_depth, 0);
        ivec2 pixel = clamp(ivec2(gl_FragCoord.xy), ivec2(0), size - 1);
        float d = texelFetch(scene_depth, pixel, 0).r;
        if (d < 1.0)
            t_out = min(t_out, draw.depth.x / (d - draw.depth.y));
    }
    if (!(t_out > t_in))
        discard;

    // Steps of about half a cell along the ray
    float metres = length(ray);   // a unit of t
    vec3 direction = abs(db) / metres;
    vec3 per_cell = draw.cell.xyz / max(direction, vec3(1e-6));
    float step_m = STEP_CELLS * min(min(per_cell.x, per_cell.y), per_cell.z);
    float steps = clamp(ceil((t_out - t_in) * metres / step_m), 1.0, draw.options.y);
    float dt = (t_out - t_in) / steps;
    // A step's true metres: the exaggeration stretches the up axis only
    float true_metres = length(vec3(direction.xy, direction.z / max(draw.heights.y, 1e-6)));
    float exponent = dt * metres * true_metres / draw.cell.w;
    // The first step's dither: Roberts' R2 sequence over the pixels, even and without the
    // waves a gradient noise makes where the steps are long (a software device's 64)
    float jitter = fract(0.5 + dot(floor(gl_FragCoord.xy), vec2(0.7548776662, 0.5698402910)));

    int kind = int(draw.eye.w + 0.5);
    int wrap = int(draw.centre.w + 0.5);
    vec3 counts = draw.size.xyz;
    vec3 pad = vec3(wrap == 1 ? 1.0 : 0.0, wrap == 2 ? 1.0 : 0.0, 0.0);
    vec3 texture_size = counts + 2.0 * pad;
    int colours = int(draw.vertical.z);
    bool smooth_levels = draw.size.w > 0.5;
    vec4 sum = vec4(0.0);
    float t_sum = 0.0;  // the steps' depths, each times the opacity it adds
    int n = int(steps);
    vec3 start = vec3(0.0);  // the segment's places at its ends
    vec3 next = place(o + (t_in + jitter * dt) * ray, kind);
    vec3 start_cell = vec3(0.0);  // and their cells
    vec3 next_cell = cell_at(next, kind);
    bool bent = false;
    for (int k = 0; k < n; ++k) {
        int j = k % SEGMENT;
        if (j == 0) {
            start = next;
            start_cell = next_cell;
            next = place(o + (t_in + (float(k + SEGMENT) + jitter) * dt) * ray, kind);
            if (kind == 0) // the shorter way round
                next.x = near_to(next, start, kind).x;
            next_cell = near_to(cell_at(next, kind), start_cell, kind);
            vec3 middle = near_to(cell_at(mix(start, next, 0.5), kind), start_cell, kind);
            bent = any(greaterThan(abs(middle - 0.5 * (start_cell + next_cell)), vec3(BENT)));
        }
        float f = float(j) / float(SEGMENT);
        vec3 cell = taken_round(bent ? cell_at(mix(start, next, f), kind)
                                     : mix(start_cell, next_cell, f), kind);
        if (any(lessThan(cell, vec3(-0.5))) || any(greaterThanEqual(cell, counts - 0.5)))
            continue;
        vec4 s = levels_at(cell, pad, texture_size, smooth_levels);
        if (s.b <= 0.0)
            continue;
        // 255 (256 red + green) / 65535 is the level's 16 bits over 65535
        float level = 2.0 * (256.0 * s.r + s.g) / (257.0 * s.b) - 1.0;
        int index = level < 0.0 ? colours : min(int(level * float(colours)), colours - 1);
        vec4 c = texelFetch(table, ivec2(index, 0), 0);
        float a = c.a * s.b;
        if (a <= 0.0)
            continue;
        float alpha = 1.0 - pow(max(1.0 - a, 1e-6), exponent);
        float added = (1.0 - sum.a) * alpha;
        sum += vec4(c.rgb * added, added);
        t_sum += added * (t_in + (float(k) + jitter) * dt);
        if (sum.a > 0.995)
            break;
    }
    if (frame.light.x > 0.5 && frame.light.z > 0.5 && sum.a > 0.0) {
        // The air in front, at the depth the opacity gathered at on average
        vec3 seen = haze(t_sum / sum.a * ray, to_linear(sum.rgb / sum.a));
        sum.rgb = to_srgb(min(seen, vec3(1.0))) * sum.a;
    }
    frag_color = sum;
}
