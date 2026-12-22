#version 450
// The draws of the push scenarios of smoke/vksplit.c: writes the texel that
// all four pushed textures hold at this fragment into the red channel of a
// 32-bit float color target, or -1 where one differs. Blits and resolves of
// KosmicKrisp push some of the first four bindings of set 0.
// vksplit_push.frag.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vksplit_push_frag -o vksplit_push.frag.h vksplit_push.frag
layout(set = 0, binding = 0) uniform sampler2D textures[4];

layout(location = 0) out vec4 o;

void main()
{
    ivec2 texel = ivec2(gl_FragCoord.xy);
    vec4 values = vec4(texelFetch(textures[0], texel, 0).r, texelFetch(textures[1], texel, 0).r,
                       texelFetch(textures[2], texel, 0).r, texelFetch(textures[3], texel, 0).r);

    o = vec4(values == values.xxxx ? values.x : -1.0, 0.0, 0.0, 1.0);
}
