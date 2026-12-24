#version 450
// The slow depth draw of smoke/vkpassorder.c: writes the push constant's depth
// after a dependent chain of multiply-adds, as long as the push constant says.
// The chain counts in the depth times a push constant that is 0, so it has to
// run. vkpassorder.frag.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkpassorder_frag -o vkpassorder.frag.h vkpassorder.frag
layout(push_constant) uniform Push
{
    uint iterations;
    float depth;
    float zero;
} pc;

void main()
{
    uint x = uint(gl_FragCoord.x);
    for (uint i = 0u; i < pc.iterations; i++)
        x = x * 1664525u + 1013904223u;
    gl_FragDepth = pc.depth + pc.zero * float(x & 255u);
}
