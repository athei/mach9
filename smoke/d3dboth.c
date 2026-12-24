/* The program bundle-wine.sh builds to check that one process can use D3D11 and
 * D3D12 at the same time, each with a swapchain on a window of its own, as
 * games do that create a D3D11 device beside their D3D12 one. On the trees of
 * dxmt-mullion D3D11 is DXMT's and D3D12 Mullion's, and both swapchains come
 * from DXMT's dxgi.dll.
 *
 * The argument says which API is loaded and gets its device first, 11 or 12.
 * That API is also the first to run a compute shader with a loop and branches,
 * whose results the program checks. The other API follows, and both do it again
 * with a second shader. Each API's shader compiler is in its host library and
 * links an LLVM of its own: where the two share a function, compiling fails.
 * With warm shader caches nothing is compiled, so the caller gives it empty
 * ones. The program then presents frames of both in turn. In each frame it clears the
 * back buffer to a color of the API's own and reads a pixel back. It resizes
 * both swapchains, presents again, releases the D3D12 swapchain, makes another
 * on the same window and presents a third time. The last line it prints names
 * the first API.
 *
 * It exits with 0, or with 1 for a wrong argument, 2 for a DLL or function that
 * is missing, 3 for a window, 11 for a failure of D3D11 and 12 for one of
 * D3D12; the line it prints says which call failed. */

#define COBJMACROS
#define WIDL_C_INLINE_WRAPPERS
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <initguid.h>
#include <d3d11.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>

#if defined(__aarch64__) && !defined(__arm64ec__)
#define ARCH "aarch64"
#elif defined(__x86_64__)
#define ARCH "x86_64"
#else
#error "D3D12 is 64-bit only"
#endif

#define FRAMES 20
#define FORMAT DXGI_FORMAT_B8G8R8A8_UNORM
#define VALUES 64
#define SHADERS 2

typedef HRESULT (WINAPI *PFN_CreateDXGIFactory1)(REFIID, void **);

/* The clear colors, and the bytes they give in FORMAT's B, G, R, A order. */
static const float color11[4] = { 204 / 255.0f, 51 / 255.0f, 102 / 255.0f, 1.0f };
static const BYTE bytes11[4] = { 102, 51, 204, 255 };
static const float color12[4] = { 51 / 255.0f, 102 / 255.0f, 204 / 255.0f, 1.0f };
static const BYTE bytes12[4] = { 204, 102, 51, 255 };

static IDXGIFactory2 *factory;

static ID3D11Device *device11;
static ID3D11DeviceContext *context11;
static ID3D11Texture2D *staging11;
static IDXGISwapChain1 *swapchain11;

static ID3D12Device *device12;
static ID3D12CommandQueue *queue12;
static ID3D12CommandAllocator *allocator12;
static ID3D12GraphicsCommandList *list12;
static ID3D12DescriptorHeap *rtv_heap12;
static ID3D12Resource *readback12;
static ID3D12Fence *fence12;
static UINT64 fence_value12;
static HANDLE fence_event12;
static IDXGISwapChain3 *swapchain12;

static void say(const char *fmt, ...)
{
    va_list args;

    printf("wine-build smoke test: %s ", ARCH);
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
    printf("\n");
    fflush(stdout);
}

static void check(int status, HRESULT hr, const char *what)
{
    if (SUCCEEDED(hr)) return;
    say("%s failed, %#lx", what, hr);
    exit(status);
}

static void *entry(const char *dll, const char *name)
{
    HMODULE module = LoadLibraryA(dll);
    void *function = module ? (void *)GetProcAddress(module, name) : NULL;

    if (function) return function;
    say("%s has no %s, error %lu", dll, name, GetLastError());
    exit(2);
}

