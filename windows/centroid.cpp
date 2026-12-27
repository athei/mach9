// Where an input at the centroid is taken, under a sample mask.
//
//   centroid.exe [d3d11|d3d12] [warp]
//
// D3D11.3 3.5.5 has three rules: (1) the center when "all samples in the
// primitive are covered", (2) else the first covered sample, "after ANDing
// the coverage with the SampleMask", (3) without one the mask's first sample,
// or the center with a full mask. Rule 1 has two readings for a pixel that
// the primitive covers whole while the mask leaves samples out: the center,
// or a sample of the mask. The program does not judge between them. It draws
// one triangle, has the pixel shader store the place where its input was
// taken, and counts the places in each class of pixel:
//
//   whole               the triangle covers all samples
//   part, in mask       it covers some, and the mask has one of them
//   part, not in mask   it covers some, and the mask has none of them
//   uncovered           it covers none: a helper pixel
//
// The numbers count runs of the shader: one a pixel, or more in a shader that
// runs per sample. The form without a UAV reads the target instead and counts
// the pixels written: a run whose write is masked does not show there. s0, s1
// and so on are the samples of the standard pattern.
//
// "fits" names each place that explains every run of the class. A pixel that
// did not run itself is seen by its neighbour: ddx_fine and ddy_fine give the
// difference between the two. Where both ran, a line counts the derivatives
// that contradict the neighbour's own value; the places by neighbour of that
// draw are then no evidence.
//
// With SV_Position as the input two more lines say whether its z, and its w or
// 1 / w, are the primitive's at the place x and y name or at the center.
//
// With a shading rate the classes are of coarse pixels, and "(1, 0) s2" is
// sample 2 of the right pixel in the upper row. Another place is in pixels from
// the coarse pixel's corner. Where the shader ran for each pixel all the same,
// a line says so and the classes are of pixels.
//
// WARP (build 26100.33648, tier 1) differs there from the specification of
// variable-rate shading:
//
// - A mask that is not full turns coarse shading off on tier 1. WARP shades
//   coarse with mask 0xc all the same.
// - A centroid is the first covered sample, and SV_Position is at the center.
//   WARP takes both at the center of the coarse pixel with a full mask, and
//   with mask 0xc at that center plus the offset that sample 2 has from the
//   center of a pixel.
//
// With a forced sample count the mask moves no centroid and changes no
// SV_Coverage, as D3D11.3 3.5.6 says. WARP differs from it in two other points:
//
// - The shader runs "if any of the output sample locations is in the
//   SampleMask" (3.5.6.2). WARP runs one that writes a UAV without that. The
//   form without a UAV shows that nothing is written to the target then.
// - Without a target, a forced count of 0 is one sample, and the mask "does not
//   affect rasterization behavior at all" (3.5.6.4). WARP runs no pixel with a
//   mask that leaves out this sample.
//
// The controls: the coverage is the one computed here, a plain input is at
// the center, and with one sample or without a mask a centroid is where all
// readings have it. When one fails, the other lines prove nothing.
#include "measure.hpp"
#include <d3d12.h>
#include <cmath>
#include <functional>
#include <memory>

static constexpr UINT side = 64, pixels = side * side;

// The corners in 1/256 pixels. They are odd, so no edge meets a sample.
static constexpr int corners[3][2] = {{577, 15407}, {16139, 14005}, {3111, 739}};

static const char hlsl[] = R"hlsl(
struct Varyings {
#ifdef POSITION
  POSITION float4 position : SV_Position;
#else
  float4 position : SV_Position;
  MODIFIER float4 c : C;
#endif
};
struct Entry { uint runs, coverage; float2 place, right, down, snapped; };
RWStructuredBuffer<Entry> entries : register(u1); // 4 runs a pixel; the first counts them

Varyings vs(uint id : SV_VertexID) {
  const float2 corners[3] = {CORNERS};
  const float2 at = corners[id] / 256;
  Varyings v;
  v.position = float4(at.x / 32 - 1, 1 - at.y / 32, 0.5, 1);
#ifdef POSITION
  // In the window z is 0.125 + x / 128 + y / 256, and 1 / w is linear too.
  v.position = float4(v.position.xy, 0.125 + at.x / 128 + at.y / 256, 1) * float(1u << id);
#else
  v.c = float4(at, 0, 0);
#endif
  return v;
}

// c.zw is 0. It is added because the compiler evaluates all four components
// into a register whose others it may still need when only two are used.
float2 both(float4 c) { return c.xy + c.zw; }

float2 take(Varyings v) {
#if defined(POSITION)
  return v.position.xy;
#elif defined(EVALUATED)
  return both(EvaluateAttributeCentroid(v.c));
#else
  return v.c.xy;
#endif
}

