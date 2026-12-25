#version 450
#extension GL_EXT_shader_image_load_formatted : require
// The fragment shaders of smoke/vkearlywrites.c, which says what it checks. The
// images it only writes have no format, as those of vkd3d-proton. With DISCARDS
// it discards half of the pixels. The headers are the SPIR-V:
// glslangValidator -V --target-env vulkan1.3 --vn vkearlywrites_frag -o vkearlywrites.frag.h vkearlywrites.frag
// glslangValidator -V --target-env vulkan1.3 -DDISCARDS --vn vkearlywrites_discards_frag -o vkearlywrites-discards.frag.h vkearlywrites.frag
#define SIDE 64
#define PART_LAYERS 2
layout(early_fragment_tests) in;
layout(binding = 0) writeonly uniform uimage2D texels;
layout(binding = 1) writeonly uniform uimage2D pairs;
layout(binding = 2) writeonly uniform image2D colors;
layout(binding = 3, r32ui) uniform uimage2D again;
layout(binding = 4) writeonly uniform uimage2DArray part;
layout(binding = 5) writeonly uniform uimageBuffer elements;
layout(binding = 6) buffer Runs { uint runs[SIDE * SIDE], loaded[SIDE * SIDE]; };
layout(binding = 7) writeonly uniform uimage2D no_image;
layout(binding = 8) writeonly uniform uimageBuffer no_elements;
layout(location = 0) out uint color;

void main()
{
    ivec2 at = ivec2(gl_FragCoord.xy);
    int index = at.y * SIDE + at.x;
#ifdef DISCARDS
    if (at.x % 2 == 1) discard;
#endif
    imageStore(texels, at, uvec4(index + 1));
    imageStore(pairs, at, uvec4(index + 1, ~index, 0, 0));
    imageStore(colors, at, vec4(1.0, 0.0, 1.0, 1.0));
    imageStore(elements, index, uvec4(index + 1));
    imageStore(part, ivec3(at, 0), uvec4(index + 1));
    // outside of the views, which must change nothing
    uvec4 outside = uvec4(0xdead);
    imageStore(texels, at + ivec2(SIDE, 0), outside);
    imageStore(texels, at + ivec2(0, SIDE), outside);
    imageStore(part, ivec3(at + ivec2(SIDE, 0), 0), outside);
    imageStore(part, ivec3(at + ivec2(0, SIDE), 0), outside);
    imageStore(part, ivec3(at, PART_LAYERS), outside);
    imageStore(elements, index + SIDE * SIDE, outside);
    imageStore(no_image, at, outside);
    imageStore(no_elements, index, outside);
    // the second load has to see the store, and the first must not
    uint before = imageLoad(again, at).x;
    imageStore(again, at, uvec4(index + 1));
    loaded[index] = before << 16 | imageLoad(again, at).x;
    atomicAdd(runs[index], 1);
    color = 1;
}
