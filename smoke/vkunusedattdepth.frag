#version 450
#extension GL_EXT_buffer_reference : require
// The depth-write case of smoke/vkunusedatt.c: counts its invocations, drops
// the left half and writes a depth. vkunusedattdepth.frag.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkunusedattdepth_frag -o vkunusedattdepth.frag.h vkunusedattdepth.frag
layout(buffer_reference, std430, buffer_reference_align = 4) buffer Counter
{
    uint invocations;
};

layout(push_constant) uniform Push
{
    vec4 color;
    float z;
    layout(offset = 24) Counter counter;
} p;

layout(location = 0) out vec4 o0;

void main()
{
    atomicAdd(p.counter.invocations, 1u);
    if (gl_FragCoord.x < 8.0)
        discard;
    gl_FragDepth = 0.9;
    o0 = vec4(0.3, 0.0, 0.0, p.color.a);
}
