#version 450
// The vertex shader of vkclipcache.c: a triangle that covers the viewport at
// the depth the push constant gives. vkclipcache.vert.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkclipcache_vert -o vkclipcache.vert.h vkclipcache.vert

layout(push_constant) uniform Push {
    float depth;
} push;

void main()
{
    vec2 corner = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);

    gl_Position = vec4(corner * 2.0 - 1.0, push.depth, 1.0);
}
