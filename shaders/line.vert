#version 440
// Pipeline polyline: one instance per segment, a quad widened
// on the screen to the line width. Points come as float32 high and low parts of their
// ECEF position and are made relative to the eye here (view_of). The layout of the
// instances and of the Draw block is in GlobeDevice.py.
//
// Joins: the instance buffer is bound three times, one instance apart, so each segment
// also sees the segments before and after it. Where a neighbour shares the end point
// (the same float bits: it is the same point of the same part), both quads put that
// corner pair on the mitre line, computed from the same numbers in the same way, so they
// meet exactly: no gap and no overlap (an overlap would blend twice and show as a dot).
// Elsewhere (the ends of a part, a turn sharper than the mitre limit, a point behind the
// near plane) the quad ends square, half a width beyond the point. Where a line goes on in
// another draw, the row beside is that draw's segment, read for the join only: its
// distances are blank (1e30).
//
// Measures: a measured line (a track) draws only the part whose measures lie in the
// draw's range. A segment outside it is left out; one across an end of it ends there,
// square. The segment keeps its own direction and dashes, so the joins of its neighbours
// and the dashes stay where they are as the range moves.

layout(location = 0) in vec2 corner;      // x: 0 at the start, 1 at the end; y: side -1 or +1
layout(location = 1) in vec3 start_high;
layout(location = 2) in vec3 start_low;
layout(location = 3) in vec3 end_high;
layout(location = 4) in vec3 end_low;
layout(location = 5) in vec2 distance;    // metres along the line at the start and the end
layout(location = 6) in vec3 prev_start_high;   // the segment before (the instance before)
layout(location = 7) in vec3 prev_start_low;
layout(location = 8) in vec3 prev_end_high;
layout(location = 9) in vec3 prev_end_low;
layout(location = 10) in vec3 next_start_high;  // the segment after
layout(location = 11) in vec3 next_start_low;
layout(location = 12) in vec3 next_end_high;
layout(location = 13) in vec3 next_end_low;
layout(location = 14) in vec4 measure;    // at the start and the end, high and low parts each

// Screen-space quantities must be interpolated linearly on the screen, but a draped quad
// has corners at different depths, so perspective-correct interpolation would skew them.
// `noperspective` is missing in GLSL ES 3.00 (WebGL 2), so the portable trick is used:
// pass value * w and w, and divide in the fragment shader.
layout(location = 0) out float v_across;  // device pixels from the centre line, times w
layout(location = 1) out float v_along;   // device pixels along the line (dashes), times w
layout(location = 2) out float v_w;       // the clip-space w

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
    vec4 color;
    vec4 style;           // width, dash, gap (device pixels), device pixels per metre
    vec4 extra;           // depth pull, the frame's near plane, cut near, cut far (line.frag)
    vec4 earth;           // the Earth's centre in view space; w: drape on the ground (0/1)
    vec4 eye_high;        // the eye, ECEF, split like the points
    vec4 eye_low;
    vec4 pattern;         // a second dash and gap after the first (dash-dot), 0 = none;
                          // z: cut to the measure range (0/1)
    vec4 range;           // the measures drawn: from (high, low parts), to (high, low)
} draw;

const float MIN_SCREEN_LENGTH = 1e-3;     // device pixels: shorter segments are not joined
const float MITRE_LIMIT = 4.0;            // longest mitre, in half widths
// Rows that are not segments: from
// the blank rows' 1e30 up. A segment next to a seam row (2e30) ends flat at its point,
// where the line goes on in the next tile.
const float NOT_A_SEGMENT = 0.5e30;
const float SEAM = 1.5e30;

// A point relative to the eye, in view space. Near the eye the high parts are almost
// equal, so their difference is exact, and the low parts add the rest: precise to well
// under a millimetre where it matters. `precise` keeps the compiler
// from regrouping the sums.
vec4 view_of(vec3 high, vec3 low)
{
    precise vec3 high_part = high - draw.eye_high.xyz;
    precise vec3 low_part = low - draw.eye_low.xyz;
    precise vec3 relative = high_part + low_part;
    return draw.model_view * vec4(relative, 1.0);
}

