// How ResolveSubresource averages the samples of a typeless target when the
// format it names is not that of the render target view.
//
//   resolve.exe [warp]
//
// A sample mask lets a white triangle into half of the samples of a pixel, the
// others stay 0. An average of the stored values is 128 of 255 in all four
// channels. An average in linear space, as an sRGB format asks for, is 188 in
// red, green and blue. White and black are stored alike in both formats, so
// the view alone changes nothing.
//
// Each case runs with the resolve right behind the draw and with a Flush
// between them, as a driver may resolve at the end of the pass that drew.
//
// The controls are the cases with UNORM for both.
#include "measure.hpp"

static const char hlsl[] = R"hlsl(
float4 vs(uint id : SV_VertexID) : SV_Position { return float4(id == 2 ? 3 : -1, id == 1 ? 3 : -1, 0.5, 1); }
float4 ps() : SV_Target { return 1; }
)hlsl";

int main(int argc, char **argv)
{
    static constexpr UINT side = 4;
    static const struct {
        const char *name;
        DXGI_FORMAT format;
    } formats[] = {{"UNORM", DXGI_FORMAT_R8G8B8A8_UNORM}, {"UNORM_SRGB", DXGI_FORMAT_R8G8B8A8_UNORM_SRGB}};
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
    D3D11_BLEND_DESC blend_desc{};
    blend_desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ComPtr<ID3D11BlendState> blend;
    CHECK(device->CreateBlendState(&blend_desc, &blend));
    D3D11_TEXTURE2D_DESC desc{side, side, 1, 1, DXGI_FORMAT_R8G8B8A8_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT,
                              D3D11_BIND_SHADER_RESOURCE};
    ComPtr<ID3D11Texture2D> result, staging;
    CHECK(device->CreateTexture2D(&desc, nullptr, &result));
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(device->CreateTexture2D(&desc, nullptr, &staging));

    bool controls = true;
    for (const UINT samples : {2u, 4u, 8u}) {
        UINT quality = 0;
        CHECK(device->CheckMultisampleQualityLevels(formats[0].format, samples, &quality));
        if (!quality) {
            printf("%u samples: not supported\n", samples);
            continue;
        }
        const D3D11_TEXTURE2D_DESC target_desc{side, side, 1, 1, DXGI_FORMAT_R8G8B8A8_TYPELESS, {samples, 0},
                                               D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET};
        for (const auto &view : formats)
            for (const auto &resolve : formats)
                for (const bool flush : {false, true}) {
                    const float zero[4]{};
                    const D3D11_VIEWPORT viewport{0, 0, side, side, 0, 1};
                    D3D11_RENDER_TARGET_VIEW_DESC view_desc{};
                    view_desc.Format = view.format;
                    view_desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS;
                    ComPtr<ID3D11Texture2D> target;
                    ComPtr<ID3D11RenderTargetView> rtv;
                    CHECK(device->CreateTexture2D(&target_desc, nullptr, &target));
                    CHECK(device->CreateRenderTargetView(target.Get(), &view_desc, &rtv));
                    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    context->VSSetShader(vs.Get(), nullptr, 0);
                    context->PSSetShader(ps.Get(), nullptr, 0);
                    context->RSSetViewports(1, &viewport);
                    context->OMSetBlendState(blend.Get(), nullptr, (1u << samples / 2) - 1);
                    context->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
                    context->ClearRenderTargetView(rtv.Get(), zero);
                    context->Draw(3, 0);
                    if (flush) context->Flush();
                    context->ResolveSubresource(result.Get(), 0, target.Get(), 0, resolve.format);
                    context->CopyResource(staging.Get(), result.Get());
                    D3D11_MAPPED_SUBRESOURCE mapped;
                    CHECK(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
                    BYTE got[4];
                    memcpy(got, mapped.pData, sizeof(got));
                    context->Unmap(staging.Get(), 0);
                    context->ClearState();
                    printf("%u samples, %s view, resolve as %s%s: %u %u %u %u\n", samples, view.name, resolve.name,
                           flush ? ", after a Flush" : "", got[0], got[1], got[2], got[3]);
                    if (&view == formats && &resolve == formats)
                        for (const BYTE value : got) controls &= value >= 127 && value <= 128;
                }
    }
    printf("\ncontrols failed: %u\n", !controls);
    return controls ? CONTROLS_HOLD : CONTROL_FAILED;
}
