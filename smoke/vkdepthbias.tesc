#version 460

// The tessellation control shader of smoke/vkdepthbias.c: no subdivision.
// vkdepthbias.tesc.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkdepthbias_tesc -o vkdepthbias.tesc.h vkdepthbias.tesc

layout(vertices = 3) out;

void main()
{
    gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;
    gl_TessLevelOuter[0] = gl_TessLevelOuter[1] = gl_TessLevelOuter[2] = gl_TessLevelOuter[3] = 1.0;
    gl_TessLevelInner[0] = gl_TessLevelInner[1] = 1.0;
}
