#version 440
// Pipeline volume, fragment stage: the pixel's ray marched through a 3D grid of values
// (globe_grids3d) in a lon/lat frame, front to back.
// - The ray: from the eye through the pixel, with t its view depth, as the slices cut it.
//   It enters and leaves the volume's box (its axes east, north and up at its middle), and
//   is kept to the slice's cut and stopped where the camera's depth pass drew the ground
//   or an object (the depth target at 7, read with texelFetch at this pixel).
// - Its steps: about half a cell along the ray, at most options.y, the first one moved
//   by a fixed noise against banding.
// - Each step: the point's column, row and layer, exact every SEGMENT steps (Bowring's
//   formula, and the layer from the table's row 1) and linear between (a straight ray's
//   height is off by L^2 / 8R over L, 0.1 m over 2.4 km), the level from the 3D texture at 2
//   (red and green the level times the coverage in 16 bits, blue the coverage;
//   globe_grids3d), its colour from the table's row 0, the coverage fading the edges. A
//   colour's opacity a is that of the opacity distance (cell.w) of it: a step of s metres
//   is 1 - (1 - a)^(s / distance) opaque.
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
    vec4 eye;         // the eye from the box's centre, ECEF axes, metres
    vec4 centre;      // the box's centre, ECEF
    vec4 axis_x;      // the box's axes (ECEF unit vectors: east, north and up at its middle),
    vec4 axis_y;      // and in w half its size along each, metres
    vec4 axis_z;
    vec4 cell;        // a cell's size along the box's axes (m); w: the opacity distance (m)
    vec4 frame;       // the first cell's longitude and latitude, the spacings (radians)
    vec4 size;        // cols, rows, layers, smooth (0/1)
    vec4 vertical;    // the lower and upper edge (m above the ellipsoid), colours, table width
    vec4 depth;       // the view depth at a depth d: x / (d - y); the slice's cut near and far
    vec4 options;     // a depth target (0/1), most steps, the middle column's longitude (radians)
    vec4 reserved0;
    vec4 reserved1;
    vec4 reserved2;
    vec4 reserved3;
} draw;

layout(binding = 2) uniform sampler3D levels;
layout(binding = 6) uniform sampler2D table;
layout(binding = 7) uniform sampler2D scene_depth;

const float A = 6378137.0;
const float B = 6356752.314245;
const float E2 = 0.00669437999014;   // the first eccentricity, squared
const float EP2 = 0.00673949674228;  // the second, squared
const float PI = 3.14159265358979;
const float STEP_CELLS = 0.5;
const int SEGMENT = 8;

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

// The table's float at row 1, column i (float32 bits in a texel's four bytes).
float table_float(int i)
{
    uvec4 b = uvec4(texelFetch(table, ivec2(i, 1), 0) * 255.0 + 0.5);
    return uintBitsToFloat(b.x | (b.y << 8u) | (b.z << 16u) | (b.w << 24u));
}

// The fractional layer at a height between the volume's edges.
float layer_at(float h)
{
    int width = int(draw.vertical.w);
    float x = clamp((h - draw.vertical.x) / (draw.vertical.y - draw.vertical.x), 0.0, 1.0)
              * float(width - 1);
    int i = min(int(x), width - 2);
    return mix(table_float(i), table_float(i + 1), x - float(i));
}

// The cell position of a point on the ray: column, row (the longitude taken round from the
// middle column's) and layer, fractional; below and above the volume, a layer beyond it.
vec3 grid_position(vec3 from_centre)
{
    vec3 g = geodetic(draw.centre.xyz + from_centre);
    float dl = g.x - draw.options.z;
    dl -= 2.0 * PI * floor((dl + PI) / (2.0 * PI));
    float layer = g.z < draw.vertical.x ? -1.0
                : g.z > draw.vertical.y ? draw.size.z
                                        : layer_at(g.z);
    return vec3((draw.options.z + dl - draw.frame.x) / draw.frame.z,
                (g.y - draw.frame.y) / draw.frame.w, layer);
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
    float exponent = dt * metres / draw.cell.w;
    float jitter = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));

    vec3 counts = draw.size.xyz;
    int colours = int(draw.vertical.z);
    bool smooth_levels = draw.size.w > 0.5;
    vec4 sum = vec4(0.0);
    int n = int(steps);
    vec3 start = vec3(0.0);
    vec3 next = grid_position(o + (t_in + jitter * dt) * ray);
    for (int k = 0; k < n; ++k) {
        int j = k % SEGMENT;
        if (j == 0) {
            start = next;
            next = grid_position(o + (t_in + (float(k + SEGMENT) + jitter) * dt) * ray);
        }
        vec3 cell = mix(start, next, float(j) / float(SEGMENT));
        if (any(lessThan(cell, vec3(-0.5))) || any(greaterThanEqual(cell, counts - 0.5)))
            continue;
        vec4 s = smooth_levels
            ? textureLod(levels, (cell + 0.5) / counts, 0.0)
            : texelFetch(levels, clamp(ivec3(floor(cell + 0.5)), ivec3(0), ivec3(counts) - 1), 0);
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
        sum += (1.0 - sum.a) * vec4(c.rgb * alpha, alpha);
        if (sum.a > 0.995)
            break;
    }
    frag_color = sum;
}