#ifdef DRAWN
float4 ps(Varyings v) : SV_Target {
  return float4(take(v) - floor(v.position.xy), 0, 1);
}
#ifdef SINGLE
Texture2D<float4> drawn : register(t0);
#else
Texture2DMS<float4> drawn : register(t0);
#endif
[numthreads(8, 8, 1)] void cs(uint3 at : SV_DispatchThreadID) {
#ifdef SINGLE
  const uint samples = 1;
#else
  uint width, height, samples;
  drawn.GetDimensions(width, height, samples);
#endif
  Entry e = (Entry)0;
  for (uint s = 0; s < samples; s++) {
#ifdef SINGLE
    const float4 value = drawn.Load(int3(at.xy, 0));
#else
    const float4 value = drawn.Load(at.xy, s);
#endif
    if (value.w != 0 && !e.runs) {
      e.runs = 1;
      e.place = value.xy;
    }
  }
  entries[(at.y * 64 + at.x) * 4] = e;
}
#else
float4 ps(Varyings v
#ifndef COARSE // SV_Coverage turns coarse shading off on tier 1
          , uint coverage : SV_Coverage
#endif
#ifdef SAMPLED
          , uint s : SV_SampleIndex
#endif
) : SV_Target {
  const float2 c = take(v), origin = floor(v.position.xy);
  const float2 right = ddx_fine(c), down = ddy_fine(c);
  uint i = (uint(origin.y) * 64 + uint(origin.x)) * 4;
  uint before;
  InterlockedAdd(entries[i].runs, 1, before);
  if (before < 4) {
    i += before;
#ifndef COARSE
    entries[i].coverage = coverage;
#endif
    entries[i].place = c - origin;
    entries[i].right = right;
    entries[i].down = down;
#ifdef SNAPPED
    entries[i].snapped = both(EvaluateAttributeSnapped(v.c, int2(4, -4))) - origin;
#elif defined(POSITION)
    entries[i].snapped = v.position.zw;
#endif
  }
#ifdef SAMPLED
  return s; // D3D11 runs a shader that does not use the index once a pixel
#else
  return 1;
#endif
}
#endif
)hlsl";

struct Entry {
    UINT runs, coverage;
    float place[2], right[2], down[2], snapped[2]; // snapped: SV_Position's z and w in the forms with POSITION
};
static constexpr UINT slots = 4, entry_count = pixels * slots;

struct Form {
    const char *name;
    std::map<std::string, std::string> defines;
    bool centroid, drawn; // centroid: the place may be another one than the center
    unsigned sets;
};

// The forms a target is drawn with: every one, the ones that matter at the
// sample counts that only confirm the others, and the ones for conservative
// rasterization, for shading rates, for a forced sample count and for draws
// without targets.
enum { EVERY = 1, BRIEF = 2, CONSERVATIVE = 4, RATES = 8, FORCED = 16, NO_TARGET = 32 };

static const Form forms[] = {
    {"plain input", {{"MODIFIER", ""}}, false, false, EVERY | BRIEF | FORCED | NO_TARGET},
    {"centroid input", {{"MODIFIER", "centroid"}}, true, false,
     EVERY | BRIEF | CONSERVATIVE | FORCED | NO_TARGET},
    {"centroid input, no UAV", {{"MODIFIER", "centroid"}, {"DRAWN", "1"}}, true, true, EVERY | FORCED},
    {"centroid input, per sample", {{"MODIFIER", "centroid"}, {"SAMPLED", "1"}}, true, false, EVERY | CONSERVATIVE},
    {"EvaluateAttributeCentroid", {{"MODIFIER", ""}, {"EVALUATED", "1"}}, true, false,
     EVERY | BRIEF | CONSERVATIVE | FORCED | NO_TARGET},
    {"EvaluateAttributeCentroid, per sample", {{"MODIFIER", ""}, {"EVALUATED", "1"}, {"SAMPLED", "1"}}, true, false,
     CONSERVATIVE},
    {"centroid SV_Position", {{"POSITION", "centroid"}}, true, false,
     EVERY | BRIEF | CONSERVATIVE | FORCED | NO_TARGET},
    {"centroid SV_Position, per sample", {{"POSITION", "centroid"}, {"SAMPLED", "1"}}, true, false, CONSERVATIVE},
    {"SV_Position, per sample", {{"POSITION", ""}, {"SAMPLED", "1"}}, true, false, EVERY | BRIEF},
    {"sample SV_Position, per sample", {{"POSITION", "sample"}, {"SAMPLED", "1"}}, true, false, EVERY | BRIEF},
    {"centroid input beside EvaluateAttributeSnapped(4, -4)", {{"MODIFIER", "centroid"}, {"SNAPPED", "1"}}, true,
     false, EVERY},
    {"plain input, no SV_Coverage", {{"MODIFIER", ""}, {"COARSE", "1"}}, false, false, RATES},
    {"centroid input, no SV_Coverage", {{"MODIFIER", "centroid"}, {"COARSE", "1"}}, true, false, RATES},
    {"centroid SV_Position, no SV_Coverage", {{"POSITION", "centroid"}, {"COARSE", "1"}}, true, false, RATES},
};

// The size of a coarse pixel, or 0 where the draw sets no shading rate.
struct Rate {
    UINT width, height;
};

struct Draw {
    const Form &form;
    UINT samples, forced; // 0 samples: the draw has no target
    bool conservative;
    Rate rate;
    UINT mask;
};

// The shaders of a form, compiled once. single reads a target with 1 sample.
struct Code {
    ComPtr<ID3DBlob> vs, ps, cs, single;
};

static const Code &code_of(const Form &form)
{
    static std::map<const Form *, Code> all;
    Code &code = all[&form];
    if (!code.vs) {
        auto defines = form.defines;
        for (const auto &corner : corners)
            defines["CORNERS"] += (defines["CORNERS"].empty() ? "float2(" : ", float2(") + std::to_string(corner[0]) +
                                  ", " + std::to_string(corner[1]) + ")";
        code.vs = compile(hlsl, "vs", "vs_5_0", defines);
        code.ps = compile(hlsl, "ps", "ps_5_0", defines);
        if (form.drawn) {
            code.cs = compile(hlsl, "cs", "cs_5_0", defines);
            defines["SINGLE"] = "1";
            code.single = compile(hlsl, "cs", "cs_5_0", defines);
        }
    }
    return code;
}

struct Api {
    virtual ~Api() = default;
    virtual bool samples_supported(UINT samples) = 0;
    virtual bool forced_supported() = 0;
    virtual bool conservative_supported() = 0;
    virtual bool rates_supported() = 0;
    virtual std::vector<Entry> draw(const Draw &draw) = 0;
};