/* The shader of round <round>, and in <want> what it writes. */
static ID3DBlob *compile_shader(int status, UINT round, UINT *want)
{
    static const char format[] =
        "RWStructuredBuffer<uint> values : register(u0);\n"
        "[numthreads(%u, 1, 1)]\n"
        "void main(uint3 id : SV_DispatchThreadID)\n"
        "{\n"
        "    uint i, value = id.x;\n"
        "    [loop] for (i = 0; i < id.x + %u; ++i)\n"
        "    {\n"
        "        if (value & 1) value = value * 3 + i;\n"
        "        else if (value > 1000) value -= id.x;\n"
        "        else value = value / 2 + %u;\n"
        "    }\n"
        "    values[id.x] = value;\n"
        "}\n";
    pD3DCompile compile = entry("d3dcompiler_47.dll", "D3DCompile");
    ID3DBlob *code, *errors = NULL;
    UINT x, i, value;
    char source[1024];
    HRESULT hr;

    snprintf(source, sizeof(source), format, VALUES, 5 + round, 7 + round);
    if (FAILED(hr = compile(source, strlen(source), NULL, NULL, NULL, "main", "cs_5_0", 0, 0, &code, &errors)))
    {
        say("D3DCompile failed, %#lx: %s", hr,
            errors ? (const char *)ID3D10Blob_GetBufferPointer(errors) : "no messages");
        exit(status);
    }
    for (x = 0; x < VALUES; x++)
    {
        for (i = 0, value = x; i < x + 5 + round; i++)
        {
            if (value & 1) value = value * 3 + i;
            else if (value > 1000) value -= x;
            else value = value / 2 + 7 + round;
        }
        want[x] = value;
    }
    return code;
}

static void check_values(int status, const UINT *values, const UINT *want)
{
    UINT i;

    for (i = 0; i < VALUES; i++)
    {
        if (values[i] == want[i]) continue;
        say("the compute shader of D3D%d wrote %#x as value %u, not %#x", status, values[i], i, want[i]);
        exit(status);
    }
}

static HWND create_window(const char *title, int x)
{
    HWND window = CreateWindowA("static", title, WS_OVERLAPPEDWINDOW | WS_VISIBLE, x, 0, 200, 200,
                                NULL, NULL, NULL, NULL);

    if (window) return window;
    say("cannot create a window, error %lu", GetLastError());
    exit(3);
}

static void pump_messages(void)
{
    MSG msg;

    while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE))
    {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
}

static void check_pixel(int status, const BYTE *pixel, const BYTE *want)
{
    int i;

    for (i = 0; i < 4; i++)
    {
        if (abs(pixel[i] - want[i]) <= 1) continue;
        say("D3D%d read back %02x%02x%02x%02x (BGRA), not the clear color %02x%02x%02x%02x", status,
            pixel[0], pixel[1], pixel[2], pixel[3], want[0], want[1], want[2], want[3]);
        exit(status);
    }
}

static IDXGISwapChain1 *create_swapchain(int status, IUnknown *device, HWND window)
{
    DXGI_SWAP_CHAIN_DESC1 desc = {0};
    IDXGISwapChain1 *swapchain;

    desc.Width = desc.Height = 64;
    desc.Format = FORMAT;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    check(status, IDXGIFactory2_CreateSwapChainForHwnd(factory, device, window, &desc, NULL, NULL, &swapchain),
          status == 11 ? "CreateSwapChainForHwnd of D3D11" : "CreateSwapChainForHwnd of D3D12");
    return swapchain;
}

static void init11(void)
{
    PFN_D3D11_CREATE_DEVICE create = entry("d3d11.dll", "D3D11CreateDevice");
    D3D11_TEXTURE2D_DESC desc = {0};

    check(11, create(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0,
                     D3D11_SDK_VERSION, &device11, NULL, &context11), "D3D11CreateDevice");
    desc.Width = desc.Height = desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = FORMAT;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(11, ID3D11Device_CreateTexture2D(device11, &desc, NULL, &staging11), "CreateTexture2D");
}

static void compute11(UINT round)
{
    D3D11_UNORDERED_ACCESS_VIEW_DESC view_desc = { DXGI_FORMAT_UNKNOWN, D3D11_UAV_DIMENSION_BUFFER };
    D3D11_BUFFER_DESC desc = { VALUES * sizeof(UINT), D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS };
    ID3D11UnorderedAccessView *view, *none = NULL;
    ID3D11Buffer *buffer, *readback;
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11ComputeShader *shader;
    UINT want[VALUES];
    ID3DBlob *code = compile_shader(11, round, want);

    check(11, ID3D11Device_CreateComputeShader(device11, ID3D10Blob_GetBufferPointer(code),
                                               ID3D10Blob_GetBufferSize(code), NULL, &shader),
          "CreateComputeShader");
    ID3D10Blob_Release(code);
    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    desc.StructureByteStride = sizeof(UINT);
    check(11, ID3D11Device_CreateBuffer(device11, &desc, NULL, &buffer), "CreateBuffer");
    view_desc.Buffer.NumElements = VALUES;
    check(11, ID3D11Device_CreateUnorderedAccessView(device11, (ID3D11Resource *)buffer, &view_desc, &view),
          "CreateUnorderedAccessView");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(11, ID3D11Device_CreateBuffer(device11, &desc, NULL, &readback), "CreateBuffer for reading");
    ID3D11DeviceContext_CSSetShader(context11, shader, NULL, 0);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context11, 0, 1, &view, NULL);
    ID3D11DeviceContext_Dispatch(context11, 1, 1, 1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context11, 0, 1, &none, NULL);
    ID3D11DeviceContext_CopyResource(context11, (ID3D11Resource *)readback, (ID3D11Resource *)buffer);
    check(11, ID3D11DeviceContext_Map(context11, (ID3D11Resource *)readback, 0, D3D11_MAP_READ, 0, &map),
          "Map of the compute shader's values");
    check_values(11, map.pData, want);
    ID3D11DeviceContext_Unmap(context11, (ID3D11Resource *)readback, 0);
    ID3D11Buffer_Release(readback);
    ID3D11UnorderedAccessView_Release(view);
    ID3D11Buffer_Release(buffer);
    ID3D11ComputeShader_Release(shader);
}

