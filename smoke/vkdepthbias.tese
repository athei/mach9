#version 460

// The tessellation evaluation shader of smoke/vkdepthbias.c: the triangle of
// the patch, or with LINES a line through the pixel the check reads.
// vkdepthbias.tese.h and vkdepthbias-lines.tese.h are its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkdepthbias_tese -o vkdepthbias.tese.h vkdepthbias.tese
// glslangValidator -V --target-env vulkan1.3 -DLINES --vn vkdepthbias_lines_tese -o vkdepthbias-lines.tese.h vkdepthbias.tese

#ifdef LINES
layout(isolines) in;
#else
layout(triangles) in;
#endif

void main()
{
#ifdef LINES
    vec4 at = gl_in[0].gl_Position;

    gl_Position = vec4((gl_TessCoord.x * 2.0 - 1.0) * at.w, 0.125 * at.w, at.zw);
#else
    gl_Position = gl_TessCoord.x * gl_in[0].gl_Position + gl_TessCoord.y * gl_in[1].gl_Position +
                  gl_TessCoord.z * gl_in[2].gl_Position;
#endif
}
