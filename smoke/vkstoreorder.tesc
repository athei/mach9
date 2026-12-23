#version 450
// The tessellation control shader of smoke/vkstoreorder.c: patches that are not
// divided. vkstoreorder.tesc.h is its SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkstoreorder_tesc -o vkstoreorder.tesc.h vkstoreorder.tesc
layout(vertices = 1) out;

void main()
{
    gl_TessLevelOuter = float[4](1.0, 1.0, 1.0, 1.0);
    gl_TessLevelInner = float[2](1.0, 1.0);
}
