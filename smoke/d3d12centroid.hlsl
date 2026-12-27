// The shaders of the centroid step of d3d12.c. d3d12centroid.h has them from
// Microsoft's compilers: d3dcompiler_47 for vs_5_0 and ps_5_0, and dxc for
// vs_6_0 and ps_6_0, both with /O3 and without debug and reflection data.

struct Varyings {
  centroid float3 at : A;
  float3 same : B;
  centroid float4 position : SV_Position;
};

// A triangle over half of the 8x8 target, from half a pixel right of its corner.
// It lies inside the target, since Metal cuts a larger one at the edge and runs
// the pixels on the cut twice. The inputs are the place on the target, times w
// for the interpolation in perspective. At that place the depth is
// (2 * x + y) / 32 and 1 / w is (16 + x + 2 * y) / 64. Without precise the
// dxbc-spirv of vkd3d-proton drops a term of the sums.
Varyings vs(uint id : SV_VertexID) {
  precise const float2 at = float2(id == 1 ? 8 : 0.5, id == 2 ? 7.5 : 0);
  precise const float w = 64 / (16 + at.x + 2 * at.y);
  precise Varyings v;
  v.at = v.same = float3(at, 1) * w;
  v.position = float4(at.x / 4 - 1, 1 - at.y / 4, (2 * at.x + at.y) / 32, 1) * w;
  return v;
}

// fxc stores the coverage and the floats behind it as one vector, for which
// KosmicKrisp took the coverage for a float (#640).
struct Seen { uint coverage; float2 input, evaluated; float4 position; };
RWStructuredBuffer<Seen> seen : register(u1);

float4 ps(Varyings v, uint coverage : SV_Coverage) : SV_Target {
  const uint pixel = uint(v.position.y) * 8 + uint(v.position.x);
  const float3 evaluated = EvaluateAttributeCentroid(v.same);
  seen[pixel].coverage = coverage;
  seen[pixel].input = v.at.xy / v.at.z;
  seen[pixel].evaluated = evaluated.xy / evaluated.z;
  seen[pixel].position = v.position;
  return 1;
}