static void frame11(void)
{
    D3D11_BOX box = { 0, 0, 0, 1, 1, 1 };
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11RenderTargetView *view;
    ID3D11Texture2D *buffer;

    check(11, IDXGISwapChain1_GetBuffer(swapchain11, 0, &IID_ID3D11Texture2D, (void **)&buffer),
          "GetBuffer of D3D11");
    check(11, ID3D11Device_CreateRenderTargetView(device11, (ID3D11Resource *)buffer, NULL, &view),
          "CreateRenderTargetView of D3D11");
    ID3D11DeviceContext_ClearRenderTargetView(context11, view, color11);
    ID3D11DeviceContext_CopySubresourceRegion(context11, (ID3D11Resource *)staging11, 0, 0, 0, 0,
                                              (ID3D11Resource *)buffer, 0, &box);
    ID3D11RenderTargetView_Release(view);
    ID3D11Texture2D_Release(buffer);
    check(11, IDXGISwapChain1_Present(swapchain11, 0, 0), "Present of D3D11");
    check(11, ID3D11DeviceContext_Map(context11, (ID3D11Resource *)staging11, 0, D3D11_MAP_READ, 0, &map),
          "Map of D3D11");
    check_pixel(11, map.pData, bytes11);
    ID3D11DeviceContext_Unmap(context11, (ID3D11Resource *)staging11, 0);
}

static void init12(void)
{
    PFN_D3D12_CREATE_DEVICE create = entry("d3d12.dll", "D3D12CreateDevice");
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = { D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1 };
    D3D12_COMMAND_QUEUE_DESC queue_desc = { D3D12_COMMAND_LIST_TYPE_DIRECT };
    D3D12_HEAP_PROPERTIES heap = { D3D12_HEAP_TYPE_READBACK };
    D3D12_RESOURCE_DESC desc = {0};

    check(12, create(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&device12), "D3D12CreateDevice");
    check(12, ID3D12Device_CreateCommandQueue(device12, &queue_desc, &IID_ID3D12CommandQueue, (void **)&queue12),
          "CreateCommandQueue");
    check(12, ID3D12Device_CreateCommandAllocator(device12, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                  &IID_ID3D12CommandAllocator, (void **)&allocator12),
          "CreateCommandAllocator");
    check(12, ID3D12Device_CreateCommandList(device12, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator12, NULL,
                                             &IID_ID3D12GraphicsCommandList, (void **)&list12),
          "CreateCommandList");
    check(12, ID3D12GraphicsCommandList_Close(list12), "Close");
    check(12, ID3D12Device_CreateDescriptorHeap(device12, &heap_desc, &IID_ID3D12DescriptorHeap,
                                                (void **)&rtv_heap12), "CreateDescriptorHeap");
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
    desc.Height = desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    check(12, ID3D12Device_CreateCommittedResource(device12, &heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                   D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                                   (void **)&readback12), "CreateCommittedResource");
    check(12, ID3D12Device_CreateFence(device12, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&fence12),
          "CreateFence");
    fence_event12 = CreateEventA(NULL, FALSE, FALSE, NULL);
}

