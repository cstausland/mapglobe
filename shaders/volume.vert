#version 440
// Pipeline volume: a 3D grid of values seen as a cloud (globe_grids3d). A rectangle round
// the volume on the screen, a triangle strip of four corners from the vertex index; the
// fragment stage marches each pixel's ray through the volume (volume.frag). The Draw block
// is volume.frag's.

layout(location = 0) out vec2 v_clip;     // the pixel's clip-space x and y

layout(std140, binding = 1) uniform Draw {
    vec4 rect;        // the rectangle drawn, in the device's clip space: x0, y0, x1, y1
    vec4 eye;
    vec4 centre;
    vec4 axis_x;
    vec4 axis_y;
    vec4 axis_z;
    vec4 cell;
    vec4 frame;
    vec4 size;
    vec4 vertical;
    vec4 depth;
    vec4 options;
    vec4 reserved0;
    vec4 reserved1;
    vec4 reserved2;
    vec4 reserved3;
} draw;

void main()
{
    vec2 corner = vec2(float(gl_VertexIndex & 1), float((gl_VertexIndex >> 1) & 1));
    vec2 p = mix(draw.rect.xy, draw.rect.zw, corner);
    v_clip = p;
    gl_Position = vec4(p, 0.5, 1.0);
}
