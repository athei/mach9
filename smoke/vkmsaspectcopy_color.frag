#version 450
// The fragment shader of the color cases of smoke/vkmsaspectcopy.c: the bits
// that color_bits gives each sample there.
// vkmsaspectcopy_color.frag.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkmsaspectcopy_color_frag -o vkmsaspectcopy_color.frag.h vkmsaspectcopy_color.frag

layout(push_constant) uniform Push
{
    uint first;
    uint width;
    uint shift;
    uint exponent;
} pc;

layout(location = 0) out uint bits;

void main()
{
    uint texel = uint(gl_FragCoord.y) * pc.width + uint(gl_FragCoord.x);
    uint n = (pc.first + texel) * 8u + uint(gl_SampleID);
    uint hash = ((n + 1u) * 0x9e3779b1u) >> pc.shift;

    if (n % 4u == 1u)
        hash |= pc.exponent;
    else if (n % 4u == 2u)
        hash &= ~pc.exponent;
    bits = hash;
}
