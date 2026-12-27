#version 450
// The draws of smoke/vkmsstore.c: colors and a depth of its own for each
// sample. vkmsstore.frag.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkmsstore_frag -o vkmsstore.frag.h vkmsstore.frag
layout(location = 0) out vec4 half_float;
layout(location = 1) out vec4 unorm;
layout(location = 2) out uvec4 integer;

void main()
{
    bool odd = gl_SampleID % 2 != 0;
    vec2 u = (odd ? vec2(gl_FragCoord.y, 0.0) : vec2(0.0, gl_FragCoord.x)) / 80.0;

    half_float = vec4(u.x, u.y, u.x * 0.5, u.y * 0.5) * 0.2;
    unorm = vec4(u.y, u.x, u.y, u.x) * 0.2;
    integer = uvec4(u.x * 9000.0, u.y * 7000.0, u.x * 5000.0, u.y * 8000.0);
    gl_FragDepth = odd ? 0.6 : 0.2;
}