static constexpr DXGI_FORMAT format = DXGI_FORMAT_R32G32B32A32_FLOAT;

struct Api11 : Api, Device11 {
    explicit Api11(bool warp) : Device11(warp) {}

    bool samples_supported(UINT samples) override
    {
        UINT levels = 0;
        return SUCCEEDED(device->CheckMultisampleQualityLevels(format, samples, &levels)) && levels;
    }

    bool forced_supported() override { return level >= D3D_FEATURE_LEVEL_11_1; }

    bool conservative_supported() override
    {
        D3D11_FEATURE_DATA_D3D11_OPTIONS2 options{};
        return SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &options, sizeof(options))) &&
               options.ConservativeRasterizationTier;
    }

    bool rates_supported() override { return false; }

    std::vector<Entry> draw(const Draw &draw) override
    {
        const Code &code = code_of(draw.form);
        ComPtr<ID3D11VertexShader> vs;
        ComPtr<ID3D11PixelShader> ps;
        ComPtr<ID3D11RasterizerState> raster;
        ComPtr<ID3D11Texture2D> target;
        ComPtr<ID3D11Buffer> memory, staging;
        ComPtr<ID3D11RenderTargetView> rtv;
        ComPtr<ID3D11UnorderedAccessView> uav;
        D3D11_RASTERIZER_DESC1 raster_desc{};
        raster_desc.FillMode = D3D11_FILL_SOLID;
        raster_desc.CullMode = D3D11_CULL_NONE;
        raster_desc.DepthClipEnable = TRUE;
        raster_desc.ForcedSampleCount = draw.forced;
        D3D11_BUFFER_DESC memory_desc{entry_count * sizeof(Entry), D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0,
                                      D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(Entry)};
        CHECK(device->CreateVertexShader(code.vs->GetBufferPointer(), code.vs->GetBufferSize(), nullptr, &vs));
        CHECK(device->CreatePixelShader(code.ps->GetBufferPointer(), code.ps->GetBufferSize(), nullptr, &ps));
        if (draw.conservative) {
            ComPtr<ID3D11Device3> device3;
            ComPtr<ID3D11RasterizerState2> state;
            D3D11_RASTERIZER_DESC2 desc{};
            desc.FillMode = D3D11_FILL_SOLID;
            desc.CullMode = D3D11_CULL_NONE;
            desc.DepthClipEnable = TRUE;
            desc.ConservativeRaster = D3D11_CONSERVATIVE_RASTERIZATION_MODE_ON;
            CHECK(device.As(&device3));
            CHECK(device3->CreateRasterizerState2(&desc, &state));
            raster = state;
        } else {
            ComPtr<ID3D11RasterizerState1> state;
            CHECK(device->CreateRasterizerState1(&raster_desc, &state));
            raster = state;
        }
        if (draw.samples) {
            const D3D11_TEXTURE2D_DESC desc{side, side, 1, 1, format, {draw.samples, 0}, D3D11_USAGE_DEFAULT,
                                            D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
            const float black[4]{};
            CHECK(device->CreateTexture2D(&desc, nullptr, &target));
            CHECK(device->CreateRenderTargetView(target.Get(), nullptr, &rtv));
            context->ClearRenderTargetView(rtv.Get(), black);
        }
        CHECK(device->CreateBuffer(&memory_desc, nullptr, &memory));
        CHECK(device->CreateUnorderedAccessView(memory.Get(), nullptr, &uav));
        memory_desc.Usage = D3D11_USAGE_STAGING;
        memory_desc.BindFlags = 0;
        memory_desc.MiscFlags = 0;
        memory_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        CHECK(device->CreateBuffer(&memory_desc, nullptr, &staging));

        const UINT zeros[4]{}, keep = ~0u;
        const D3D11_VIEWPORT viewport{0, 0, side, side, 0, 1};
        context->ClearUnorderedAccessViewUint(uav.Get(), zeros);
        context->RSSetState(raster.Get());
        context->RSSetViewports(1, &viewport);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        if (draw.form.drawn)
            context->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
        else
            context->OMSetRenderTargetsAndUnorderedAccessViews(rtv ? 1 : 0, rtv ? rtv.GetAddressOf() : nullptr,
                                                               nullptr, 1, 1, uav.GetAddressOf(), &keep);
        // The default has the depth test on, which a forced sample count forbids.
        CD3D11_DEPTH_STENCIL_DESC depth_desc{D3D11_DEFAULT};
        depth_desc.DepthEnable = FALSE;
        ComPtr<ID3D11DepthStencilState> depth;
        CHECK(device->CreateDepthStencilState(&depth_desc, &depth));
        context->OMSetDepthStencilState(depth.Get(), 0);
        context->OMSetBlendState(nullptr, nullptr, draw.mask);
        context->VSSetShader(vs.Get(), nullptr, 0);
        context->PSSetShader(ps.Get(), nullptr, 0);
        context->Draw(3, 0);
        context->ClearState();
        if (draw.form.drawn) {
            ComPtr<ID3D11ComputeShader> cs;
            ComPtr<ID3D11ShaderResourceView> srv;
            ID3DBlob *const reader = (draw.samples == 1 ? code.single : code.cs).Get();
            CHECK(device->CreateComputeShader(reader->GetBufferPointer(), reader->GetBufferSize(), nullptr, &cs));
            CHECK(device->CreateShaderResourceView(target.Get(), nullptr, &srv));
            context->CSSetShader(cs.Get(), nullptr, 0);
            context->CSSetShaderResources(0, 1, srv.GetAddressOf());
            context->CSSetUnorderedAccessViews(1, 1, uav.GetAddressOf(), nullptr);
            context->Dispatch(side / 8, side / 8, 1);
            context->ClearState();
        }
        std::vector<Entry> entries(entry_count);
        D3D11_MAPPED_SUBRESOURCE mapped;
        context->CopyResource(staging.Get(), memory.Get());
        CHECK(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
        memcpy(entries.data(), mapped.pData, entry_count * sizeof(Entry));
        context->Unmap(staging.Get(), 0);
        return entries;
    }
};

struct Api12 : Api {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12RootSignature> signature;
    ComPtr<ID3D12DescriptorHeap> targets, views;
    ComPtr<ID3D12Fence> fence;
    UINT64 submitted = 0;
    bool conservative = false, rates = false;

    explicit Api12(bool warp)
    {
        ComPtr<IDXGIFactory4> factory;
        ComPtr<IDXGIAdapter> adapter;
        CHECK(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
        if (warp)
            CHECK(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
        else
            CHECK(factory->EnumAdapters(0, &adapter));
        print_adapter(adapter.Get(), warp);
        CHECK(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)));

        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_12_0,
                                            D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_2};
        D3D12_FEATURE_DATA_FEATURE_LEVELS level{ARRAYSIZE(levels), levels, {}};
        D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
        device->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS, &level, sizeof(level));
        device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options));
        D3D12_FEATURE_DATA_D3D12_OPTIONS6 options6{};
        device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS6, &options6, sizeof(options6));
        conservative = options.ConservativeRasterizationTier != D3D12_CONSERVATIVE_RASTERIZATION_TIER_NOT_SUPPORTED;
        rates = options6.VariableShadingRateTier != D3D12_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED;
        printf("# D3D12 feature level %#x, output-merger logic operations %d, conservative rasterization tier %d, "
               "variable-rate shading tier %d\n",
               level.MaxSupportedFeatureLevel, options.OutputMergerLogicOp, options.ConservativeRasterizationTier,
               options6.VariableShadingRateTier);
        print_version("d3d12.dll");
        print_version("D3D12Core.dll");
        if (warp) print_version("d3d10warp.dll");

        const D3D12_COMMAND_QUEUE_DESC queue_desc{};
        const D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
        D3D12_ROOT_PARAMETER parameters[2]{};
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        parameters[0].Descriptor.ShaderRegister = 1;
        parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameters[1].DescriptorTable = {1, &range};
        const D3D12_ROOT_SIGNATURE_DESC signature_desc{2, parameters, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ComPtr<ID3DBlob> blob, errors;
        CHECK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
        CHECK(D3D12SerializeRootSignature(&signature_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors));
        CHECK(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                          IID_PPV_ARGS(&signature)));
        const D3D12_DESCRIPTOR_HEAP_DESC targets_desc{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1,
                                                      D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        const D3D12_DESCRIPTOR_HEAP_DESC views_desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1,
                                                    D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
        CHECK(device->CreateDescriptorHeap(&targets_desc, IID_PPV_ARGS(&targets)));
        CHECK(device->CreateDescriptorHeap(&views_desc, IID_PPV_ARGS(&views)));
        CHECK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    }

    bool samples_supported(UINT samples) override
    {
        D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS data{format, samples,
                                                           D3D12_MULTISAMPLE_QUALITY_LEVELS_FLAG_NONE, 0};
        return SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &data, sizeof(data))) &&
               data.NumQualityLevels;
    }

    bool forced_supported() override { return true; }
    bool conservative_supported() override { return conservative; }
    bool rates_supported() override { return rates; }

    ComPtr<ID3D12Resource> create(D3D12_HEAP_TYPE heap, const D3D12_RESOURCE_DESC &desc, D3D12_RESOURCE_STATES state)
    {
        const D3D12_HEAP_PROPERTIES properties{heap, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
        ComPtr<ID3D12Resource> resource;
        CHECK(device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr,
                                              IID_PPV_ARGS(&resource)));
        return resource;
    }

    std::vector<Entry> draw(const Draw &draw) override
    {
        const Code &code = code_of(draw.form);
        const UINT64 size = entry_count * sizeof(Entry);
        D3D12_RESOURCE_DESC memory_desc{D3D12_RESOURCE_DIMENSION_BUFFER, 0, size, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0},
                                        D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
        ComPtr<ID3D12Resource> target;
        // A new buffer of the default heap holds zeros.
        const auto memory = create(D3D12_HEAP_TYPE_DEFAULT, memory_desc, D3D12_RESOURCE_STATE_COMMON);
        memory_desc.Flags = D3D12_RESOURCE_FLAG_NONE;
        const auto staging = create(D3D12_HEAP_TYPE_READBACK, memory_desc, D3D12_RESOURCE_STATE_COPY_DEST);

        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = signature.Get();
        desc.VS = {code.vs->GetBufferPointer(), code.vs->GetBufferSize()};
        desc.PS = {code.ps->GetBufferPointer(), code.ps->GetBufferSize()};
        desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        desc.SampleMask = draw.mask;
        desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.RasterizerState.DepthClipEnable = TRUE;
        desc.RasterizerState.ForcedSampleCount = draw.forced;
        desc.RasterizerState.ConservativeRaster = draw.conservative ? D3D12_CONSERVATIVE_RASTERIZATION_MODE_ON
                                                                    : D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = draw.samples ? 1 : 0;
        desc.RTVFormats[0] = draw.samples ? format : DXGI_FORMAT_UNKNOWN;
        desc.SampleDesc.Count = draw.samples ? draw.samples : 1;
        ComPtr<ID3D12PipelineState> pipeline, reader;
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> list;
        CHECK(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pipeline)));
        CHECK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
        CHECK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), pipeline.Get(),
                                        IID_PPV_ARGS(&list)));

        const D3D12_VIEWPORT viewport{0, 0, side, side, 0, 1};
        const D3D12_RECT scissor{0, 0, side, side};
        if (draw.samples) {
            const D3D12_RESOURCE_DESC target_desc{D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, side, side, 1, 1, format,
                                                  {draw.samples, 0}, D3D12_TEXTURE_LAYOUT_UNKNOWN,
                                                  D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
            const auto rtv = targets->GetCPUDescriptorHandleForHeapStart();
            const float black[4]{};
            target = create(D3D12_HEAP_TYPE_DEFAULT, target_desc, D3D12_RESOURCE_STATE_RENDER_TARGET);
            device->CreateRenderTargetView(target.Get(), nullptr, rtv);
            list->ClearRenderTargetView(rtv, black, 0, nullptr);
            list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        }
        list->SetGraphicsRootSignature(signature.Get());
        list->SetGraphicsRootUnorderedAccessView(0, memory->GetGPUVirtualAddress());
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &scissor);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        if (draw.rate.width) {
            ComPtr<ID3D12GraphicsCommandList5> list5;
            CHECK(list.As(&list5));
            list5->RSSetShadingRate(D3D12_SHADING_RATE(D3D12_MAKE_COARSE_SHADING_RATE(draw.rate.width / 2,
                                                                                      draw.rate.height / 2)),
                                    nullptr);
        }
        list->DrawInstanced(3, 1, 0, 0);

        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        if (draw.form.drawn) {
            D3D12_COMPUTE_PIPELINE_STATE_DESC reader_desc{};
            ID3D12DescriptorHeap *const heaps[] = {views.Get()};
            reader_desc.pRootSignature = signature.Get();
            ID3DBlob *const reader_code = (draw.samples == 1 ? code.single : code.cs).Get();
            reader_desc.CS = {reader_code->GetBufferPointer(), reader_code->GetBufferSize()};
            CHECK(device->CreateComputePipelineState(&reader_desc, IID_PPV_ARGS(&reader)));
            device->CreateShaderResourceView(target.Get(), nullptr, views->GetCPUDescriptorHandleForHeapStart());
            barrier.Transition = {target.Get(), 0, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
            list->ResourceBarrier(1, &barrier);
            list->SetDescriptorHeaps(1, heaps);
            list->SetPipelineState(reader.Get());
            list->SetComputeRootSignature(signature.Get());
            list->SetComputeRootUnorderedAccessView(0, memory->GetGPUVirtualAddress());
            list->SetComputeRootDescriptorTable(1, views->GetGPUDescriptorHandleForHeapStart());
            list->Dispatch(side / 8, side / 8, 1);
        }
        barrier.Transition = {memory.Get(), 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                              D3D12_RESOURCE_STATE_COPY_SOURCE};
        list->ResourceBarrier(1, &barrier);
        list->CopyResource(staging.Get(), memory.Get());
        CHECK(list->Close());

        ID3D12CommandList *const lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
        CHECK(queue->Signal(fence.Get(), ++submitted));
        CHECK(fence->SetEventOnCompletion(submitted, nullptr));
        CHECK(device->GetDeviceRemovedReason());
        std::vector<Entry> entries(entry_count);
        void *mapped;
        CHECK(staging->Map(0, nullptr, &mapped));
        memcpy(entries.data(), mapped, size);
        staging->Unmap(0, nullptr);
        return entries;
    }
};

