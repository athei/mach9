#version 460
// The fragment shader of smoke/vkpassscissors.c: the number of the draw.
// vkpassscissors.frag.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkpassscissors_frag -o vkpassscissors.frag.h vkpassscissors.frag
layout(push_constant) uniform Draw
{
    float depth;
    float number;
};
layout(location = 0) out float color;

void main()
{
    color = number;
}
