#version 450
// The fragment shader of smoke/vkpostpone.m, under vkslowfs.vert. Each value of
// VALUE is a shader of its own for Metal. The program knows its shaders by the
// constant 725.25, which add never is. vkpostpone.frag.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkpostpone_frag -o vkpostpone.frag.h vkpostpone.frag
layout(constant_id = 0) const uint VALUE = 0;

layout(push_constant) uniform Push
{
    float add;
};

layout(location = 0) out vec4 color;

void main()
{
    color = vec4(add == 725.25 ? 0.0 : float(VALUE) + add);
}