// The standard patterns (D3D11.3 19.2.4.1), in 1/16 pixels from the corner.
static std::vector<std::pair<int, int>> pattern(UINT samples)
{
    switch (samples) {
    case 1: return {{8, 8}};
    case 2: return {{12, 12}, {4, 4}};
    case 4: return {{6, 2}, {14, 6}, {2, 10}, {10, 14}};
    default: return {{9, 5}, {7, 11}, {13, 9}, {5, 3}, {3, 13}, {1, 7}, {11, 15}, {15, 1}};
    }
}

// The coverage of each pixel, from the triangle's edges.
static std::vector<UINT> cover(UINT samples)
{
    const auto places = pattern(samples);
    std::vector<UINT> covered(pixels);
    for (UINT p = 0; p < pixels; p++)
        for (UINT s = 0; s < samples; s++) {
            const long long x = (p % side) * 256 + places[s].first * 16, y = (p / side) * 256 + places[s].second * 16;
            unsigned positive = 0;
            for (unsigned e = 0; e < 3; e++) {
                const auto &a = corners[e], &b = corners[(e + 1) % 3];
                const long long edge = (b[0] - a[0]) * (y - a[1]) - (b[1] - a[1]) * (x - a[0]);
                if (!edge) stop("an edge meets a sample");
                positive += edge > 0;
            }
            if (positive == 0 || positive == 3) covered[p] |= 1u << s;
        }
    return covered;
}

