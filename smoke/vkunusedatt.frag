#version 450
// The draws of smoke/vkunusedatt.c: another red for each color attachment, and
// the alpha of the push constant's color. vkunusedatt.frag.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkunusedatt_frag -o vkunusedatt.frag.h vkunusedatt.frag
layout(push_constant) uniform Push
{
    vec4 color;
    float z;
} p;

layout(location = 0) out vec4 o0;
layout(location = 1) out vec4 o1;
layout(location = 2) out vec4 o2;

void main()
{
    o0 = vec4(0.3, 0.0, 0.0, p.color.a);
    o1 = vec4(0.5, 0.0, 0.0, p.color.a);
    o2 = vec4(0.7, 0.0, 0.0, p.color.a);
}
