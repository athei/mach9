#version 450
#extension GL_EXT_demote_to_helper_invocation : require
// The fragment shader of smoke/vktexelorder.c: RETURN of vktexelorder.comp with
// a demote, which is what a D3D shader's discard is. The atomic runs in the
// shader but does nothing.
// vktexelorder.frag.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vktexelorder_frag -o vktexelorder.frag.h vktexelorder.frag
layout(set = 0, binding = 3, r32ui) uniform uimage2D images[3];

layout(push_constant) uniform Push
{
    uint zero;
    uint one;
} pc;

void main()
{
    ivec2 at = ivec2(gl_FragCoord.xy);

    for (uint i = 0; i <= pc.one; i++) {
        imageStore(images[pc.one * 2], at + ivec2(0, i * pc.zero), uvec4(2u));
        if (pc.one != 0)
            demote;
        imageAtomicAdd(images[pc.one * 2], at, 5u);
    }
}
