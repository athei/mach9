#version 450
// The fragment shaders of the color cases of smoke/vksamplewrites.c. They run once
// for a sample. Each run writes red and the green of the clear, and counts itself and
// stores to its texel unless it discards. With EARLY the depth test is ahead of the
// shader. With PLAIN it has no discard, also none for another KIND. With COVERS it
// writes no memory and returns a coverage of all samples. With OWN it returns one
// without a sample, which depends on the pixel, and only the runs of the others count
// themselves and store. With PIXELS too it writes no memory and runs once for a pixel,
// with ALL too the runs it leaves out count themselves and store as well.
// The headers are the SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vksamplewrites_masked_frag -o vksamplewrites-masked.frag.h vksamplewrites-masked.frag
// glslangValidator -V --target-env vulkan1.3 -DEARLY --vn vksamplewrites_masked_early_frag -o vksamplewrites-masked-early.frag.h vksamplewrites-masked.frag
// glslangValidator -V --target-env vulkan1.3 -DEARLY -DPLAIN --vn vksamplewrites_masked_plain_frag -o vksamplewrites-masked-plain.frag.h vksamplewrites-masked.frag
// glslangValidator -V --target-env vulkan1.3 -DEARLY -DCOVERS --vn vksamplewrites_masked_covers_frag -o vksamplewrites-masked-covers.frag.h vksamplewrites-masked.frag
// glslangValidator -V --target-env vulkan1.3 -DEARLY -DOWN --vn vksamplewrites_masked_own_frag -o vksamplewrites-masked-own.frag.h vksamplewrites-masked.frag
// glslangValidator -V --target-env vulkan1.3 -DEARLY -DOWN -DPIXELS --vn vksamplewrites_masked_pixels_frag -o vksamplewrites-masked-pixels.frag.h vksamplewrites-masked.frag
// glslangValidator -V --target-env vulkan1.3 -DEARLY -DOWN -DALL --vn vksamplewrites_masked_all_frag -o vksamplewrites-masked-all.frag.h vksamplewrites-masked.frag
#define SIDE 64
#ifdef EARLY
layout(early_fragment_tests) in;
#endif
layout(constant_id = 0) const uint KIND = 0;
const uint DISCARD = 2; // as in vksamplewrites.frag
layout(binding = 0, r32ui) uniform uimage2D texels;
layout(binding = 2) buffer State
{
    uint old;
    uint gave_up;
    uint pairs;
    uint votes;
    uint runs[SIDE * SIDE];
};
layout(location = 0) out vec4 color;

void main()
{
    ivec2 at = ivec2(gl_FragCoord.xy);
#ifdef PIXELS
    color = vec4(1.0);
#else
    color = vec4(1.0, 1.0, float(gl_SampleID), 1.0);
#endif
#ifdef OWN
    const int own = at.x % 8 == 0 ? 0xe : 0xd;
    gl_SampleMask[0] = own;
#endif
#ifdef COVERS
    gl_SampleMask[0] = ~0;
#elif defined(PIXELS)
    if (old == 1) discard; // never, which the compiler cannot know
#else
#ifndef PLAIN
    if (KIND == DISCARD && at.x % 3 == 0) discard;
#endif
#ifdef ALL
    if (old == 1) discard; // never, as above
#elif defined(OWN)
    if ((own >> gl_SampleID & 1) == 0) return;
#endif
    atomicAdd(runs[at.y * SIDE + at.x], 1);
    imageStore(texels, at, uvec4(1));
#endif
}
