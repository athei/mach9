#version 450
// The vertex shader of smoke/vksamplewrites.c: a triangle that lies inside the
// target. Metal cuts a larger one at the edge and runs the pixels on the cut
// twice. vksamplewrites.vert.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vksamplewrites_vert -o vksamplewrites.vert.h vksamplewrites.vert
void main()
{
    const vec2 corners[3] = vec2[](vec2(-0.95, -0.9), vec2(0.9, -0.85), vec2(-0.85, 0.95));
    gl_Position = vec4(corners[gl_VertexIndex], 0.0, 1.0);
}