// The z and the 1 / w that the vertex shader of the forms with POSITION gives a
// place in the window.
static std::pair<double, double> depth_at(double x, double y)
{
    double rcp = 0, area = 0;
    for (unsigned v = 0; v < 3; v++) {
        const auto &a = corners[(v + 1) % 3], &b = corners[(v + 2) % 3];
        const double weight = (b[0] - a[0]) * (y * 256 - a[1]) - (b[1] - a[1]) * (x * 256 - a[0]);
        rcp += weight / (1u << v);
        area += weight;
    }
    return {0.125 + x / 128 + y / 256, rcp / area};
}

// Which of the two places has the value.
static std::string place_of(double value, double own, double center)
{
    const bool is_own = std::fabs(value - own) < 5e-5, is_center = std::fabs(value - center) < 5e-5;
    return is_own && is_center ? "both" : is_own ? "x and y" : is_center ? "center" : "neither";
}

static unsigned failed_controls;

static void control(bool holds, const char *what)
{
    if (holds) return;
    printf("  CONTROL FAILED: %s\n", what);
    failed_controls++;
}

// The places of one class of pixel, and which rule explains all of them.
struct Places {
    enum { CENTER, COVERED, COVERED_IN_MASK, MASK, RULES };
    unsigned count = 0, fits[RULES]{};
    Tally seen;

