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
// (2 * x + y) / 32 and 1 / w is (16 + x + 2 * y) / 64. precise keeps the sums as
// they are written.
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

struct SampleVaryings {
  noperspective sample float3 at : A;
};

// Stores the place of sample 1 of 4, the only one in the right quarter of a
// pixel, and nothing in a shader that runs once per pixel, at the center. The
// input is linear in the window, from the corners' place times w. ps_5_0 only.
float4 ps_sample(SampleVaryings v) : SV_Target {
  const float3 w = 64 / float3(16.5, 24, 31.5);
  const float y = v.at.y / w.z;
  const float x = 0.5 + 7.5 * (v.at.x - w.x / 2 - y / 15 * (w.z - w.x)) / (8 * w.y - w.x / 2);
  if (frac(x) > 0.75)
    seen[uint(y) * 8 + uint(x)].input = float2(x, y);
  return 1;
}

struct PlainPosition {
  centroid float3 at : A;
  float3 same : B;
  float4 position : SV_Position;
};

// SV_SampleIndex makes the shader run once per sample. Stores what sample 1 gets.
float4 ps_plain_position(PlainPosition v, uint index : SV_SampleIndex, uint coverage : SV_Coverage) : SV_Target {
  if (index == 1) {
    const uint pixel = uint(v.position.y) * 8 + uint(v.position.x);
    seen[pixel].coverage = coverage;
    seen[pixel].position = v.position;
  }
  return 1;
}

struct SamplePosition {
  centroid float3 at : A;
  float3 same : B;
  sample float4 position : SV_Position;
};

// Only the modifier of SV_Position makes the shader run once per sample. Stores
// at the place of sample 1 of 4, as ps_sample does.
float4 ps_sample_position(SamplePosition v) : SV_Target {
  if (frac(v.position.x) > 0.75)
    seen[uint(v.position.y) * 8 + uint(v.position.x)].position = v.position;
  return 1;
}
