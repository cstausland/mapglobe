#version 440
// Pipeline range: the range image's distances (range.frag), one slice at a time, as a
// full-screen triangle from the vertex index (as the sky's), without depth test or writes.

layout(location = 0) out vec2 v_clip;     // the pixel's clip-space x and y

void main()
{
    vec2 p = vec2(float((gl_VertexIndex & 1) * 4 - 1), float((gl_VertexIndex & 2) * 2 - 1));
    v_clip = p;
    gl_Position = vec4(p, 0.5, 1.0);
}