    void add(float x, float y, UINT samples, UINT covered, UINT mask)
    {
        const auto places = pattern(samples);
        const float x16 = x * 16, y16 = y * 16;
        auto is = [&](int px, int py) { return std::fabs(x16 - px) < 0.125f && std::fabs(y16 - py) < 0.125f; };
        auto is_first = [&](UINT bits) {
            return bits && is(places[__builtin_ctz(bits)].first, places[__builtin_ctz(bits)].second);
        };
        const UINT all = (1u << samples) - 1;
        std::string name;
        for (UINT s = 0; s < samples && samples > 1; s++)
            if (is(places[s].first, places[s].second)) name = "s" + std::to_string(s);
        if (is(8, 8)) name = "center";
        if (name.empty()) {
            char text[48];
            snprintf(text, sizeof(text), "(%.2f, %.2f)", x, y);
            name = text;
        }
        seen.add(name);
        count++;
        fits[CENTER] += is(8, 8);
        fits[COVERED] += is_first(covered);
        fits[COVERED_IN_MASK] += is_first(covered & mask);
        fits[MASK] += is_first(mask & all);
    }

    bool fit(int rule) const { return fits[rule] == count; }

    void print(const char *what) const
    {
        static const char *const names[RULES] = {"center", "first covered", "first covered in the mask",
                                                 "first of the mask"};
        std::string fitting;
        if (!count) return;
        for (int rule = 0; rule < RULES; rule++)
            if (fit(rule)) fitting += (fitting.empty() ? "" : "; ") + std::string(names[rule]);
        printf("  %-34s %4u: %s | fits %s\n", what, count, seen.text().c_str(),
               fitting.empty() ? "none" : fitting.c_str());
    }
};

enum Class { WHOLE, PART_IN_MASK, PART_NOT_IN_MASK, UNCOVERED, CLASSES };
static const char *const class_names[CLASSES] = {"whole", "part, in mask", "part, not in mask", "uncovered"};

// Whether each coarse pixel that is covered whole ran once.
static bool ran_coarse(const Draw &draw, const std::vector<Entry> &entries, const std::vector<UINT> &covered)
{
    const UINT all = (1u << draw.samples) - 1;
    for (UINT p = 0; p < pixels; p++) {
        if (p % side % draw.rate.width || p / side % draw.rate.height) continue;
        bool whole = true;
        UINT runs = 0;
        for (UINT y = 0; y < draw.rate.height; y++)
            for (UINT x = 0; x < draw.rate.width; x++) {
                whole = whole && covered[p + y * side + x] == all;
                runs += entries[(p + y * side + x) * slots].runs;
            }
        if (whole && runs != 1) return false;
    }
    return true;
}

// The places in a draw that ran once a coarse pixel. The specification names
// the first covered sample and not the order of the pixels, so both are tried.
static void measure_coarse(const Draw &draw, const std::vector<Entry> &entries, const std::vector<UINT> &covered)
{
    enum { CENTER, BY_PIXEL, BY_SAMPLE, ORDERS };
    static const char *const names[ORDERS] = {"center", "first covered in the mask, pixel by pixel",
                                              "first covered in the mask, sample by sample"};
    const auto places = pattern(draw.samples);
    const UINT width = draw.rate.width, height = draw.rate.height, all = (1u << draw.samples) - 1;
    Tally seen[CLASSES], runs[CLASSES];
    unsigned sizes[CLASSES]{}, count[CLASSES]{}, fits[CLASSES][ORDERS]{};
    for (UINT p = 0; p < pixels; p++) {
        if (p % side % width || p / side % height) continue;
        bool whole = true, part = false, in_mask = false;
        UINT ran = 0;
        float at[2]{};
        // The first covered sample in either order, and its rank there.
        UINT best[ORDERS]{~0u, ~0u, ~0u};
        float first[ORDERS][2]{{width * 8.0f, height * 8.0f}, {-1, -1}, {-1, -1}};
        std::string name;
        for (UINT i = 0; i < width * height; i++) {
            const UINT x = i % width, y = i / width, q = p + y * side + x;
            const Entry &e = entries[q * slots];
            whole = whole && covered[q] == all;
            part = part || covered[q];
            in_mask = in_mask || covered[q] & draw.mask;
            ran += e.runs;
            if (e.runs) {
                at[0] = (float(x) + e.place[0]) * 16;
                at[1] = (float(y) + e.place[1]) * 16;
            }
            for (UINT s = 0; s < draw.samples; s++) {
                if (!(covered[q] & draw.mask & 1u << s)) continue;
                const UINT rank[ORDERS]{0, i * draw.samples + s, s * width * height + i};
                for (const int order : {BY_PIXEL, BY_SAMPLE})
                    if (rank[order] < best[order]) {
                        best[order] = rank[order];
                        first[order][0] = float(x * 16 + UINT(places[s].first));
                        first[order][1] = float(y * 16 + UINT(places[s].second));
                    }
            }
        }
        const Class kind = !part ? UNCOVERED : whole ? WHOLE : in_mask ? PART_IN_MASK : PART_NOT_IN_MASK;
        auto is = [&](float x, float y) { return std::fabs(at[0] - x) < 0.125f && std::fabs(at[1] - y) < 0.125f; };
        sizes[kind]++;
        if (!ran) continue;
        runs[kind].add(std::to_string(ran) + "x");
        count[kind]++;
        for (int order = 0; order < ORDERS; order++) fits[kind][order] += is(first[order][0], first[order][1]);
        for (UINT i = 0; i < width * height * draw.samples; i++) {
            const UINT x = i / draw.samples % width, y = i / draw.samples / width, s = i % draw.samples;
            if (is(float(x * 16 + UINT(places[s].first)), float(y * 16 + UINT(places[s].second))))
                name = "(" + std::to_string(x) + ", " + std::to_string(y) + ") s" + std::to_string(s);
        }
        if (is(first[CENTER][0], first[CENTER][1])) name = "center";
        if (name.empty()) {
            char place[48];
            snprintf(place, sizeof(place), "(%.3f, %.3f)", at[0] / 16, at[1] / 16);
            name = place;
        }
        seen[kind].add(name);
    }
    for (int kind = 0; kind < CLASSES; kind++) {
        std::string fitting;
        if (!sizes[kind] || (kind == UNCOVERED && !count[kind])) continue;
        for (int order = 0; order < ORDERS && count[kind]; order++)
            if (fits[kind][order] == count[kind]) fitting += (fitting.empty() ? "" : "; ") + std::string(names[order]);
        printf("  %-17s %4u: %s | fits %s | runs %s\n", class_names[kind], sizes[kind], seen[kind].text().c_str(),
               fitting.empty() ? "none" : fitting.c_str(), runs[kind].text().c_str());
    }
    control(!count[UNCOVERED], "an uncovered coarse pixel stored a value");
    if (!draw.form.centroid)
        for (int kind = 0; kind < CLASSES; kind++)
            control(fits[kind][CENTER] == count[kind], "a place is not the center of the coarse pixel");
}

