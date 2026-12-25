// Whether SetResourceMinLOD needs a texture that was created with
// D3D11_RESOURCE_MISC_RESOURCE_CLAMP, and what loads, gathers and GetDimensions
// see of a clamp.
//
//   minlod.exe [warp]
//
// Mip m of a texture holds the value m + 1, so a read that returns 0 found no
// mip. "expected" is D3D11.3 5.8.2 to 5.8.5 for a texture with the flag: a
// sample reads no LOD below the clamp, a load and a gather read 0 from a mip
// before the one that holds the clamp, and a view all of whose mips are before
// the clamp reads 0, with 1 for the alpha that R32_FLOAT lacks. The
// specification leaves the size of a clamped mip open (22.4.14) and does not
// mention the flag, so those have no expected values.
//
// WARP (build 26100.33648) differs from the specification twice. A gather reads
// 0 with a clamp of 1.5 and a view that starts at mip 1, which holds the clamp:
// 5.8.4 has an example against that. The alpha of a view without mips is 0,
// where 5.8.5 asks for the default. Without the flag it ignores the clamp, and
// GetResourceMinLOD returns 0.
//
// The controls are the reads of both textures without a clamp.
#include "measure.hpp"
#include <cmath>
#include <iterator>

static const char hlsl[] = R"hlsl(
Texture2D<float4> image : register(t0);
SamplerState mips : register(s0);
RWStructuredBuffer<float> results : register(u0);
[numthreads(1, 1, 1)] void cs() {
  float width, height, count;
  const float4 sampled = image.SampleLevel(mips, 0.5, 0);
  image.GetDimensions(0, width, height, count);
  results[0] = sampled.r;
  results[1] = sampled.a;
  results[2] = image.Load(int3(0, 0, 0)).r;
  results[3] = image.Load(int3(0, 0, 1)).r;
  results[4] = image.Load(int3(0, 0, 2)).r;
  results[5] = image.Gather(mips, 0.5).x;
  results[6] = width;
  results[7] = count;
}
)hlsl";

int main(int argc, char **argv)
{
    static constexpr UINT side = 32, levels = 6, values = 8;
    // The last view has mips 0 and 1 only.
    static const struct {
        float clamp;
        UINT first, count;
    } cases[] = {{0, 0, levels}, {1.5f, 0, levels}, {1.5f, 1, levels - 1}, {1.5f, 0, 2}, {0, 0, levels}};
    print_windows();
    print_version("d3dcompiler_47.dll");
    const Device11 api(argc > 1 && !strcmp(argv[1], "warp"));
    ID3D11Device1 *const device = api.device.Get();
    ID3D11DeviceContext *const context = api.context.Get();

    const auto code = compile(hlsl, "cs", "cs_5_0");
    ComPtr<ID3D11ComputeShader> cs;
    CHECK(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &cs));
    const D3D11_SAMPLER_DESC sampler_desc{D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP,
                                          D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, 0, 1,
                                          D3D11_COMPARISON_NEVER, {}, 0, D3D11_FLOAT32_MAX};
    ComPtr<ID3D11SamplerState> sampler;
    CHECK(device->CreateSamplerState(&sampler_desc, &sampler));
    D3D11_BUFFER_DESC buffer_desc{values * 4, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0,
                                  D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4};
    ComPtr<ID3D11Buffer> results, staging;
    ComPtr<ID3D11UnorderedAccessView> uav;
    CHECK(device->CreateBuffer(&buffer_desc, nullptr, &results));
    CHECK(device->CreateUnorderedAccessView(results.Get(), nullptr, &uav));
    buffer_desc = {values * 4, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ};
    CHECK(device->CreateBuffer(&buffer_desc, nullptr, &staging));

    std::vector<std::vector<float>> texels(levels);
    std::vector<D3D11_SUBRESOURCE_DATA> data;
    for (UINT m = 0; m < levels; m++) {
        texels[m].assign((side >> m) * (side >> m), float(m + 1));
        data.push_back({texels[m].data(), (side >> m) * UINT(sizeof(float)), 0});
    }

    bool controls = true;
    for (const bool flag : {true, false}) {
        const D3D11_TEXTURE2D_DESC desc{side, side, levels, 1, DXGI_FORMAT_R32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT,
                                        D3D11_BIND_SHADER_RESOURCE, 0,
                                        flag ? UINT(D3D11_RESOURCE_MISC_RESOURCE_CLAMP) : 0};
        ComPtr<ID3D11Texture2D> image;
        CHECK(device->CreateTexture2D(&desc, data.data(), &image));
        for (const auto &c : cases) {
            D3D11_SHADER_RESOURCE_VIEW_DESC view_desc{};
            view_desc.Format = DXGI_FORMAT_R32_FLOAT;
            view_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            view_desc.Texture2D.MostDetailedMip = c.first;
            view_desc.Texture2D.MipLevels = c.count;
            ComPtr<ID3D11ShaderResourceView> view;
            CHECK(device->CreateShaderResourceView(image.Get(), &view_desc, &view));
            context->SetResourceMinLOD(image.Get(), c.clamp);
            const float kept = context->GetResourceMinLOD(image.Get());
            context->CSSetShader(cs.Get(), nullptr, 0);
            context->CSSetShaderResources(0, 1, view.GetAddressOf());
            context->CSSetSamplers(0, 1, sampler.GetAddressOf());
            context->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);
            context->Dispatch(1, 1, 1);
            context->ClearState();
            float got[values];
            D3D11_MAPPED_SUBRESOURCE mapped;
            context->CopyResource(staging.Get(), results.Get());
            CHECK(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
            memcpy(got, mapped.pData, sizeof(got));
            context->Unmap(staging.Get(), 0);

            // What mip m of the view, counted from its first, returns to a read that names it.
            const bool empty = c.clamp > float(c.first + c.count - 1);
            const auto named = [&](UINT m) {
                return empty || m >= c.count || float(c.first + m) < std::floor(c.clamp) ? 0.0f : float(c.first + m + 1);
            };
            const float want[6] = {empty ? 0 : std::fmax(float(c.first), c.clamp) + 1, 1, named(0), named(1), named(2),
                                   named(0)};
            printf("\n%s the flag, clamp %g, mips %u to %u in the view, GetResourceMinLOD %g\n", flag ? "with" : "without",
                   c.clamp, c.first, c.first + c.count - 1, kept);
            printf("  SampleLevel 0 %.3g, alpha %.3g, Load of mips 0 to 2 %.3g %.3g %.3g, Gather %.3g", got[0], got[1],
                   got[2], got[3], got[4], got[5]);
            if (flag || !c.clamp)
                printf(" | expected %.3g, %.3g, %.3g %.3g %.3g, %.3g", want[0], want[1], want[2], want[3], want[4], want[5]);
            printf("\n  GetDimensions width %g, mips %g\n", got[6], got[7]);
            if (!c.clamp)
                for (UINT i = 0; i < std::size(want); i++) controls &= std::fabs(got[i] - want[i]) < 0.02f;
        }
    }
    printf("\ncontrols failed: %u\n", !controls);
    return controls ? CONTROLS_HOLD : CONTROL_FAILED;
}
