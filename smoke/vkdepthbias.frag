#version 460

// The fragment shader of smoke/vkdepthbias.c that writes its depth.
// vkdepthbias.frag.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkdepthbias_frag -o vkdepthbias.frag.h vkdepthbias.frag

void main()
{
    gl_FragDepth = 0.375;
}