static void measure(Api &api, const char *name, const Draw &draw)
{
    // The rasterizer's samples are the ones that the centroid is among. Without
    // a target and a forced count it has one.
    const UINT target_samples = draw.samples ? draw.samples : 1;
    const UINT samples = draw.forced ? draw.forced : target_samples, all = (1u << samples) - 1;
    const bool unmasked = (draw.mask & all) == all;
    const auto covered = cover(samples);
    if (draw.samples)
        printf("\n%s, %u samples", name, draw.samples);
    else
        printf("\n%s, no target", name);
    if (draw.forced) printf(", forced %u", draw.forced);
    if (draw.conservative) printf(", conservative");
    if (draw.rate.width) printf(", rate %ux%u", draw.rate.width, draw.rate.height);
    printf(", mask %#x, %s\n", draw.mask, draw.form.name);
    const auto entries = api.draw(draw);
    if (draw.rate.width * draw.rate.height > 1) {
        if (ran_coarse(draw, entries, covered)) return measure_coarse(draw, entries, covered);
        printf("  not shaded at this rate: the shader ran for each pixel\n");
    }

    auto class_of = [&](UINT p) {
        return !covered[p] ? UNCOVERED : covered[p] == all ? WHOLE : covered[p] & draw.mask ? PART_IN_MASK
                                                                                            : PART_NOT_IN_MASK;
    };
    Places own[CLASSES], neighbours[CLASSES];
    Tally runs[CLASSES], snapped, other_coverage, z, w, rcp_w;
    unsigned sizes[CLASSES]{}, ran = 0, coverage_plain = 0, coverage_masked = 0, compared = 0, contradictions = 0;
    for (UINT p = 0; p < pixels; p++) {
        const Entry &e = entries[p * slots];
        const Class kind = class_of(p);
        const UINT x = p % side, y = p / side;
        sizes[kind]++;
        if (!e.runs) continue;
        runs[kind].add(std::to_string(e.runs) + "x");
        for (UINT run = 0; run < e.runs && run < slots; run++) {
            const Entry &r = entries[p * slots + run];
            char text[48];
            ran++;
            coverage_plain += r.coverage == covered[p];
            coverage_masked += r.coverage == (covered[p] & draw.mask);
            own[kind].add(r.place[0], r.place[1], samples, covered[p], draw.mask);
            snprintf(text, sizeof(text), "%#x", r.coverage);
            if (r.coverage != covered[p] && r.coverage != (covered[p] & draw.mask)) other_coverage.add(text);
            snprintf(text, sizeof(text), "(%.2f, %.2f)", r.snapped[0], r.snapped[1]);
            snapped.add(text);
            const auto own_depth = depth_at(x + r.place[0], y + r.place[1]), center_depth = depth_at(x + 0.5, y + 0.5);
            z.add(place_of(r.snapped[0], own_depth.first, center_depth.first));
            w.add(place_of(1 / r.snapped[1], own_depth.second, center_depth.second));
            rcp_w.add(place_of(r.snapped[1], own_depth.second, center_depth.second));
        }
        if (draw.form.drawn) continue;
        for (UINT down = 0; down < 2; down++) {
            const UINT other = down ? x + (y ^ 1) * side : (x ^ 1) + y * side;
            const float *slope = down ? e.down : e.right;
            const float sign = (down ? y : x) & 1 ? -1.0f : 1.0f;
            const float ox = float(x) + e.place[0] + sign * slope[0] - float(other % side);
            const float oy = float(y) + e.place[1] + sign * slope[1] - float(other / side);
            const Entry &o = entries[other * slots];
            if (!o.runs) {
                neighbours[class_of(other)].add(ox, oy, samples, covered[other], draw.mask);
                continue;
            }
            compared++;
            contradictions += std::fabs(ox - o.place[0]) > 0.01f || std::fabs(oy - o.place[1]) > 0.01f;
        }
    }
    for (int kind = 0; kind < CLASSES; kind++) {
        own[kind].print(class_names[kind]);
        neighbours[kind].print((std::string(class_names[kind]) + ", by neighbour").c_str());
    }
    std::string executed;
    for (int kind = 0; kind < (draw.conservative ? CLASSES : UNCOVERED); kind++)
        if (sizes[kind])
            executed += std::string(executed.empty() ? "" : "; ") + class_names[kind] + " of " +
                        std::to_string(sizes[kind]) + ": " + runs[kind].text();
    printf("  %s: %s\n", draw.form.drawn ? "pixels written" : "runs per pixel", executed.c_str());
    const bool has_coverage = !draw.form.drawn && !draw.form.defines.count("COARSE");
    if (contradictions)
        printf("  derivatives that contradict the neighbour's own value: %u of %u\n", contradictions, compared);
    if (has_coverage) {
        printf("  SV_Coverage of %u: the primitive's %u, with the mask %u", ran, coverage_plain, coverage_masked);
        if (!other_coverage.counts.empty()) printf(", neither: %s", other_coverage.text().c_str());
        printf("\n");
    }
    if (draw.form.defines.count("POSITION")) {
        printf("  SV_Position.z is the one at: %s\n", z.text().c_str());
        printf("  SV_Position.w is w at: %s, 1 / w at: %s\n", w.text().c_str(), rcp_w.text().c_str());
    }
    if (draw.form.defines.count("SNAPPED")) printf("  evaluated at (4, -4): %s\n", snapped.text().c_str());

    // What no reading of the rules disputes.
    const bool sampled = draw.form.defines.count("SAMPLED");
    control(ran || !(draw.mask & ((1u << target_samples) - 1)), "no pixel ran");
    if (draw.conservative) {
        control(own[UNCOVERED].count, "conservative rasterization adds no pixel");
        return;
    }
    control(!own[UNCOVERED].count, "an uncovered pixel stored a value");
    if (!draw.form.centroid || samples == 1)
        for (const Places &places : own) control(places.fit(Places::CENTER), "a place is not the center");
    if (sampled) return;
    if (!draw.form.centroid) control(!contradictions, "a derivative contradicts the neighbour's own value");
    if (!unmasked) return;
    if (has_coverage && !draw.forced) control(coverage_plain == ran, "SV_Coverage is not the computed coverage");
    if (!draw.form.centroid) return;
    control(own[WHOLE].count == sizes[WHOLE] && own[WHOLE].fit(Places::CENTER),
            "without a mask a whole pixel's centroid is not the center");
    control(own[PART_IN_MASK].count == sizes[PART_IN_MASK] && own[PART_IN_MASK].fit(Places::COVERED),
            "without a mask a partly covered pixel's centroid is not the first covered sample");
}

