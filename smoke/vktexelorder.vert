#version 450
// The vertex shader of smoke/vktexelorder.c: a triangle over the viewport.
// vktexelorder.vert.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vktexelorder_vert -o vktexelorder.vert.h vktexelorder.vert
void main()
{
    gl_Position = vec4(gl_VertexIndex == 1 ? 3.0 : -1.0, gl_VertexIndex == 2 ? 3.0 : -1.0, 0.0, 1.0);
}
