// The sun's shadows: the cascades
// globe_shadows plans, drawn from the sun into one depth texture of 2 x 2 cascades, looked
// up as globe_shadows::map_point does. Included by surface.frag and mesh.frag.
//
// Light space has the sun's axes and the eye at its origin. A point is looked up in the
// first cascade whose stretch of view depths and square hold it, a little off its surface
// along the normal (against shadow acne), through nine taps of the comparison sampler (each
// filtered over four texels where the GPU does), and shadows fade out towards their end.

layout(binding = 4) uniform sampler2DShadow shadow_map;

layout(std140, binding = 5) uniform Shadow {
    vec4 settings;  // on (0/1), the map's rows from its bottom (0/1), cascades,
                    // 1 / the map's side in texels
    vec4 axis_x;    // light space's x axis (ECEF); w: the view depth shadows end at
    vec4 axis_y;    // its y axis; w: where they start to fade out
    vec4 axis_z;    // its z axis, towards the sun
    vec4 square[4]; // a cascade's centre (x, y, from the eye), 1 / half its side, the view
                    // depth it ends at
    vec4 depth[4];  // its z at depth 0, 1 / its z range, its texel (m)
    vec4 unused[4];
} shadow;

const float SHADOW_OFFSET = 1.5; // texels off the surface, along its normal

// How much of the sun's light reaches a point past what casts shadows, 0 to 1: relative,
// its position from the eye (ECEF); normal, its surface's (unit, ECEF); view_depth, its
// depth in the view. 1 where no cascade holds it.
float sun_shadow(vec3 relative, vec3 normal, float view_depth)
{
    if (shadow.settings.x < 0.5 || view_depth >= shadow.axis_x.w)
        return 1.0;
    int count = int(shadow.settings.z + 0.5);
    int k = 0;
    while (k < count - 1 && view_depth > shadow.square[k].w)
        k++;
    float texel_uv = shadow.settings.w;
    float margin = 1.0 - 12.0 * texel_uv; // three texels of a cascade from its edge
    for (; k < count; ++k) {
        vec3 p = relative + normal * (SHADOW_OFFSET * shadow.depth[k].z);
        vec3 q = vec3(dot(p, shadow.axis_x.xyz), dot(p, shadow.axis_y.xyz),
                      dot(p, shadow.axis_z.xyz));
        vec2 ndc = (q.xy - shadow.square[k].xy) * shadow.square[k].z;
        if (abs(ndc.x) > margin || abs(ndc.y) > margin)
            continue;
        float depth = (shadow.depth[k].x - q.z) * shadow.depth[k].y;
        vec2 from_bottom = vec2(float(k % 2), float(k / 2)) * 0.5 + (ndc * 0.5 + 0.5) * 0.5;
        vec2 uv = vec2(from_bottom.x,
                       shadow.settings.y > 0.5 ? from_bottom.y : 1.0 - from_bottom.y);
        float lit = 0.0;
        for (int j = -1; j <= 1; ++j) {
            for (int i = -1; i <= 1; ++i) {
                vec2 tap = uv + vec2(float(i), float(j)) * texel_uv;
                lit += textureLod(shadow_map, vec3(tap, depth), 0.0);
            }
        }
        float fade = clamp((view_depth - shadow.axis_y.w)
                           / max(shadow.axis_x.w - shadow.axis_y.w, 1e-3), 0.0, 1.0);
        return mix(lit / 9.0, 1.0, fade);
    }
    return 1.0;
}
