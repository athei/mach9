// The shaders of storeorder.c, compiled with Microsoft's d3dcompiler_47:
// store for each CASE below 5 and above 10 as cs_5_0, count for CASE 4 and,
// for a typed buffer, 16 as cs_5_0, vertex_store for CASE 5 and 6 as vs_5_0,
// hull for 9 and domain_store for 7 and 10. The shaders beside those of a patch
// are of CASE 8, which stores nothing. hull is compiled as hs_5_0, domain_store
// as ds_5_0. Their code is in storeorder.hlsl.h.
//
// Each thread stores to its own column of 8 texels, at x, y + 256 * i, or to
// the first of them. zero is 0, which the compiler cannot tell. A texel holds
// 2 after the last store or atomic of its thread, except where the comment of
// a case says otherwise. In CASE 16 and 17 the texels are the elements of a
// typed buffer, 256 to a row.

#define COMPUTE (CASE < 5 || CASE > 10)
#if CASE == 16 || CASE == 17
RWBuffer<uint> image : register(u0);
Buffer<uint> source : register(t0);
#define AT(x, y) ((y) * 256 + (x))
#elif COMPUTE
RWTexture2D<uint> image : register(u0);
#else // u0 is the slot of the render target
RWTexture2D<uint> image : register(u1);
#endif
#if CASE != 16 && CASE != 17
Texture2D<uint> source : register(t0);
#define AT(x, y) uint2(x, y)
#endif
cbuffer Constants : register(b0) { uint zero; uint texels; uint stride; }

#if COMPUTE
RWStructuredBuffer<uint> wrong : register(u1);

[numthreads(8, 8, 1)] void store(uint3 id : SV_DispatchThreadID) {
  uint2 p = id.xy;
  uint i;
#if CASE == 0 // store-atomic: an atomic on the texel stored to
  image[p] = 1;
  InterlockedAdd(image[uint2(p.x, p.y + zero)], 1);
#elif CASE == 1 // loops: a loop over the texels of another
  for (i = 0; i < 8; i++) image[uint2(p.x, p.y + 256 * i)] = 1;
  for (i = 0; i < 8; i++) image[uint2(p.x, p.y + 256 * i)] = 2;
#elif CASE == 2 // after-loop: a vector set in a loop is read after it, and
                // each turn stores to the texel of the next one's first store
  uint4 at, base = p.xyyx;
  i = 0;
  [loop] while (true) {
    at = base ^ (uint4(128, 128, 5, 3) * i & uint4(128, 128, 511, 1023));
    image[uint2(at.x, at.y + 512 * i)] = 2;
    image[uint2((at.x + 128) & 255, ((at.y + 128) & 255) + 512 * i + 512)] = 1;
    if (++i >= 4 + zero) break;
  }
  // None of it is ever true. An operation of its own for each element keeps
  // the compiler from comparing the vector.
  if (at.y > 5000 || at.z == 4096 || (at.w & 4096)) InterlockedAdd(wrong[0], 1);
#elif CASE == 3 // apart: each store to a texel of its own
  for (i = 0; i < 8; i += 2) {
    image[uint2(p.x, p.y + 256 * i)] = 2;
    image[uint2(p.x, p.y + 256 * i + 256)] = 2;
  }
#elif CASE == 4 // once: a thread's only store
  image[p] = 2;
#elif CASE == 11 // atomic-store: a store to the texel of an atomic
  InterlockedAdd(image[p], 5);
  image[uint2(p.x, p.y + zero)] = 2;
#elif CASE == 12 // atomic-branch: the same with the atomic in a branch
  [branch] if (!zero) InterlockedAdd(image[p], 5);
  image[uint2(p.x, p.y + zero)] = 2;
#elif CASE == 13 // atomic-chain: only the first store can be on the atomic's
                 // texel, and the second one only on the first one's. In a branch
                 // on zero the compiler would know it and drop the first store
  [branch] if (texels) {
    InterlockedAdd(image[uint2(p.x, p.y + 256)], 5);
    image[uint2(p.x, p.y + zero)] = 1;
  }
  image[p] = 2;
#elif CASE == 15 // atomic-read: what the last atomic adds is the value read
  uint was;
  InterlockedAdd(image[p], 1);
  was = image[p];
  InterlockedAdd(image[uint2(p.x, p.y + zero)], was);
#elif CASE == 16 // buffer: loops on a typed buffer
  for (i = 0; i < 8; i++) image[AT(p.x, p.y + 256 * i)] = 1;
  for (i = 0; i < 8; i++) image[AT(p.x, p.y + 256 * i)] = 2;
#elif CASE == 17 // buffer-apart: apart on a typed buffer
  for (i = 0; i < 8; i += 2) {
    image[AT(p.x, p.y + 256 * i)] = 2;
    image[AT(p.x, p.y + 256 * i + 256)] = 2;
  }
#elif CASE == 18 // turns: 8 turns to rows 0, 3, 6, 1, 4, 7, 2, 5
  i = 0;
  [loop] while (true) {
    image[uint2(p.x, p.y + 256 * ((i * 3) & 7))] = 2 + i * zero;
    if (++i >= 8) break;
  }
#elif CASE == 19 // turns-meet: 8 turns to rows 0, 3, 2, 1, 0, 3, 2, 1
  i = 0;
  [loop] while (true) {
    image[uint2(p.x, p.y + 256 * ((i * 3) & 3))] = 1 + (i >> 2);
    if (++i >= 8) break;
  }
#else // clear: one value to texels that the converter cannot tell apart
  [loop] for (i = 0; i < 8; i++) image[uint2(p.x, p.y + 256 * (i ^ zero))] = 2;
#endif
}

