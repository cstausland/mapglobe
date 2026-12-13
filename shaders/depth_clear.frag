#version 440
// See depth_clear.vert. Colour writes are off in the pipeline; the output is only there
// because the pass has a colour attachment.

layout(location = 0) out vec4 frag_color;

void main()
{
    frag_color = vec4(0.0);
}