static void wait12(void)
{
    check(12, ID3D12CommandQueue_Signal(queue12, fence12, ++fence_value12), "Signal");
    check(12, ID3D12Fence_SetEventOnCompletion(fence12, fence_value12, fence_event12), "SetEventOnCompletion");
    if (WaitForSingleObject(fence_event12, 5000) == WAIT_OBJECT_0) return;
    say("the D3D12 fence did not reach its value within 5 seconds");
    exit(12);
}

static void transition(ID3D12Resource *resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier = {0};

    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    ID3D12GraphicsCommandList_ResourceBarrier(list12, 1, &barrier);
}

static ID3D12Resource *create_buffer12(D3D12_HEAP_TYPE type, D3D12_RESOURCE_FLAGS flags,
                                       D3D12_RESOURCE_STATES state)
{
    D3D12_HEAP_PROPERTIES heap = { type };
    D3D12_RESOURCE_DESC desc = {0};
    ID3D12Resource *buffer;

    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = VALUES * sizeof(UINT);
    desc.Height = desc.DepthOrArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = flags;
    check(12, ID3D12Device_CreateCommittedResource(device12, &heap, D3D12_HEAP_FLAG_NONE, &desc, state, NULL,
                                                   &IID_ID3D12Resource, (void **)&buffer),
          "CreateCommittedResource of the compute shader's buffer");
    return buffer;
}

