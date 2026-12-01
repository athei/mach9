#version 450
// The vertex shader of vkslowfs.frag: one triangle that covers the whole
// framebuffer, each pixel exactly once. vkslowfs.vert.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkslowfs_vert -o vkslowfs.vert.h vkslowfs.vert
void main()
{
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
