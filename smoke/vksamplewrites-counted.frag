#version 450
// The fragment shaders of the counted cases of smoke/vksamplewrites.c. They run
// once for a pixel and write a color that can be blended. With WRITES the shader
// counts its runs itself, after the depth test. The headers are the SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vksamplewrites_counted_frag -o vksamplewrites-counted.frag.h vksamplewrites-counted.frag
// glslangValidator -V --target-env vulkan1.3 -DWRITES --vn vksamplewrites_counted_writes_frag -o vksamplewrites-counted-writes.frag.h vksamplewrites-counted.frag
#define SIDE 64

#ifdef WRITES
layout(early_fragment_tests) in;
layout(binding = 2) buffer State
{
    uint old;
    uint gave_up;
    uint off_center;
    uint votes;
    uint runs[SIDE * SIDE];
};
#endif
layout(location = 0) out vec4 color;

void main()
{
    color = vec4(0.5);
#ifdef WRITES
    ivec2 at = ivec2(gl_FragCoord.xy);
    atomicAdd(runs[at.y * SIDE + at.x], 1);
    if (fract(gl_FragCoord.xy) != vec2(0.5)) atomicAdd(off_center, 1);
#endif
}
