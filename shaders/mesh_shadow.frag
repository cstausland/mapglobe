#version 440
// The meshes' shadow pipeline, fragment stage: depth only, as shadow.frag, but a measured
// part (the wall under a track) casts no shadow where it is not drawn (mesh.vert's v_cut).

layout(location = 5) in vec2 v_cut;

void main()
{
    if (min(v_cut.x, v_cut.y) < 0.0)
        discard;
}
