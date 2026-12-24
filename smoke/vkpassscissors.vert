#version 460
// The vertex shader of smoke/vkpassscissors.c: a triangle over the viewport at
// a depth. vkpassscissors.vert.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkpassscissors_vert -o vkpassscissors.vert.h vkpassscissors.vert
layout(push_constant) uniform Draw
{
    float depth;
    float number;
};

void main()
{
    vec2 corner = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);

    gl_Position = vec4(corner * 2.0 - 1.0, depth, 1.0);
}
