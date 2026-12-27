#version 450
// The vertex shader of smoke/vksamplewrites.c: a triangle that lies inside the
// target. Metal cuts a larger one at the edge and runs the pixels on the cut
// twice. Its depth is for the cases with a depth test, and w for the one that
// checks FragCoord: powers of 2, so that they change no bit of the rest.
// vksamplewrites.vert.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vksamplewrites_vert -o vksamplewrites.vert.h vksamplewrites.vert
void main()
{
    const vec3 corners[3] =
        vec3[](vec3(-0.95, -0.9, 0.1), vec3(0.9, -0.85, 0.9), vec3(-0.85, 0.95, 0.5));
    gl_Position = vec4(corners[gl_VertexIndex], 1.0) * float(1 << gl_VertexIndex);
}
