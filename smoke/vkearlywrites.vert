#version 450
// The vertex shader of smoke/vkearlywrites.c: a triangle inside the target, at
// a depth of 0.5. vkearlywrites.vert.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkearlywrites_vert -o vkearlywrites.vert.h vkearlywrites.vert
void main()
{
    const vec2 corners[3] = vec2[](vec2(-0.95, -0.9), vec2(0.9, -0.85), vec2(-0.85, 0.95));
    gl_Position = vec4(corners[gl_VertexIndex], 0.5, 1.0);
}
