// What a sampler's MipLODBias, MinLOD and MaxLOD do to the LOD of each kind of
// read, and what CalculateLevelOfDetail returns without a texture.
//
//   lod.exe [warp]
//
// Mip m of the texture holds the value m, and a pixel of the target covers 32
// texels. The LOD is 5, so each read returns the LOD it used. "expected" is
// D3D11.3 7.18.11: the bias is added, then the sampler's clamps and the
// resource's apply. 22.5.6 has both results of CalculateLevelOfDetail 0
// without a texture.
//
// WARP (build 26100.33648) differs once: with a point mip filter
// CalculateLevelOfDetail returns the mip that is read, 6 for a LOD of 5.5.
//
// The controls are the reads and both results of CalculateLevelOfDetail
// without a bias or a clamp. They also prove that a 0 without a texture is a
// result and not a target that nothing wrote.
#include "measure.hpp"
#include <cmath>

static const char hlsl[] = R"hlsl(
Texture2D<float> image : register(t0);
SamplerState mips : register(s0);
struct Varyings { float2 uv : UV; float4 position : SV_Position; };
struct Targets { float4 a : SV_Target0, b : SV_Target1; };
Varyings vs(uint id : SV_VertexID) {
  Varyings v;
  v.uv = float2((id << 1) & 2, id & 2);
  v.position = float4(v.uv * float2(2, -2) + float2(-1, 1), 0, 1);
  return v;
}
Targets ps(Varyings v) {
  Targets t;
  t.a = float4(image.Sample(mips, v.uv), image.SampleLevel(mips, v.uv, 5),
               image.SampleGrad(mips, v.uv, float2(0.125, 0), float2(0, 0.125)),
               image.SampleGrad(mips, v.uv, ddx(v.uv), ddy(v.uv)));
  t.b = float4(image.CalculateLevelOfDetail(mips, v.uv), image.CalculateLevelOfDetailUnclamped(mips, v.uv), 0, 0);
  return t;
}
)hlsl";

struct Case {
    D3D11_FILTER filter;
    float bias, low, high;
    UINT mips; // 0: no texture
    float resource; // SetResourceMinLOD
};

