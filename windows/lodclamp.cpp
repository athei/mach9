// What a LOD clamp above the sampler's MaxLOD does: the clamp that a shader
// passes to a sample, and that of SetResourceMinLOD.
//
//   lodclamp.exe [warp]
//
// Mip m of the texture holds the value m + 1, so a read that returns 0 found
// no mip. A comparison is made with 0.5, 1.5 and so on, and their sum is the
// same value.
//
// D3D11.3 5.9.4.5.4 has two sentences on the shader's clamp. "max" is the first
// one: the LOD is the higher of the clamp and the LOD that the sampler left,
// where the resource's clamp applies too. "empty set" is the second one: a read
// returns 0 if the clamp and "any other LOD clamps defined in the sampler"
// leave no LOD. An example in 5.8.6 has a resource's clamp above MaxLOD, and it
// is the LOD that is read, so for that clamp both columns are "max". By 5.8.5 a
// resource's clamp after the last mip of the view reads 0. 5.9.4.5.4 says so of
// the shader's clamp too, which only "empty set" follows: in "max" such a clamp
// reads the last mip. CalculateLevelOfDetail does not see the shader's clamp.
//
// WARP (build 26100.33648) reads "max" in all rows.
//
// The controls are the reads without a clamp, and one clamp of each kind within
// the sampler's range.
#include "measure.hpp"
#include <algorithm>
#include <cmath>

static const char hlsl[] = R"hlsl(
Texture2D<float4> image : register(t0);
SamplerState mips : register(s0);
SamplerComparisonState compared : register(s1);
cbuffer Draw : register(b0) { float clamp_, step_; };
struct Targets { float4 a : SV_Target0, b : SV_Target1; };
float4 vs(uint id : SV_VertexID) : SV_Position {
  return float4(float2((id << 1) & 2, id & 2) * float2(2, -2) + float2(-1, 1), 0, 1);
}
Targets ps(float4 position : SV_Position) {
  Targets t;
  const float2 at = position.xy * step_;
  const float4 sampled = image.Sample(mips, at, int2(0, 0), clamp_);
  float sum = 0;
  [unroll] for (int m = 0; m < 6; m++)
    sum += image.SampleCmp(compared, at, m + 0.5, int2(0, 0), clamp_);
  t.a = float4(sampled.r, sampled.a, image.SampleBias(mips, at, 0, int2(0, 0), clamp_).r,
               image.SampleGrad(mips, at, float2(step_, 0), float2(0, step_), int2(0, 0), clamp_).r);
  t.b = float4(sum, image.Sample(mips, at).r, image.CalculateLevelOfDetail(mips, at), 0);
  return t;
}
)hlsl";

struct Case {
    float lod, low, high; // of the read, and the sampler's MinLOD and MaxLOD
    float shader, resource; // the clamps. the resource's counts from its mip 0
    UINT first, count; // the view's mips
    bool point;
    bool control;
};

