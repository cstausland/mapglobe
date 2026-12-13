#version 440
// Pipeline stars, fragment stage: a disc with a soft edge one pixel wide, its
// light added to the sky (the blending adds the colour and keeps the target's alpha).

layout(location = 0) in vec2 v_offset;
layout(location = 1) in vec4 v_light;

layout(location = 0) out vec4 frag_color;

void main()
{
    float coverage = clamp(v_light.w + 0.5 - length(v_offset), 0.0, 1.0);
    frag_color = vec4(v_light.rgb * coverage, 0.0);
}
