// The shader of the step of d3d12.c that adds selected values. d3d12sums.h has
// it from Microsoft's d3dcompiler_47 for cs_5_0, with /O3 and without debug and
// reflection data. Wine's compiler does not allow refactoring in shader model 4
// and later, and dxbc-spirv only merges the selects where it is allowed.

ByteAddressBuffer words : register(t0);
RWByteAddressBuffer sums : register(u0);

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const uint n = words.Load(id.x * 16);
  const float3 v = asfloat(words.Load3(id.x * 16 + 4));
  const float first = (n == 1 ? v.x : 0) + (n == 2 ? v.y : v.z);
  const float second = (n == 1 ? v.x : v.z) + (n == 2 ? v.y : 0);
  sums.Store2(id.x * 8, asuint(float2(first, second)));
}
