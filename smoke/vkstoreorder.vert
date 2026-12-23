#version 450
// The vertex shader of the fragment cases of smoke/vkstoreorder.c: three
// vertices that cover the whole viewport. The tessellation cases do not use its
// position. vkstoreorder.vert.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkstoreorder_vert -o vkstoreorder.vert.h vkstoreorder.vert
void main()
{
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
