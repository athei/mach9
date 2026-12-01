#version 450
// The draws of the depth-sampled-split scenario of smoke/vksplit.c: writes the
// depth that the texture holds at this fragment into the red channel of a
// 32-bit float color target, unchanged. vksplit_sample.frag.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vksplit_sample_frag -o vksplit_sample.frag.h vksplit_sample.frag
layout(set = 0, binding = 0) uniform sampler2D depth_texture;

layout(location = 0) out vec4 o;

void main()
{
    o = vec4(texelFetch(depth_texture, ivec2(gl_FragCoord.xy), 0).r, 0.0, 0.0, 1.0);
}