// Counts the texels at y + 256 * stride * i that do not hold 2.
[numthreads(8, 8, 1)] void count(uint3 id : SV_DispatchThreadID) {
  for (uint i = 0; i < texels; i++)
    if (source[AT(id.x, id.y + 256 * stride * i)] != 2) InterlockedAdd(wrong[0], 1);
}

#else

// Each vertex, or corner of a patch, stores to the 256 texels of a row.
void stores(uint row) {
  uint i;
#if CASE == 6 || CASE >= 9 // vertex-loops, hull-loops, domain-loops: a loop over
                           // the texels of another, then two stores in a row
  for (i = 0; i < 256; i++) image[uint2(i, row)] = 1;
  for (i = 0; i < 256; i++) image[uint2(i, row)] = 2;
  image[uint2(0, row + zero)] = 1;
  image[uint2(0, row)] = 2;
#elif CASE != 8 // vertex, domain: an atomic on the texel stored to
  for (i = 0; i < 256; i++) {
    image[uint2(i, row)] = 1;
    InterlockedAdd(image[uint2(i, row + zero)], 1);
  }
#endif
}

// The positions are outside the viewport, so nothing is rasterized.
struct Vertex { float4 position : SV_Position; uint row : ROW; };
struct Factors { float edge[3] : SV_TessFactor; float inside : SV_InsideTessFactor; };

Vertex vertex_store(uint id : SV_VertexID) {
  Vertex v;
  stores(id);
  v.position = float4(2, 2, 0, 1);
  v.row = id;
  return v;
}

Factors factors(InputPatch<Vertex, 1> patch) {
  Factors f;
  f.edge[0] = f.edge[1] = f.edge[2] = f.inside = 1;
  return f;
}

[domain("tri")] [partitioning("integer")] [outputtopology("triangle_cw")]
[outputcontrolpoints(1)] [patchconstantfunc("factors")]
Vertex hull(InputPatch<Vertex, 1> patch, uint i : SV_OutputControlPointID) {
#if CASE == 9
  stores(patch[0].row);
#endif
  return patch[i];
}

// A factor of 1 leaves the three corners.
[domain("tri")]
Vertex domain_store(Factors f, float3 at : SV_DomainLocation, const OutputPatch<Vertex, 1> patch) {
  stores(patch[0].row * 3 + (at.y > .5 ? 1 : at.z > .5 ? 2 : 0));
  return patch[0];
}

#endif
