#version 440
// Clears depth inside a pass, between two depth slices (GlobeDepth.DEPTH_CLEAR). QRhi
// has no clear command inside a pass, so a full-screen triangle is drawn at the far
// depth, with the depth test set to "always", depth writes on and colour writes off.
// No vertex buffer: the three corners come from the vertex index.

void main()
{
    vec2 p = vec2(float((gl_VertexIndex & 1) * 4 - 1), float((gl_VertexIndex & 2) * 2 - 1));
    gl_Position = vec4(p, 1.0, 1.0);
}
