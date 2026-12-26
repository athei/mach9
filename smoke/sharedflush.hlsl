// The shaders of the shared-flush and flush-wait cases of smoke/dxmt.c.
// sharedflush.h is their bytecode, from Microsoft's d3dcompiler_47: D3DCompile
// with D3DCOMPILE_OPTIMIZATION_LEVEL3 and the profile named at each entry
// point, then D3DStripShader without the reflection and debug data.

cbuffer constants : register(b0)
{
    float4 color;
    uint steps;
};
RWTexture2D<unorm float4> target : register(u0);
Texture2D<float4> source : register(t0);

// cs_5_0: the color, after a number of steps the GPU has to take for each texel
[numthreads(8, 8, 1)]
void spin_cs(uint3 id : SV_DispatchThreadID)
{
    uint x = id.x + id.y * 64 + 1;
    for (uint i = 0; i < steps; i++)
        x = x * 1664525 + 1013904223;
    // The texel depends on every step, so that no compiler leaves one out
    target[id.xy] = x == 0 ? 1 - color : color;
}

// cs_5_0: the source copied to the target
[numthreads(8, 8, 1)]
void store_cs(uint3 id : SV_DispatchThreadID)
{
    target[id.xy] = source[id.xy];
}

// vs_5_0: a triangle that covers the render target
float4 cover_vs(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 2 ? 3 : -1, id == 1 ? 3 : -1, 0, 1);
}

// ps_5_0: the source copied to the render target
float4 load_ps(float4 position : SV_Position) : SV_Target
{
    return source[uint2(position.xy)];
}
