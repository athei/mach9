#version 450
#extension GL_ARB_shader_stencil_export : require
// The fragment shader of smoke/vkmsaspectcopy.c: the depth and the stencil
// that sample_depth and sample_stencil give each sample there.
// vkmsaspectcopy.frag.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkmsaspectcopy_frag -o vkmsaspectcopy.frag.h vkmsaspectcopy.frag

layout(push_constant) uniform Push
{
    uint image;
    uint layer;
} pc;

void main()
{
    uint texel = uint(gl_FragCoord.y) * 16u + uint(gl_FragCoord.x);
    uint sample_index = uint(gl_SampleID);

    gl_FragDepth = float(((pc.image * 2u + pc.layer) * 256u + texel) * 8u + sample_index) / 16384.0;
    gl_FragStencilRefARB =
        int((texel + pc.image * 128u + pc.layer * 72u + sample_index * 37u) & 255u);
}
