// The shaders of the centroid step of d3d12.c. d3d12centroid.h has them from
// Microsoft's compilers: d3dcompiler_47 for vs_5_0 and ps_5_0, and dxc for
// vs_6_0 and ps_6_0, both with /O3 and without debug and reflection data.

struct Varyings {
  centroid float2 at : A;
  float2 same : B;
  float4 position : SV_Position;
};

// A triangle over half of the 8x8 target, from half a pixel right of its corner.
// It lies inside the target, since Metal cuts a larger one at the edge and runs
// the pixels on the cut twice. The inputs are the place on the target.
Varyings vs(uint id : SV_VertexID) {
  Varyings v;
  v.at = v.same = float2(id == 1 ? 8 : 0.5, id == 2 ? 7.5 : 0);
  v.position = float4(v.at.x / 4 - 1, 1 - v.at.y / 4, 0, 1);
  return v;
}

// fxc stores the coverage and the floats behind it as one vector, for which
// KosmicKrisp took the coverage for a float (#640).
struct Seen { uint coverage; float2 input, evaluated; };
RWStructuredBuffer<Seen> seen : register(u1);

float4 ps(Varyings v, uint coverage : SV_Coverage) : SV_Target {
  const uint pixel = uint(v.position.y) * 8 + uint(v.position.x);
  seen[pixel].coverage = coverage;
  seen[pixel].input = v.at;
  seen[pixel].evaluated = EvaluateAttributeCentroid(v.same);
  return 1;
}
