#version 450
// The draws of smoke/vksplit.c: a triangle that covers the framebuffer, at the
// depth the push constant gives. vksplit.vert.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vksplit_vert -o vksplit.vert.h vksplit.vert
layout(push_constant) uniform Push
{
    vec4 color;
    float z;
} p;

void main()
{
    vec2 uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(uv * 2.0 - 1.0, p.z, 1.0);
}
