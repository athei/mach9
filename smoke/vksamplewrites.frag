#version 450
#extension GL_EXT_demote_to_helper_invocation : require
#extension GL_EXT_spirv_intrinsics : require
// The fragment shaders of smoke/vksamplewrites.c, which says what each case
// checks. With SAMPLES the shader uses the sample and runs once for each. With
// ATOMIC64 it does 64-bit atomics on two words, with SUBGROUPS subgroup
// operations. With WAITS it has the loops of WAIT without the sample. With EARLY the
// depth test is ahead of the shader. The headers are the SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vksamplewrites_frag -o vksamplewrites.frag.h vksamplewrites.frag
// glslangValidator -V --target-env vulkan1.3 -DSAMPLES --vn vksamplewrites_samples_frag -o vksamplewrites-samples.frag.h vksamplewrites.frag
// glslangValidator -V --target-env vulkan1.3 -DATOMIC64 --vn vksamplewrites_atomic64_frag -o vksamplewrites-atomic64.frag.h vksamplewrites.frag
// glslangValidator -V --target-env vulkan1.3 -DATOMIC64 -DSAMPLES --vn vksamplewrites_atomic64_samples_frag -o vksamplewrites-atomic64-samples.frag.h vksamplewrites.frag
// glslangValidator -V --target-env vulkan1.3 -DSUBGROUPS --vn vksamplewrites_subgroups_frag -o vksamplewrites-subgroups.frag.h vksamplewrites.frag
// glslangValidator -V --target-env vulkan1.3 -DSUBGROUPS -DEARLY --vn vksamplewrites_subgroups_early_frag -o vksamplewrites-subgroups-early.frag.h vksamplewrites.frag
// glslangValidator -V --target-env vulkan1.3 -DWAITS --vn vksamplewrites_waits_frag -o vksamplewrites-waits.frag.h vksamplewrites.frag
#ifdef ATOMIC64
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
#extension GL_EXT_shader_atomic_int64 : require
#endif
#ifdef SUBGROUPS
#extension GL_KHR_shader_subgroup_arithmetic : require
#extension GL_KHR_shader_subgroup_ballot : require
#extension GL_KHR_shader_subgroup_vote : require
#endif
#define SIDE 64
#define TURNS 4096
#define OWN_TURNS 256
layout(constant_id = 0) const uint KIND = 0;
const uint STORE = 0, COHERENT = 1, DISCARD = 2, DEMOTED = 3, EXCHANGE = 4, VIEW = 5,
           RETRY = 6, RETRY_BUFFER = 7, QUIET = 8, WAIT = 9;
#define ALIASED spirv_decorate(20)
#ifdef EARLY
layout(early_fragment_tests) in;
#endif

layout(binding = 0, r32ui) uniform uimage2D texels;
ALIASED layout(binding = 1, r32ui) coherent uniform uimage2D coherent_texels;
ALIASED layout(binding = 3, r32ui) coherent readonly uniform uimage2D view;
layout(binding = 2) buffer State
{
    uint old;
    uint gave_up;
    uint pairs;
    uint votes;
    uint runs[SIDE * SIDE];
    uint words[SIDE * SIDE];
    uint threads[4];
#ifdef ATOMIC64
    uint64_t added, swapped;
    uint swaps;
    uint found[SIDE * SIDE * 4];
#endif
};
layout(location = 0) out uint color;

// Counts the loops that did not end, also of the pixels that only help their
// neighbours: those cannot write, so the pixel beside them does.
void check_turns(uint turns)
{
    vec2 apart = abs(vec2(dFdxFine(float(turns)), dFdyFine(float(turns))));
    float mask = float(gl_SampleMaskIn[0]);
    if (dFdxFine(mask) != 0.0 || dFdyFine(mask) != 0.0) atomicAdd(pairs, 1);
    if (turns == OWN_TURNS || max(apart.x, apart.y) > float(OWN_TURNS / 2)) atomicAdd(gave_up, 1);
}

void main()
{
    ivec2 at = ivec2(gl_FragCoord.xy);
    color = 1;
#if !defined(ATOMIC64) && !defined(SUBGROUPS)
    // A loop of its own for each kind: KosmicKrisp looks at all of them before it
    // drops those of the other kinds.
    if (KIND == RETRY)
    {
        uint turns = 0, held, found;
        do
        {
            held = imageLoad(texels, at).x;
            found = imageAtomicCompSwap(texels, at, held, held + 1);
        } while (found != held && ++turns < OWN_TURNS);
        check_turns(turns);
        color += found;
    }
    if (KIND == RETRY_BUFFER)
    {
        uint turns = 0, held, found, i = at.y * SIDE + at.x;
        do
        {
            held = words[i];
            found = atomicCompSwap(words[i], held, held + 1);
        } while (found != held && ++turns < OWN_TURNS);
        check_turns(turns);
        color += found;
    }
#if defined(SAMPLES) || defined(WAITS)
    // Not in the shader of the other kinds without the sample: KosmicKrisp runs
    // one that may wait for its own write once for each sample, for all kinds.
    if (KIND == WAIT)
    {
        // The texel has 5: each loop ends in the first or second turn.
        uint same = 0, zero = 0, taken = 0;
        while (imageAtomicCompSwap(texels, at, 1, 1) == 1 && ++same < OWN_TURNS) {}
        while (imageAtomicCompSwap(texels, at, 0, 0) == 0 && ++zero < OWN_TURNS) {}
        while (imageAtomicCompSwap(texels, at, 5, 6) == 5 && ++taken < OWN_TURNS) {}
        check_turns(max(max(same, zero), taken));
        color += taken;
    }
#endif
#endif
#ifdef SUBGROUPS
    if (!gl_HelperInvocation)
    {
        uint thread = gl_SubgroupInvocationID, first = subgroupBroadcastFirst(thread);
        uint added = subgroupAdd(1), balloted = subgroupBallotBitCount(subgroupBallot(true));
        uint scanned = subgroupMax(subgroupExclusiveAdd(1)) + 1;
        uvec2 both = subgroupAdd(uvec2(1, 2));
        if (thread == first)
        {
            atomicAdd(threads[0], added);
            atomicAdd(threads[1], balloted);
            atomicAdd(threads[2], scanned);
            atomicAdd(threads[3], 1);
        }
        // Metal keeps the operand with the sample in the run of the sample.
        bool has_zero = (subgroupOr(uint(thread == 0) | gl_SampleID << 8) & 1) != 0;
        if (subgroupAny(thread == 0) != has_zero || subgroupAll(thread != 0) == has_zero)
            atomicAdd(votes, 1);
        if (both != uvec2(added, 2 * added)) atomicAdd(votes, 1);
    }
#elif defined(ATOMIC64)
    atomicAdd(found[min(uint(atomicAdd(added, 1ul)), SIDE * SIDE * 4 - 1)], 1);
    uint64_t held = swapped;
    if (atomicCompSwap(swapped, held, held + 1ul) == held) atomicAdd(swaps, 1);
#ifdef SAMPLES
    color += gl_SampleID;
#endif
#elif defined(SAMPLES)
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
        if (abs(dFdxFine(float(turns))) > float(OWN_TURNS / 2)) atomicAdd(gave_up, 1);
        color += found;
    }
#endif
    if (KIND != QUIET) atomicAdd(runs[at.y * SIDE + at.x], 1);
}