static void compute12(UINT round)
{
    PFN_D3D12_SERIALIZE_ROOT_SIGNATURE serialize = entry("d3d12.dll", "D3D12SerializeRootSignature");
    D3D12_ROOT_PARAMETER parameter = { D3D12_ROOT_PARAMETER_TYPE_UAV };
    D3D12_ROOT_SIGNATURE_DESC signature_desc = { 1, &parameter };
    D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {0};
    D3D12_RANGE written = { 0, 0 };
    ID3D12Resource *buffer, *readback;
    ID3D12RootSignature *signature;
    ID3D12PipelineState *pipeline;
    ID3DBlob *blob, *code;
    UINT want[VALUES];
    void *values;

    check(12, serialize(&signature_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, NULL), "D3D12SerializeRootSignature");
    check(12, ID3D12Device_CreateRootSignature(device12, 0, ID3D10Blob_GetBufferPointer(blob),
                                               ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature,
                                               (void **)&signature), "CreateRootSignature");
    ID3D10Blob_Release(blob);
    code = compile_shader(12, round, want);
    desc.pRootSignature = signature;
    desc.CS.pShaderBytecode = ID3D10Blob_GetBufferPointer(code);
    desc.CS.BytecodeLength = ID3D10Blob_GetBufferSize(code);
    check(12, ID3D12Device_CreateComputePipelineState(device12, &desc, &IID_ID3D12PipelineState,
                                                      (void **)&pipeline), "CreateComputePipelineState");
    ID3D10Blob_Release(code);
    buffer = create_buffer12(D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                             D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    readback = create_buffer12(D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    check(12, ID3D12CommandAllocator_Reset(allocator12), "ID3D12CommandAllocator::Reset");
    check(12, ID3D12GraphicsCommandList_Reset(list12, allocator12, pipeline), "ID3D12GraphicsCommandList::Reset");
    ID3D12GraphicsCommandList_SetComputeRootSignature(list12, signature);
    ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(list12, 0,
                                                                ID3D12Resource_GetGPUVirtualAddress(buffer));
    ID3D12GraphicsCommandList_Dispatch(list12, 1, 1, 1);
    transition(buffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList_CopyResource(list12, readback, buffer);
    check(12, ID3D12GraphicsCommandList_Close(list12), "ID3D12GraphicsCommandList::Close");
    ID3D12CommandQueue_ExecuteCommandLists(queue12, 1, (ID3D12CommandList **)&list12);
    wait12();
    check(12, ID3D12Resource_Map(readback, 0, NULL, &values), "Map of the compute shader's values");
    check_values(12, values, want);
    ID3D12Resource_Unmap(readback, 0, &written);
    ID3D12Resource_Release(readback);
    ID3D12Resource_Release(buffer);
    ID3D12PipelineState_Release(pipeline);
    ID3D12RootSignature_Release(signature);
}

static void frame12(void)
{
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(rtv_heap12);
    D3D12_TEXTURE_COPY_LOCATION dst = {0}, src = {0};
    D3D12_RANGE range = { 0, 4 }, written = { 0, 0 };
    D3D12_BOX box = { 0, 0, 0, 1, 1, 1 };
    ID3D12Resource *buffer;
    BYTE *pixel;

    check(12, IDXGISwapChain3_GetBuffer(swapchain12, IDXGISwapChain3_GetCurrentBackBufferIndex(swapchain12),
                                        &IID_ID3D12Resource, (void **)&buffer), "GetBuffer of D3D12");
    check(12, ID3D12CommandAllocator_Reset(allocator12), "ID3D12CommandAllocator::Reset");
    check(12, ID3D12GraphicsCommandList_Reset(list12, allocator12, NULL), "ID3D12GraphicsCommandList::Reset");
    transition(buffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    ID3D12Device_CreateRenderTargetView(device12, buffer, NULL, rtv);
    ID3D12GraphicsCommandList_ClearRenderTargetView(list12, rtv, color12, 0, NULL);
    transition(buffer, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    dst.pResource = readback12;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint.Footprint.Format = FORMAT;
    dst.PlacedFootprint.Footprint.Width = 1;
    dst.PlacedFootprint.Footprint.Height = 1;
    dst.PlacedFootprint.Footprint.Depth = 1;
    dst.PlacedFootprint.Footprint.RowPitch = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
    src.pResource = buffer;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    ID3D12GraphicsCommandList_CopyTextureRegion(list12, &dst, 0, 0, 0, &src, &box);
    transition(buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
    check(12, ID3D12GraphicsCommandList_Close(list12), "ID3D12GraphicsCommandList::Close");
    ID3D12CommandQueue_ExecuteCommandLists(queue12, 1, (ID3D12CommandList **)&list12);
    check(12, IDXGISwapChain3_Present(swapchain12, 0, 0), "Present of D3D12");
    wait12();
    ID3D12Resource_Release(buffer);
    check(12, ID3D12Resource_Map(readback12, 0, &range, (void **)&pixel), "Map of D3D12");
    check_pixel(12, pixel, bytes12);
    ID3D12Resource_Unmap(readback12, 0, &written);
}

static void create_swapchain12(HWND window)
{
    IDXGISwapChain1 *swapchain = create_swapchain(12, (IUnknown *)queue12, window);

    check(12, IDXGISwapChain1_QueryInterface(swapchain, &IID_IDXGISwapChain3, (void **)&swapchain12),
          "QueryInterface of IDXGISwapChain3");
    IDXGISwapChain1_Release(swapchain);
}

static void frames(void)
{
    int i;

    for (i = 0; i < FRAMES; i++)
    {
        frame11();
        frame12();
        pump_messages();
    }
}

int main(int argc, char **argv)
{
    PFN_CreateDXGIFactory1 create_factory;
    HWND window11, window12;
    ULONG refs;
    UINT i;

    if (argc != 2 || (strcmp(argv[1], "11") && strcmp(argv[1], "12")))
    {
        say("usage: d3dboth 11|12");
        return 1;
    }
    if (!strcmp(argv[1], "11"))
    {
        init11();
        init12();
    }
    else
    {
        init12();
        init11();
    }
    for (i = 0; i < SHADERS; i++)
    {
        if (!strcmp(argv[1], "12")) compute12(i);
        compute11(i);
        if (!strcmp(argv[1], "11")) compute12(i);
    }
    say("the compute shaders of both ran, D3D%s first", argv[1]);
    create_factory = entry("dxgi.dll", "CreateDXGIFactory1");
    check(2, create_factory(&IID_IDXGIFactory2, (void **)&factory), "CreateDXGIFactory1");
    window11 = create_window("D3D11", 0);
    window12 = create_window("D3D12", 220);
    pump_messages();
    swapchain11 = create_swapchain(11, (IUnknown *)device11, window11);
    create_swapchain12(window12);
    frames();

    check(11, IDXGISwapChain1_ResizeBuffers(swapchain11, 0, 128, 96, DXGI_FORMAT_UNKNOWN, 0),
          "ResizeBuffers of D3D11");
    check(12, IDXGISwapChain3_ResizeBuffers(swapchain12, 0, 128, 96, DXGI_FORMAT_UNKNOWN, 0),
          "ResizeBuffers of D3D12");
    frames();

    wait12();
    if ((refs = IDXGISwapChain3_Release(swapchain12)))
    {
        say("the D3D12 swapchain has %lu references after its last release", refs);
        return 12;
    }
    create_swapchain12(window12);
    frames();

    IDXGISwapChain3_Release(swapchain12);
    IDXGISwapChain1_Release(swapchain11);
    say("presented D3D11 and D3D12 frames in one process, D3D%s first", argv[1]);
    return 0;
}