int main(int argc, char **argv)
{
    static constexpr UINT side = 256, levels = 9, target_side = 8;
    static constexpr auto linear = D3D11_FILTER_MIN_MAG_MIP_LINEAR, point = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT,
                          anisotropic = D3D11_FILTER_ANISOTROPIC;
    static const Case cases[] = {
        {linear, 0, 0, 1000, 9, 0},
        {linear, 1, 0, 1000, 9, 0},
        {linear, -1, 0, 1000, 9, 0},
        {linear, 0.75f, 0, 1000, 9, 0},
        {linear, -7, 0, 1000, 9, 0},
        {linear, 6, 0, 1000, 9, 0},
        {linear, 1, 0, 1000, 4, 0},
        {linear, 1, 0, 5.5f, 9, 0},
        {linear, -1, 4.25f, 1000, 9, 0},
        {linear, 1, -1000, 3, 9, 0},
        // MinLOD above MaxLOD
        {linear, 0, 7, 3, 9, 0},
        {linear, -1, 0, 1000, 9, 4.5f},
        {linear, 1, 0, 1000, 9, 4.5f},
        {anisotropic, 1, 0, 1000, 9, 0},
        {anisotropic, -1.5f, 0, 1000, 9, 0},
        {point, 1, 0, 1000, 9, 0},
        {point, 0.5f, 0, 1000, 9, 0},
        {point, 0, 0, 3.5f, 9, 0},
        {linear, 0, 0, 1000, 0, 0},
        {linear, 1, 0, 1000, 0, 0},
        {linear, 0, 2, 1000, 0, 0},
        {linear, 1, 2, 1000, 0, 0},
        {linear, 0, 7, 3, 0, 0},
    };
    print_windows();
    print_version("d3dcompiler_47.dll");
    const Device11 api(argc > 1 && !strcmp(argv[1], "warp"));
    ID3D11Device1 *const device = api.device.Get();
    ID3D11DeviceContext *const context = api.context.Get();

    const auto vs_code = compile(hlsl, "vs", "vs_5_0"), ps_code = compile(hlsl, "ps", "ps_5_0");
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    CHECK(device->CreateVertexShader(vs_code->GetBufferPointer(), vs_code->GetBufferSize(), nullptr, &vs));
    CHECK(device->CreatePixelShader(ps_code->GetBufferPointer(), ps_code->GetBufferSize(), nullptr, &ps));

    std::vector<std::vector<float>> texels(levels);
    std::vector<D3D11_SUBRESOURCE_DATA> data;
    for (UINT m = 0; m < levels; m++) {
        texels[m].assign((side >> m) * (side >> m), float(m));
        data.push_back({texels[m].data(), (side >> m) * UINT(sizeof(float)), 0});
    }
    const D3D11_TEXTURE2D_DESC image_desc{side, side, levels, 1, DXGI_FORMAT_R32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT,
                                          D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_RESOURCE_CLAMP};
    D3D11_TEXTURE2D_DESC target_desc{target_side, target_side, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0},
                                     D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    ComPtr<ID3D11Texture2D> image, targets[2], staging;
    ComPtr<ID3D11RenderTargetView> rtvs[2];
    CHECK(device->CreateTexture2D(&image_desc, data.data(), &image));
    for (UINT i = 0; i < 2; i++) {
        CHECK(device->CreateTexture2D(&target_desc, nullptr, &targets[i]));
        CHECK(device->CreateRenderTargetView(targets[i].Get(), nullptr, &rtvs[i]));
    }
    target_desc.Usage = D3D11_USAGE_STAGING;
    target_desc.BindFlags = 0;
    target_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(device->CreateTexture2D(&target_desc, nullptr, &staging));

    bool controls = false;
    for (const Case &c : cases) {
        const char *const filter = c.filter == linear ? "linear" : c.filter == point ? "mip point" : "anisotropic";
        const D3D11_SAMPLER_DESC sampler_desc{c.filter, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP,
                                              D3D11_TEXTURE_ADDRESS_CLAMP, c.bias, 16, D3D11_COMPARISON_NEVER, {}, c.low,
                                              c.high};
        D3D11_SHADER_RESOURCE_VIEW_DESC view_desc{};
        view_desc.Format = DXGI_FORMAT_R32_FLOAT;
        view_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        view_desc.Texture2D.MipLevels = c.mips;
        ComPtr<ID3D11SamplerState> sampler;
        ComPtr<ID3D11ShaderResourceView> view;
        CHECK(device->CreateSamplerState(&sampler_desc, &sampler));
        if (c.mips) CHECK(device->CreateShaderResourceView(image.Get(), &view_desc, &view));

        const D3D11_VIEWPORT viewport{0, 0, target_side, target_side, 0, 1};
        ID3D11RenderTargetView *const bound[] = {rtvs[0].Get(), rtvs[1].Get()};
        context->SetResourceMinLOD(image.Get(), c.resource);
        context->RSSetViewports(1, &viewport);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vs.Get(), nullptr, 0);
        context->PSSetShader(ps.Get(), nullptr, 0);
        context->PSSetShaderResources(0, 1, view.GetAddressOf());
        context->PSSetSamplers(0, 1, sampler.GetAddressOf());
        context->OMSetRenderTargets(2, bound, nullptr);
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

        const float unclamped = c.mips ? 5 + c.bias : 0;
        const float lod = !c.mips ? 0
                                  : std::fmax(c.resource, std::fmin(c.mips - 1.0f, std::fmax(c.low, std::fmin(c.high, unclamped))));
        printf("\n%s, bias %g, MinLOD %g, MaxLOD %g, ", filter, c.bias, c.low, c.high);
        if (c.mips)
            printf("%u mips, resource MinLOD %g\n", c.mips, c.resource);
        else
            printf("no texture\n");
        printf("  Sample %.3g, SampleLevel %.3g, SampleGrad %.3g, of ddx and ddy %.3g | expected %.3g\n", got[0], got[1],
               got[2], got[3], c.filter == point ? std::floor(lod + 0.5f) : lod);
        printf("  CalculateLevelOfDetail %.3g | expected %.3g\n", got[4], lod);
        printf("  CalculateLevelOfDetailUnclamped %.3g | expected %.3g\n", got[5], unclamped);
        if (&c == cases) {
            controls = true;
            for (UINT i = 0; i < 6; i++) controls = controls && std::fabs(got[i] - 5) < 0.02f;
        }
    }
    printf("\ncontrols failed: %u\n", !controls);
    return controls ? CONTROLS_HOLD : CONTROL_FAILED;
}
