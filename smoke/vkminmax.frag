#version 450
/* smoke/vkminmax.c: an implicit LOD of 1 and a bias, clamped to the last mip.
 * Each pixel samples a quarter texel off a texel's center. Made into
 * vkminmax.frag.h with:
 *   glslangValidator -V --target-env vulkan1.3 --vn vkminmax_frag -o smoke/vkminmax.frag.h smoke/vkminmax.frag */
layout(set = 0, binding = 0) uniform sampler2D plane;
layout(location = 0) out float color;

void main()
{
    color = texture(plane, gl_FragCoord.xy / 4.0 + 1.0 / 16.0, 0.25).x;
}
