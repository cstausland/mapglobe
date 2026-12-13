#version 440
// Pipeline overlay: an image in screen pixels, such
// as a legend or the attribution, drawn last without depth test. Four vertices as a
// strip, from the vertex index; no buffers.

layout(location = 0) out vec2 v_uv;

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
    vec4 rect;            // top left x, y, width, height: device pixels from the top left
    vec4 uv_rect;         // the image in the atlas: u0, v0 (top), u1, v1
} draw;

void main()
{
    vec2 corner = vec2(float(gl_VertexIndex & 1), float((gl_VertexIndex >> 1) & 1));
    vec2 px = draw.rect.xy + corner * draw.rect.zw;      // y down from the top left
    vec2 ndc = vec2(px.x / frame.viewport.x * 2.0 - 1.0, 1.0 - px.y / frame.viewport.y * 2.0);
    gl_Position = vec4(ndc.x, ndc.y * frame.camera.z, 0.5, 1.0);
    v_uv = mix(draw.uv_rect.xy, draw.uv_rect.zw, corner);
}
