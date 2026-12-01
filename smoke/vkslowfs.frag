#version 450
// The slow draw of smoke/vktimestamp.c and smoke/vkstatsfs.c: a dependent
// chain of multiply-adds per pixel, as long as the push constant says, so that
// the draw runs for a while. vkslowfs.frag.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkslowfs_frag -o vkslowfs.frag.h vkslowfs.frag
layout(location = 0) out vec4 color;

layout(push_constant) uniform Push
{
    uint iterations;
} pc;

void main()
{
    uint x = uint(gl_FragCoord.x) * 73856093u ^ uint(gl_FragCoord.y) * 19349663u;
    for (uint i = 0u; i < pc.iterations; i++)
        x = x * 1664525u + 1013904223u;
    color = vec4(float(x & 255u) / 255.0, 0.0, 0.0, 1.0);
}
