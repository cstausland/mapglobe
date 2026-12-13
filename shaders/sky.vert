#version 440
// Pipeline sky: the sky behind the globe, drawn first as a full-screen triangle, without
// depth test or writes: a gradient in the flat look, the air in the lit look (sky.frag).
// Everything it needs is in the Frame block.

layout(location = 0) out vec2 v_clip;     // the pixel's clip-space x and y

void main()
{
    vec2 p = vec2(float((gl_VertexIndex & 1) * 4 - 1), float((gl_VertexIndex & 2) * 2 - 1));
    v_clip = p;
    gl_Position = vec4(p, 0.5, 1.0);
}
