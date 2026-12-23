#version 460
#extension GL_ARB_shader_viewport_layer_array : require

// The vertex shader of smoke/vkdepthbias.c. Triangles cover the target, lines
// and points the pixel the check reads. vkdepthbias.vert.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkdepthbias_vert -o vkdepthbias.vert.h vkdepthbias.vert

layout(push_constant) uniform Push
{
    float z;     // the depth in the middle of the target
    float slope; // what it changes by to the right edge
    float w;
    int viewport;
    int triangle;
} pc;

void main()
{
    vec2 corner = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2) * 2.0 - 1.0;
    vec2 at = pc.triangle != 0 ? corner : vec2(0.125 + gl_VertexIndex * 0.5, 0.125);

    gl_Position = vec4(at, pc.z + pc.slope * at.x, 1.0) * pc.w;
    gl_PointSize = 1.0;
    gl_ViewportIndex = pc.viewport;
}
