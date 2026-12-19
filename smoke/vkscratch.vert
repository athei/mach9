#version 450
// The vertex shader of the draw case of smoke/vkscratch.c: three vertices
// that cover the whole target. vkscratch.vert.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkscratch_vert -o vkscratch.vert.h vkscratch.vert
void main()
{
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
