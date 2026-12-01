#version 450
// The draws of smoke/vksplit.c: the color the push constant gives.
// vksplit.frag.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vksplit_frag -o vksplit.frag.h vksplit.frag
layout(push_constant) uniform Push
{
    vec4 color;
    float z;
} p;

layout(location = 0) out vec4 o;

void main()
{
    o = p.color;
}
