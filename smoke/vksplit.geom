#version 450
// The geometry shader draw of smoke/vksplit.c's unroll-after-geometry: each
// triangle as it comes, at depth 0.25. It changes the position, so
// KosmicKrisp cannot drop it as a pass-through and runs it in a compute pass
// whose output the draw reads from the geometry heap. vksplit.geom.h is its
// SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vksplit_geom -o vksplit.geom.h vksplit.geom
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;

void main()
{
    for (int i = 0; i < 3; i++)
    {
        gl_Position = vec4(gl_in[i].gl_Position.xy, 0.25, 1.0);
        EmitVertex();
    }
    EndPrimitive();
}
