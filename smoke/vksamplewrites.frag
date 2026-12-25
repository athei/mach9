#version 450
#extension GL_EXT_demote_to_helper_invocation : require
#extension GL_EXT_spirv_intrinsics : require
// The fragment shaders of smoke/vksamplewrites.c, which says what each case
// checks. With SAMPLES the shader uses the sample and runs once for each.
// vksamplewrites.frag.h and vksamplewrites-samples.frag.h are the SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vksamplewrites_frag -o vksamplewrites.frag.h vksamplewrites.frag
// glslangValidator -V --target-env vulkan1.3 -DSAMPLES --vn vksamplewrites_samples_frag -o vksamplewrites-samples.frag.h vksamplewrites.frag
#define SIDE 64
#define TURNS 4096
#define OWN_TURNS 256
layout(constant_id = 0) const uint KIND = 0;
const uint STORE = 0, COHERENT = 1, DISCARD = 2, DEMOTED = 3, EXCHANGE = 4, VIEW = 5;
#define ALIASED spirv_decorate(20)

layout(binding = 0, r32ui) uniform uimage2D texels;
ALIASED layout(binding = 1, r32ui) coherent uniform uimage2D coherent_texels;
ALIASED layout(binding = 3, r32ui) coherent readonly uniform uimage2D view;
layout(binding = 2) buffer State
{
    uint old;
    uint gave_up;
    uint runs[SIDE * SIDE];
};
layout(location = 0) out uint color;

void main()
{
    ivec2 at = ivec2(gl_FragCoord.xy);
    color = 1;
#ifdef SAMPLES
    bool waits = at.x / 8 == 2 && at.y / 8 == 2;
    if (KIND == VIEW && waits)
    {
        uint turns = 0, was = imageAtomicAdd(coherent_texels, at, 1);
        while (imageLoad(view, at).x <= was && ++turns < TURNS) {}
        if (turns == TURNS) atomicAdd(gave_up, 1);
    }
    // One texel for all: Metal keeps a load whose coordinate depends on the
    // sample, as gl_FragCoord does here.
    if (KIND == EXCHANGE && waits)
    {
        uint turns = 0, held, found;
        do
        {
            held = imageLoad(texels, ivec2(0)).x;
            found = imageAtomicCompSwap(texels, ivec2(0), held, held + 1);
        } while (found != held && ++turns < TURNS);
        if (found != held) atomicAdd(gave_up, 1);
    }
    color += gl_SampleID;
#else
    if (KIND == STORE)
    {
        imageStore(texels, at, uvec4(1));
        memoryBarrierImage();
        if (imageLoad(texels, at).x != 1) atomicAdd(old, 1);
    }
    if (KIND == COHERENT)
    {
        imageStore(coherent_texels, at, uvec4(1));
        memoryBarrierImage();
        if (imageLoad(coherent_texels, at).x != 1) atomicAdd(old, 1);
    }
    float covered = float(gl_SampleMaskIn[0] == 15);
    if ((KIND == DISCARD || KIND == DEMOTED) && at.x % 3 == 0) demote;
    if (KIND == DEMOTED)
    {
        uint turns = 0, held, found;
        do
        {
            held = imageLoad(texels, at).x;
            found = imageAtomicCompSwap(texels, at, held, held + 1);
        } while (found != held && ++turns < OWN_TURNS);
        // A demoted pixel cannot write, so the one beside it in the quad does.
        // Only if all samples of both are covered: elsewhere one of them can be
        // a helper in the run of a sample, and its loop does not end (#618).
        float apart = abs(dFdxFine(float(turns)));
        bool both = covered == 1.0 && dFdxFine(covered) == 0.0;
        if (both && apart > float(OWN_TURNS / 2)) atomicAdd(gave_up, 1);
        color += found;
    }
#endif
    atomicAdd(runs[at.y * SIDE + at.x], 1);
}
