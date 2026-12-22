#version 450
// The fragment shader of vkclipcache.c: writes a depth beyond the viewport's
// range, which depth clamping has to bring back. vkclipcache.frag.h is its
// SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkclipcache_frag -o vkclipcache.frag.h vkclipcache.frag

void main()
{
    gl_FragDepth = 0.9;
}
