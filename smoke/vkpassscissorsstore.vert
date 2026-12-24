#version 460
#extension GL_EXT_buffer_reference : require
// The vertex shader of the stores in smoke/vkpassscissors.c: each vertex
// stores a value, after so many turns of a loop whose result is never 0, and
// its triangle is clipped. vkpassscissorsstore.vert.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkpassscissorsstore_vert -o vkpassscissorsstore.vert.h vkpassscissorsstore.vert
layout(buffer_reference, std430) writeonly buffer Values
{
    uint of_vertex[];
};
layout(push_constant) uniform Store
{
    layout(offset = 8) Values values;
    uint value;
    uint turns;
};

void main()
{
    uint x = gl_VertexIndex + 1;

    for (uint i = 0; i < turns; i++)
    {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
    }
    values.of_vertex[gl_VertexIndex] = x == 0 ? 0 : value;
    gl_Position = vec4(0.0, 0.0, 2.0, 1.0);
}