// How far from p towards q the clip plane z = cz lies (p is in front of the plane).
float cut_fraction(vec4 p, vec4 q, float cz)
{
    return (p.z - cz) / (p.z - q.z);
}

// Device pixels from the centre of the viewport.
vec2 screen_of(vec4 v)
{
    vec4 c = draw.projection * v;
    return c.xy / c.w * (0.5 * frame.viewport.xy);
}

void main()
{
    // The camera looks down -z. Segments are clipped a little beyond the near plane, so
    // the depth pull below cannot push a corner in front of it. It is the frame's near
    // plane in every depth slice: everything here but the depth is then the same in
    // each slice, and line.frag keeps each fragment in one slice only.
    float cz = -draw.extra.y * 1.002;
    if (start_high.x > NOT_A_SEGMENT || distance.x > NOT_A_SEGMENT) {
        gl_Position = vec4(0.0, 0.0, 2.0, 1.0);          // a row between runs: outside
        v_across = 0.0;
        v_along = 0.0;
        v_w = 1.0;
        return;
    }
    // The measure range: the part drawn, ta to tb as fractions of the segment. Measures
    // less the range's ends as high and low parts, as for the points: exact near them.
    float ta = 0.0;
    float tb = 1.0;
    bool start_inside = true;                             // inside the range: joined there
    bool end_inside = true;
    if (draw.pattern.z > 0.5) {
        precise float start_from = (measure.x - draw.range.x) + (measure.y - draw.range.y);
        precise float start_to = (draw.range.z - measure.x) + (draw.range.w - measure.y);
        precise float end_from = (measure.z - draw.range.x) + (measure.w - draw.range.y);
        precise float end_to = (draw.range.z - measure.z) + (draw.range.w - measure.w);
        precise float span = (measure.z - measure.x) + (measure.w - measure.y);
        if (span > 0.0) {
            ta = max(-start_from / span, 0.0);
            tb = min(start_to / span, 1.0);
        }
        if (end_from <= 0.0 || start_to <= 0.0 || tb <= ta) {
            gl_Position = vec4(0.0, 0.0, 2.0, 1.0);      // outside the range: outside
            v_across = 0.0;
            v_along = 0.0;
            v_w = 1.0;
            return;
        }
        start_inside = start_from > 0.0;
        end_inside = end_to > 0.0;
    }
    vec4 a = view_of(start_high, start_low);
    vec4 b = view_of(end_high, end_low);
    vec4 a0 = a;                                          // before the near plane cuts them
    vec4 b0 = b;
    bool a_cut = a.z > cz;
    bool b_cut = b.z > cz;
    if (a_cut && b_cut) {
        gl_Position = vec4(0.0, 0.0, 2.0, 1.0);          // behind the camera: outside
        v_across = 0.0;
        v_along = 0.0;
        v_w = 1.0;
        return;
    }
    float da = distance.x;
    float db = distance.y;
    float na = 0.0;                                       // the part in front, as fractions
    float nb = 1.0;
    if (a_cut) {
        float f = cut_fraction(a, b, cz);
        a = mix(a, b, f);
        da = mix(da, db, f);
        na = f;
    }
    if (b_cut) {
        float f = cut_fraction(b, a, cz);
        b = mix(b, a, f);
        db = mix(db, da, f);
        nb = 1.0 - f;
    }
    if (tb <= na || ta >= nb) {
        gl_Position = vec4(0.0, 0.0, 2.0, 1.0);          // the part drawn is behind: outside
        v_across = 0.0;
        v_along = 0.0;
        v_w = 1.0;
        return;
    }
    vec2 sa = screen_of(a);
    vec2 sb = screen_of(b);
    vec2 d = sb - sa;
    float len = length(d);
    vec2 dir = len > MIN_SCREEN_LENGTH ? d / len : vec2(1.0, 0.0);
    vec2 normal = vec2(-dir.y, dir.x);
    float half_width = 0.5 * draw.style.x + 1.0;          // + 1 pixel for anti-aliasing
    bool at_start = corner.x < 0.5;
    float side = corner.y;
    float end_sign = corner.x * 2.0 - 1.0;
    vec4 p = at_start ? a : b;
    vec2 sp = at_start ? sa : sb;
    // Cut inside by the measure range: this end moves along the segment to the cut.
    bool moved = at_start ? ta > na : tb < nb;
    if (moved) {
        p = mix(a0, b0, at_start ? ta : tb);
        sp = screen_of(p);
    }

    // A square end, half a width beyond the point (flat at a seam) ...
    bool seam = !moved && (at_start ? prev_start_high.x > SEAM : next_start_high.x > SEAM);
    vec2 offset = normal * (side * half_width) + dir * (seam ? 0.0 : end_sign * half_width);
    // ... or a mitre with the neighbour that shares this point.
    bool joined = at_start
        ? (!a_cut && start_inside && all(equal(prev_end_high, start_high))
           && all(equal(prev_end_low, start_low)))
        : (!b_cut && end_inside && all(equal(next_start_high, end_high))
           && all(equal(next_start_low, end_low)));
    if (joined && len > MIN_SCREEN_LENGTH) {
        // The neighbour's far end, clipped exactly as the neighbour clips it itself.
        vec4 other = at_start ? view_of(prev_start_high, prev_start_low)
                              : view_of(next_end_high, next_end_low);
        if (other.z > cz)
            other = mix(other, p, cut_fraction(other, p, cz));
        vec2 so = screen_of(other);
        vec2 od = at_start ? sp - so : so - sp;           // in the order of the line
        float olen = length(od);
        if (olen > MIN_SCREEN_LENGTH) {
            vec2 d_in = at_start ? od / olen : dir;
            vec2 d_out = at_start ? dir : od / olen;
            // m: the sum of the two normals. The mitre corner lies along m, half a width
            // from both segments' centre lines: offset = m * 2 * half_width / |m|^2.
            vec2 m = vec2(-d_in.y, d_in.x) + vec2(-d_out.y, d_out.x);
            float mm = dot(m, m);
            if (mm > 4.0 / (MITRE_LIMIT * MITRE_LIMIT))
                offset = m * (2.0 * side * half_width / mm);
        }
    }

    // The corner's ray from the eye, through its pixel.
    vec4 c = draw.projection * p;
    vec2 ndc = c.xy / c.w + offset / (0.5 * frame.viewport.xy);
    vec3 ray = vec3(ndc.x / draw.projection[0][0], ndc.y / draw.projection[1][1], -1.0);
    vec3 v = ray * -p.z;                                  // at the depth of the point
    if (draw.earth.w > 0.5) {
        // A line on the ground: put the corner where its ray meets the ground plane
        // through the line point. The quad then lies on the ground, at the ground's
        // depth, so no part of it hides under the surface at grazing angles.
        vec3 up = normalize(p.xyz - draw.earth.xyz);
        float facing = dot(ray, up);
        float t = facing < -1e-6 ? dot(p.xyz, up) / facing : -1.0;
        if (t > 0.0 && t < 4.0 * length(p.xyz))
            v = ray * t;
    }
    // Towards the eye in depth only: the screen position does not change.
    v *= 1.0 - draw.extra.x;
    vec4 position = draw.projection * vec4(v, 1.0);
    gl_Position = position;

    // Both are affine on the screen, so the four corners give exact values inside.
    // Dashes: the phase at the start comes from the distance along the line; within the
    // segment the pattern advances by its length on the screen, so dashes keep their
    // size in pixels (and their places on a segment cut by the measure range).
    float phase = da * draw.style.w;
    float along_p = moved ? phase + dot(sp - sa, dir) : (at_start ? phase : phase + len);
    float along = along_p + dot(offset, dir);
    v_across = side * half_width * position.w;
    v_along = along * position.w;
    v_w = position.w;
}
