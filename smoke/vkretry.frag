#version 450
// The fragment shader of smoke/vkretry.m, under vkslowfs.vert. Each value of
// VALUE is a shader of its own for Metal. vkretry.frag.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkretry_frag -o vkretry.frag.h vkretry.frag
layout(constant_id = 0) const uint VALUE = 0;
layout(location = 0) out vec4 color;

void main()
{
    color = gl_FragCoord * float(VALUE);
}