int main(int argc, char **argv)
{
    static constexpr UINT side = 32, levels = 6, target_side = 8;
    static const Case cases[] = {
        {0, 0, 1000, 0, 0, 0, 6, false, true},
        {2, 0, 1000, 0, 0, 0, 6, false, true},
        {2, 0, 1.25f, 0, 0, 0, 6, false, true},
        {0, 0, 1000, 3.25f, 0, 0, 6, false, true},
        {0, 0, 1000, 0, 3.25f, 0, 6, false, true},
        // The shader's clamp above MaxLOD
        {0, 0, 1.25f, 3.25f, 0, 0, 6, false, false},
        {2, 0, 1.25f, 3.25f, 0, 0, 6, false, false},
        {4, 0, 1.25f, 3.25f, 0, 0, 6, false, false},
        {0, 0, 1.25f, 2, 0, 0, 6, false, false},
        {0, 0, 0, 1, 0, 0, 6, false, false},
        {0, 1, 2, 3.25f, 0, 0, 6, false, false},
        {0, 0, 1.25f, 1.25f, 0, 0, 6, false, false},
        {0, 0, 1.25f, 3.25f, 0, 0, 6, true, false},
        {0, 0, 1.25f, 2.5f, 0, 0, 6, true, false},
        // The same with the resource's
        {0, 0, 1.25f, 0, 3.25f, 0, 6, false, false},
        {2, 0, 1.25f, 0, 3.25f, 0, 6, false, false},
        {4, 0, 1.25f, 0, 3.25f, 0, 6, false, false},
        {0, 0, 1.25f, 0, 2, 0, 6, false, false},
        {0, 0, 0, 0, 1, 0, 6, false, false},
        {0, 1, 2, 0, 3.25f, 0, 6, false, false},
        {0, 0, 1.25f, 0, 1.25f, 0, 6, false, false},
        {0, 0, 1.25f, 0, 3.25f, 0, 6, true, false},
        {0, 0, 1.25f, 0, 2.5f, 0, 6, true, false},
        // Both, and MinLOD above MaxLOD
        {0, 0, 1.25f, 3.25f, 2.5f, 0, 6, false, false},
        {0, 0, 1.25f, 2.5f, 3.25f, 0, 6, false, false},
        {0, 3, 1, 0, 0, 0, 6, false, false},
        {0, 3, 1, 2, 0, 0, 6, false, false},
        {0, 3, 1, 4, 0, 0, 6, false, false},
        // At the last mip and after it
        {0, 0, 1000, 5, 0, 0, 6, false, false},
        {0, 0, 1000, 5.25f, 0, 0, 6, false, false},
        {0, 0, 1000, 7, 0, 0, 6, false, false},
        {0, 0, 1.25f, 5.25f, 0, 0, 6, false, false},
        {0, 0, 1000, 0, 5, 0, 6, false, false},
        {0, 0, 1000, 0, 5.25f, 0, 6, false, false},
        {0, 0, 1000, 0, 7, 0, 6, false, false},
        {0, 0, 1.25f, 0, 5.25f, 0, 6, false, false},
        // A view of mips 1 to 3
        {0, 0, 1.25f, 1.5f, 0, 1, 3, false, false},
        {0, 0, 1000, 2.25f, 0, 1, 3, false, false},
        {0, 0, 1.25f, 0, 2.5f, 1, 3, false, false},
        {0, 0, 1000, 0, 3.25f, 1, 3, false, false},
    };
    print_windows();
    print_version("d3dcompiler_47.dll");
    const Device11 api(argc > 1 && !strcmp(argv[1], "warp"));
    ID3D11Device1 *const device = api.device.Get();
    ID3D11DeviceContext *const context = api.context.Get();

    // A shader that passes a clamp needs tier 2.
    D3D11_FEATURE_DATA_D3D11_OPTIONS1 options{};
    CHECK(device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS1, &options, sizeof(options)));
    printf("# tiled resources tier %d\n", options.TiledResourcesTier);

    const auto vs_code = compile(hlsl, "vs", "vs_5_0"), ps_code = compile(hlsl, "ps", "ps_5_0");
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    CHECK(device->CreateVertexShader(vs_code->GetBufferPointer(), vs_code->GetBufferSize(), nullptr, &vs));
    CHECK(device->CreatePixelShader(ps_code->GetBufferPointer(), ps_code->GetBufferSize(), nullptr, &ps));

    std::vector<std::vector<float>> texels(levels);
    std::vector<D3D11_SUBRESOURCE_DATA> data;
    for (UINT m = 0; m < levels; m++) {
        texels[m].assign((side >> m) * (side >> m), float(m + 1));
        data.push_back({texels[m].data(), (side >> m) * UINT(sizeof(float)), 0});
    }
    const D3D11_TEXTURE2D_DESC image_desc{side, side, levels, 1, DXGI_FORMAT_R32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT,
                                          D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_RESOURCE_CLAMP};
    D3D11_TEXTURE2D_DESC target_desc{target_side, target_side, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0},
                                     D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    const D3D11_BUFFER_DESC constants_desc{16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    ComPtr<ID3D11Texture2D> image, targets[2], staging;
    ComPtr<ID3D11RenderTargetView> rtvs[2];
    ComPtr<ID3D11Buffer> constants;
    CHECK(device->CreateTexture2D(&image_desc, data.data(), &image));
    CHECK(device->CreateBuffer(&constants_desc, nullptr, &constants));
    for (UINT i = 0; i < 2; i++) {
        CHECK(device->CreateTexture2D(&target_desc, nullptr, &targets[i]));
        CHECK(device->CreateRenderTargetView(targets[i].Get(), nullptr, &rtvs[i]));
    }
    target_desc.Usage = D3D11_USAGE_STAGING;
    target_desc.BindFlags = 0;
    target_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(device->CreateTexture2D(&target_desc, nullptr, &staging));

    bool controls = true;
    for (const Case &c : cases) {
        D3D11_SAMPLER_DESC sampler_desc{{}, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_WRAP,
                                        D3D11_TEXTURE_ADDRESS_WRAP, 0, 1, D3D11_COMPARISON_NEVER, {}, c.low, c.high};
        sampler_desc.Filter = c.point ? D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        D3D11_SHADER_RESOURCE_VIEW_DESC view_desc{};
        view_desc.Format = DXGI_FORMAT_R32_FLOAT;
        view_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        view_desc.Texture2D = {c.first, c.count};
        ComPtr<ID3D11SamplerState> samplers[2];
        ComPtr<ID3D11ShaderResourceView> view;
        CHECK(device->CreateSamplerState(&sampler_desc, &samplers[0]));
        sampler_desc.Filter = c.point ? D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT
                                      : D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR;
        sampler_desc.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
        CHECK(device->CreateSamplerState(&sampler_desc, &samplers[1]));
        CHECK(device->CreateShaderResourceView(image.Get(), &view_desc, &view));

        const D3D11_VIEWPORT viewport{0, 0, target_side, target_side, 0, 1};
        ID3D11RenderTargetView *const bound[] = {rtvs[0].Get(), rtvs[1].Get()};
        ID3D11SamplerState *const bound_samplers[] = {samplers[0].Get(), samplers[1].Get()};
        const float draw[4] = {c.shader, std::exp2(c.lod) / float(side >> c.first)};
        context->UpdateSubresource(constants.Get(), 0, nullptr, draw, 0, 0);
        context->SetResourceMinLOD(image.Get(), c.resource);
        context->RSSetViewports(1, &viewport);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vs.Get(), nullptr, 0);
        context->PSSetShader(ps.Get(), nullptr, 0);
        context->PSSetConstantBuffers(0, 1, constants.GetAddressOf());
        context->PSSetShaderResources(0, 1, view.GetAddressOf());
        context->PSSetSamplers(0, 2, bound_samplers);
        context->OMSetRenderTargets(2, bound, nullptr);
        for (ID3D11RenderTargetView *target : bound) {
            const float nothing[4] = {-1, -1, -1, -1};
            context->ClearRenderTargetView(target, nothing);
        }
        context->Draw(3, 0);
        context->ClearState();
        float got[8];
        for (UINT i = 0; i < 2; i++) {
            D3D11_MAPPED_SUBRESOURCE mapped;
            context->CopyResource(staging.Get(), targets[i].Get());
            CHECK(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
            // The pixel at 4, 4.
            memcpy(got + 4 * i, static_cast<const char *>(mapped.pData) + 4 * mapped.RowPitch + 4 * 16, 16);
            context->Unmap(staging.Get(), 0);
        }

        // LODs in the view, as the sampler and the shader count them.
        const float last = float(c.count - 1), resource = std::max(0.0f, c.resource - float(c.first)),
                    left = std::min(last, std::max(c.low, std::min(c.high, c.lod)));
        // The value read with a clamp of the shader, or 0 if the resource's is after the last mip.
        const auto value = [&](float clamp) {
            const float lod = std::min(last, std::max({left, resource, clamp}));
            return resource > last ? 0 : float(c.first) + 1 + (c.point ? std::floor(lod + 0.5f) : lod);
        };
        const float unclamped = value(0), most = value(c.shader),
                    empty = c.shader > std::min(last, std::max(c.low, c.high)) ? 0 : most;
        printf("\n%sLOD %g, MinLOD %g, MaxLOD %g, clamp of the shader %g, of the resource %g, mips %u to %u%s\n",
               c.control ? "control: " : "", c.lod, c.low, c.high, c.shader, c.resource, c.first, c.first + c.count - 1,
               c.point ? ", mip point" : "");
        printf("  with the shader's clamp: Sample %.4g, its alpha %.4g, SampleBias %.4g, SampleGrad %.4g,"
               " SampleCmp %.4g | max %.4g, empty set %.4g\n",
               got[0], got[1], got[2], got[3], got[4], most, empty);
        printf("  without it: Sample %.4g | expected %.4g, CalculateLevelOfDetail %.4g\n", got[5], unclamped, got[6]);
        if (c.control)
            for (const auto [is, want] : {std::pair(got[0], most), {got[1], 1.0f}, {got[2], most}, {got[3], most},
                                          {got[4], most}, {got[5], unclamped}})
                controls = controls && std::fabs(is - want) < 0.02f;
    }
    printf("\ncontrols failed: %u\n", !controls);
    return controls ? CONTROLS_HOLD : CONTROL_FAILED;
}
