#version 460

// The geometry shader of smoke/vkdepthbias.c: the triangle it is given, or with
// LINES a line through the pixel the check reads. vkdepthbias.geom.h and
// vkdepthbias-lines.geom.h are its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkdepthbias_geom -o vkdepthbias.geom.h vkdepthbias.geom
// glslangValidator -V --target-env vulkan1.3 -DLINES --vn vkdepthbias_lines_geom -o vkdepthbias-lines.geom.h vkdepthbias.geom

layout(triangles) in;
#ifdef LINES
layout(line_strip, max_vertices = 2) out;
#else
layout(triangle_strip, max_vertices = 3) out;
#endif

void main()
{
#ifdef LINES
    vec4 at = gl_in[0].gl_Position;

    for (int i = 0; i < 2; i++)
    {
        gl_Position = vec4((i * 2.0 - 1.0) * at.w, 0.125 * at.w, at.zw);
        EmitVertex();
    }
#else
    for (int i = 0; i < 3; i++)
    {
        gl_Position = gl_in[i].gl_Position;
        EmitVertex();
    }
#endif
    EndPrimitive();
}