static void measure_api(Api &api, const char *name)
{
    static const struct {
        UINT samples, forced;
        unsigned set;
        std::vector<UINT> masks;
    } targets[] = {
        {1, 0, EVERY, {~0u}},
        // 0x10 has no sample of the target.
        {4, 0, EVERY, {~0u, 0xf, 0x6, 0x8, 0xc, 0x1, 0x10}},
        {2, 0, BRIEF, {~0u, 0x2}},
        {8, 0, BRIEF, {~0u, 0x66, 0x80}},
        // 0x2 has no sample of the target, but one of the rasterizer's. 0x10 has
        // none of either with 4 samples.
        {1, 4, FORCED, {~0u, 0x1, 0x2, 0x10}},
        {1, 8, FORCED, {~0u, 0x1, 0x2}},
        {0, 4, NO_TARGET, {~0u, 0xf, 0x1, 0x2, 0x8, 0x10}},
        {0, 0, NO_TARGET, {~0u, 0x1, 0x2, 0x10}},
        {4, 0, CONSERVATIVE, {~0u, 0xc}},
        {4, 0, RATES, {~0u, 0xc}},
    };
    static const std::vector<Rate> none = {{0, 0}}, rates = {{1, 1}, {1, 2}, {2, 1}, {2, 2}};
    for (const auto &target : targets) {
        if (target.samples > 1 && !api.samples_supported(target.samples)) {
            printf("\nnot run: %s has no %u samples for this format\n", name, target.samples);
            continue;
        }
        if (target.forced && !api.forced_supported()) {
            printf("\nnot run: %s has no forced sample count at this feature level\n", name);
            continue;
        }
        const bool conservative = target.set == CONSERVATIVE;
        if (conservative && !api.conservative_supported()) {
            printf("\nnot run: %s has no conservative rasterization\n", name);
            continue;
        }
        if (target.set == RATES && !api.rates_supported()) {
            printf("\nnot run: %s has no variable-rate shading\n", name);
            continue;
        }
        for (const Rate &rate : target.set == RATES ? rates : none)
            for (const Form &form : forms) {
                if (!(form.sets & target.set)) continue;
                for (const UINT mask : target.masks)
                    measure(api, name, {form, target.samples, target.forced, conservative, rate, mask});
            }
    }
}

int main(int argc, char **argv)
{
    bool warp = false, d3d11 = true, d3d12 = true;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "warp")) warp = true;
        if (!strcmp(argv[i], "d3d11")) d3d12 = false;
        if (!strcmp(argv[i], "d3d12")) d3d11 = false;
    }
    print_windows();
    print_version("d3dcompiler_47.dll");
    // Also those of cases that this device cannot run.
    for (const Form &form : forms) code_of(form);
    if (d3d11) {
        Api11 api(warp);
        measure_api(api, "D3D11");
    }
    if (d3d12) {
        Api12 api(warp);
        measure_api(api, "D3D12");
    }
    printf("\ncontrols failed: %u\n", failed_controls);
    return failed_controls ? CONTROL_FAILED : CONTROLS_HOLD;
}
