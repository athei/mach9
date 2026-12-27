#version 450
// The fragment shaders of the counted cases of smoke/vksamplewrites.c. They run
// once for a pixel and write a color that can be blended. With WRITES the shader
// counts its runs itself, after the depth test. With SAMPLED too it runs once for
// a sample. The headers are the SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vksamplewrites_counted_frag -o vksamplewrites-counted.frag.h vksamplewrites-counted.frag
// glslangValidator -V --target-env vulkan1.3 -DWRITES --vn vksamplewrites_counted_writes_frag -o vksamplewrites-counted-writes.frag.h vksamplewrites-counted.frag
// glslangValidator -V --target-env vulkan1.3 -DWRITES -DSAMPLED --vn vksamplewrites_position_frag -o vksamplewrites-position.frag.h vksamplewrites-counted.frag
#define SIDE 64

#ifdef WRITES
layout(early_fragment_tests) in;
layout(binding = 2) buffer State
{
    uint old;
    uint gave_up;
    uint off_place;
    uint votes;
    uint runs[SIDE * SIDE];
};
#endif
layout(location = 0) out vec4 color;

#ifdef SAMPLED
// z and 1 / w of the triangle of vksamplewrites.vert at a place on the target.
vec2 plane(vec2 at)
{
    const vec2 a = vec2(0.025, 0.05) * SIDE, b = vec2(0.95, 0.075) * SIDE, c = vec2(0.075, 0.975) * SIDE;
    const mat2 edges = inverse(mat2(b - a, c - a));
    const vec2 to = edges * (at - a);
    return vec2(0.1, 1.0) + to.x * vec2(0.8, -0.5) + to.y * vec2(0.4, -0.75);
}
#endif

void main()
{
    color = vec4(0.5);
#ifdef WRITES
    ivec2 at = ivec2(gl_FragCoord.xy);
    atomicAdd(runs[at.y * SIDE + at.x], 1);
#ifdef SAMPLED
    const vec2 off = abs(gl_FragCoord.zw - plane(at + gl_SamplePosition));
    if (fract(gl_FragCoord.xy) != gl_SamplePosition || max(off.x, off.y) > 0.0005) atomicAdd(off_place, 1);
#else
    if (fract(gl_FragCoord.xy) != vec2(0.5)) atomicAdd(off_place, 1);
#endif
#endif
}
