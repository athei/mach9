#version 450
// The vertex shader of smoke/vkmsaspectcopy.c: one triangle over the whole
// layer. vkmsaspectcopy.vert.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkmsaspectcopy_vert -o vkmsaspectcopy.vert.h vkmsaspectcopy.vert

void main()
{
    gl_Position = vec4(gl_VertexIndex == 1 ? 3.0 : -1.0, gl_VertexIndex == 2 ? 3.0 : -1.0, 0.0, 1.0);
}
