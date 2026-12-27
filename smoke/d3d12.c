/* The Direct3D 12 program bundle-wine.sh builds for each PE architecture it
 * tests and runs under the bundled wine. With the dxmt-vkd3d value compatdb.so
 * gives every process by default, D3D12 is vkd3d-proton on KosmicKrisp, and
 * its swapchains are presented by DXMT's dxgi.dll. Under a
 * dxgi=dxmt-mullion rule D3D12 and its swapchains are Mullion's, made by the
 * factory of DXMT's dxgi.dll. The program goes
 * through what a game does: it prints the first DXGI adapter and its LUID,
 * creates a device on that adapter and one without an adapter, checks that
 * both report the adapter's LUID, creates a direct queue and a flip-model
 * swapchain with two buffers for a visible window, clears a buffer through a
 * command list and reads one pixel of it back, presents several frames with
 * a fence wait after each, resizes the buffers and presents again, then does
 * the same with a frame latency waitable object. It asks the swapchain for
 * its output, frame statistics and fullscreen state, and checks that a
 * swapchain on a compute queue and one for the desktop window are refused as
 * on Windows. It creates more timestamp query heaps than the 32 Metal counter
 * heaps a process gets, as Unreal Engine 5 does, writes every query and
 * resolves the heaps into a readback buffer, first after all the writes and
 * then heap by heap, and checks both times that the values are timestamps in
 * the order they were written. It creates a reserved BC7 texture of 256 MiB,
 * maps one tile of it, and checks that blocks copied to that tile read back,
 * that an unmapped tile reads zero, and that the adapter's memory usage does
 * not grow by the texture's size, as it does for a committed texture. It
 * creates two reserved BC7 textures that vkd3d-proton backs in full, one it
 * reads through a view of an uncompressed castable format and an array with
 * all its mips. It writes every mip of reserved BC1 and BC7 textures of
 * four sizes, one tile of each larger than one also with CopyTiles, and wants
 * the same from a shader and from a copy as of committed ones, and the
 * standard tile shape: three are of sizes whose mips Metal loses in a sparse
 * texture, which vkd3d-proton therefore backs in full, and one has to stay
 * sparse, so that a tile without memory reads zero, and to keep its tile
 * mappings when some are copied from a texture that has none. The argument
 * "dxmt-mullion" says that the D3D12 is Mullion's own, which may give queries
 * written with no work between them one value, so a heap whose timestamps
 * are all the same passes there, and which loses the memory writes of a pixel
 * shader that only a sample input makes run per sample, so that shader is left
 * out there.
 * It counts the bits of sign-extended 16-bit values and of the masks of a
 * comparison in a compute shader, which Metal's compiler gets wrong without a
 * workaround in the driver.
 * It runs a compute shader in DXIL of Mesa's compiler, which writes an i1
 * true as 1 where Microsoft's writes -1.
 * It draws a triangle that covers some pixels in part, at 1 and 4 samples and
 * with sample masks, with DXBC and with DXIL, and wants a centroid input,
 * EvaluateAttributeCentroid and a centroid SV_Position at the place WARP has
 * them, and SV_Coverage as an integer.
 * It adds two values that a shader selects under conditions of which at most
 * one is true, in DXBC.
 * Last it creates a committed texture with D3D12_HEAP_FLAG_SHARED, as games
 * with an embedded browser do, and asks for a shared handle to it, which may
 * succeed or fail with an error code: the winemac driver offers no Win32
 * external memory, so vkd3d-proton cannot export the texture, and Mullion
 * returns E_NOTIMPL.
 *
 * It prints a few lines on the way and, for the step that fails, one line
 * and a distinct exit status:
 *
 *   2  dxgi.dll or CreateDXGIFactory1 missing   15  frames of the first swapchain
 *   3  CreateDXGIFactory1 failed                16  GetContainingOutput
 *   4  no DXGI adapter                          17  GetFrameStatistics or
 *   5  d3d12.dll or D3D12CreateDevice missing       GetFullscreenState
 *   6  D3D12CreateDevice on the adapter         18  ResizeBuffers or GetDesc1
 *   7  D3D12CreateDevice without an adapter     19  buffers after the resize
 *   8  a device reports another LUID            20  frames after the resize
 *   9  direct queue                             21  waitable swapchain
 *  10  window                                   22  frame latency handle
 *  11  CreateSwapChainForHwnd                   23  handle not signaled in time
 *  12  IDXGISwapChain3 or IDXGISwapChain4       24  frames of the waitable one
 *  13  GetBuffer                                25  compute queue
 *  14  allocator, command list, fence, heap     26  compute queue swapchain
 *      or readback buffer                           not refused
 *                                               27  desktop window swapchain
 *                                                   not refused
 *                                               28  shared texture
 *                                               29  timestamp query heaps
 *                                               30  reserved BC textures
 *                                               31  counts of bits
 *                                               32  DXIL of Mesa's compiler
 *                                               33  centroids, positions per sample and coverage
 *                                               34  sums of selected values
 *
 * A failure in a frame (recording, presenting, the fence wait, or a pixel
 * read back that is not the clear color) exits with the status of the
 * frames it belongs to; the line it prints says which.
 *
 * The first device creation is the step that fails on a Mac without a Metal
 * 4 GPU, where KosmicKrisp has no device to offer. */

#define COBJMACROS
#define WIDL_C_INLINE_WRAPPERS
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <initguid.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include "d3d12bools.comp.h"
#include "d3d12centroid.h"
#include "d3d12sums.h"
#include "dxbc.h"

#if defined(__aarch64__) && !defined(__arm64ec__)
#define ARCH "aarch64"
#elif defined(__x86_64__)
#define ARCH "x86_64"
#elif defined(__i386__)
#define ARCH "i686"
#else
#error "unknown architecture"
#endif

#define WIDTH 64
#define HEIGHT 64
#define FRAMES 6
#define FORMAT DXGI_FORMAT_B8G8R8A8_UNORM
#define TS_HEAPS 40
#define TS_QUERIES 128

typedef HRESULT (WINAPI *PFN_CreateDXGIFactory1)(REFIID, void **);

/* The clear color, and the bytes it gives in FORMAT's B, G, R, A order: each
 * channel is a multiple of 1/255, so the conversion is exact up to rounding. */
static const float clear_color[4] = { 51 / 255.0f, 102 / 255.0f, 204 / 255.0f, 1.0f };
static const BYTE clear_bytes[4] = { 204, 102, 51, 255 };

static ID3D12Device *device;
static ID3D12CommandQueue *queue;
static ID3D12CommandAllocator *allocator;
static ID3D12GraphicsCommandList *list;
static ID3D12Fence *fence;
static UINT64 fence_value;
static HANDLE fence_event;
static ID3D12DescriptorHeap *rtv_heap;
static ID3D12Resource *readback;
static BOOL on_mullion; /* the D3D12 is Mullion's */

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

/* Print the failure <fmt> and exit with <status>. */
static void fail(int status, const char *fmt, ...)
{
    va_list args;

    printf("wine-build smoke test: %s ", ARCH);
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
    printf("\n");
    fflush(stdout);
    exit(status);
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

static HWND create_window(const char *title)
{
    HWND window = CreateWindowA("static", title, WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0,
                                WIDTH * 2, HEIGHT * 2, NULL, NULL, NULL, NULL);

    if (!window) fail(10, "cannot create a window, error %lu", GetLastError());
    ShowWindow(window, SW_SHOW);
    UpdateWindow(window);
    pump_messages();
    return window;
}

/* Signal the fence on the queue and wait until the GPU passed it, exiting
 * with <status> on a failure. */
static void wait_gpu(int status)
{
    HRESULT hr;

    if (FAILED(hr = ID3D12CommandQueue_Signal(queue, fence, ++fence_value)))
        fail(status, "Signal failed, %#lx", hr);
    if (ID3D12Fence_GetCompletedValue(fence) >= fence_value) return;
    if (FAILED(hr = ID3D12Fence_SetEventOnCompletion(fence, fence_value, fence_event)))
        fail(status, "SetEventOnCompletion failed, %#lx", hr);
    if (WaitForSingleObject(fence_event, 5000) != WAIT_OBJECT_0)
        fail(status, "the fence did not reach %llu within 5 seconds",
             (unsigned long long)fence_value);
}

static void transition(ID3D12Resource *resource, D3D12_RESOURCE_STATES before,
                       D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier = {0};

    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
}

/* Clear the current back buffer of <swapchain>, whose buffers are <buffers>,
 * present it with a sync interval of 1 and wait for the GPU. With <check>,
 * also copy its first pixel to the readback buffer and exit unless it is the
 * clear color. Every failure exits with <status>. */
static void frame(IDXGISwapChain3 *swapchain, ID3D12Resource **buffers, int check, int status)
{
    D3D12_TEXTURE_COPY_LOCATION dst = {0}, src = {0};
    D3D12_CPU_DESCRIPTOR_HANDLE rtv;
    D3D12_BOX box = { 0, 0, 0, 1, 1, 1 };
    D3D12_RANGE range = { 0, 4 }, written = { 0, 0 };
    ID3D12Resource *buffer;
    BYTE *pixel;
    HRESULT hr;
    int i;

    buffer = buffers[IDXGISwapChain3_GetCurrentBackBufferIndex(swapchain)];
    if (FAILED(hr = ID3D12CommandAllocator_Reset(allocator)))
        fail(status, "ID3D12CommandAllocator::Reset failed, %#lx", hr);
    if (FAILED(hr = ID3D12GraphicsCommandList_Reset(list, allocator, NULL)))
        fail(status, "ID3D12GraphicsCommandList::Reset failed, %#lx", hr);
    transition(buffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    rtv = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(rtv_heap);
    ID3D12Device_CreateRenderTargetView(device, buffer, NULL, rtv);
    ID3D12GraphicsCommandList_ClearRenderTargetView(list, rtv, clear_color, 0, NULL);
    if (check)
    {
        transition(buffer, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        dst.pResource = readback;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint.Footprint.Format = FORMAT;
        dst.PlacedFootprint.Footprint.Width = 1;
        dst.PlacedFootprint.Footprint.Height = 1;
        dst.PlacedFootprint.Footprint.Depth = 1;
        dst.PlacedFootprint.Footprint.RowPitch = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
        src.pResource = buffer;
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        src.SubresourceIndex = 0;
        ID3D12GraphicsCommandList_CopyTextureRegion(list, &dst, 0, 0, 0, &src, &box);
        transition(buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
    }
    else
    {
        transition(buffer, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    }
    if (FAILED(hr = ID3D12GraphicsCommandList_Close(list)))
        fail(status, "ID3D12GraphicsCommandList::Close failed, %#lx", hr);
    ID3D12CommandQueue_ExecuteCommandLists(queue, 1, (ID3D12CommandList **)&list);
    if (FAILED(hr = IDXGISwapChain3_Present(swapchain, 1, 0)))
        fail(status, "Present failed, %#lx", hr);
    wait_gpu(status);
    pump_messages();
    if (!check) return;
    if (FAILED(hr = ID3D12Resource_Map(readback, 0, &range, (void **)&pixel)))
        fail(status, "mapping the readback buffer failed, %#lx", hr);
    for (i = 0; i < 4; i++)
    {
        if (abs(pixel[i] - clear_bytes[i]) > 1)
            fail(status, "read back %02x%02x%02x%02x (BGRA), not the clear color %02x%02x%02x%02x",
                 pixel[0], pixel[1], pixel[2], pixel[3],
                 clear_bytes[0], clear_bytes[1], clear_bytes[2], clear_bytes[3]);
    }
    ID3D12Resource_Unmap(readback, 0, &written);
}

static void get_buffers(IDXGISwapChain3 *swapchain, ID3D12Resource **buffers, int status)
{
    HRESULT hr;
    UINT i;

    for (i = 0; i < 2; i++)
    {
        if (FAILED(hr = IDXGISwapChain3_GetBuffer(swapchain, i, &IID_ID3D12Resource,
                                                  (void **)&buffers[i])))
            fail(status, "GetBuffer(%u) failed, %#lx", i, hr);
    }
}

static void release_buffers(ID3D12Resource **buffers)
{
    ID3D12Resource_Release(buffers[0]);
    ID3D12Resource_Release(buffers[1]);
    buffers[0] = buffers[1] = NULL;
}

static void swapchain_desc(DXGI_SWAP_CHAIN_DESC1 *desc, UINT flags)
{
    memset(desc, 0, sizeof(*desc));
    desc->Width = WIDTH;
    desc->Height = HEIGHT;
    desc->Format = FORMAT;
    desc->SampleDesc.Count = 1;
    desc->BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc->BufferCount = 2;
    desc->Scaling = DXGI_SCALING_STRETCH;
    desc->SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc->Flags = flags;
}

/* <text> as UTF-8 in <buffer> of <size> bytes, for printing. */
static const char *utf8(const WCHAR *text, char *buffer, int size)
{
    if (!WideCharToMultiByte(CP_UTF8, 0, text, -1, buffer, size, NULL, NULL))
        strcpy(buffer, "(unnamed)");
    return buffer;
}

/* Create a committed render target texture with D3D12_HEAP_FLAG_SHARED and
 * ask for a shared handle to it, exiting with 28 when the texture cannot be
 * created. */
static void shared_texture(void)
{
    D3D12_HEAP_PROPERTIES heap_props = { D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                                         D3D12_MEMORY_POOL_UNKNOWN, 0, 0 };
    D3D12_RESOURCE_DESC desc = {0};
    ID3D12Resource *texture;
    HANDLE shared = NULL;
    HRESULT hr;

    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = 256;
    desc.Height = 256;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = FORMAT;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
    if (FAILED(hr = ID3D12Device_CreateCommittedResource(device, &heap_props, D3D12_HEAP_FLAG_SHARED,
                                                         &desc, D3D12_RESOURCE_STATE_COMMON, NULL,
                                                         &IID_ID3D12Resource, (void **)&texture)))
        fail(28, "creating a committed texture with D3D12_HEAP_FLAG_SHARED failed, %#lx", hr);
    hr = ID3D12Device_CreateSharedHandle(device, (ID3D12DeviceChild *)texture, NULL, GENERIC_ALL,
                                         NULL, &shared);
    if (SUCCEEDED(hr)) CloseHandle(shared);
    say("shared committed texture created, CreateSharedHandle returned %#lx", hr);
    ID3D12Resource_Release(texture);
}

/* Create TS_HEAPS timestamp query heaps of TS_QUERIES queries, write every
 * query, resolve each heap into a readback buffer, and check that each value
 * is a timestamp: not 0, not earlier than the one written before it, and
 * within 10 seconds of the others. Do it twice, in one command list each:
 *
 * - Round 1 writes the queries of every heap before the first resolve.
 *   KosmicKrisp encodes writes with no resolve between them into one Metal
 *   compute encoder, here with more entries than one of its counter heaps of
 *   4096 has.
 * - Round 2, after a reset of the allocator and the command list, which
 *   returns the counter heap entries, resolves each heap after its writes. A
 *   resolve ends the compute encoder, so the entries are reused in one
 *   encoder per heap, with resolves between the encoders. It has to be later
 *   than round 1.
 *
 * KosmicKrisp samples each timestamp after a dispatch of its own, so in both
 * rounds the last of a query heap has to be later than its first, unless
 * on_mullion says the D3D12 is Mullion's, which samples writes with no
 * work between them at one time. Every failure exits with 29. */
static void timestamp_heaps(void)
{
    D3D12_HEAP_PROPERTIES heap_props = { D3D12_HEAP_TYPE_READBACK, D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                                         D3D12_MEMORY_POOL_UNKNOWN, 0, 0 };
    D3D12_QUERY_HEAP_DESC query_desc = { D3D12_QUERY_HEAP_TYPE_TIMESTAMP, TS_QUERIES, 0 };
    D3D12_RANGE range = { 0, sizeof(UINT64) * TS_HEAPS * TS_QUERIES }, written = { 0, 0 };
    UINT64 frequency = 0, first, last, previous = 0, *ticks;
    ID3D12QueryHeap *heaps[TS_HEAPS];
    D3D12_RESOURCE_DESC desc = {0};
    ID3D12Resource *results;
    int round, h, q;
    HRESULT hr;

    if (FAILED(hr = ID3D12CommandQueue_GetTimestampFrequency(queue, &frequency)) || !frequency)
        fail(29, "GetTimestampFrequency returned %#lx, frequency %llu", hr,
             (unsigned long long)frequency);
    for (h = 0; h < TS_HEAPS; h++)
    {
        if (FAILED(hr = ID3D12Device_CreateQueryHeap(device, &query_desc, &IID_ID3D12QueryHeap,
                                                     (void **)&heaps[h])))
            fail(29, "CreateQueryHeap(TIMESTAMP) %d of %d failed, %#lx", h + 1, TS_HEAPS, hr);
    }
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = range.End;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(hr = ID3D12Device_CreateCommittedResource(device, &heap_props, D3D12_HEAP_FLAG_NONE,
                                                         &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                                         NULL, &IID_ID3D12Resource,
                                                         (void **)&results)))
        fail(29, "creating the timestamp readback buffer failed, %#lx", hr);

    for (round = 1; round <= 2; round++)
    {
        if (FAILED(hr = ID3D12CommandAllocator_Reset(allocator)))
            fail(29, "ID3D12CommandAllocator::Reset failed, %#lx", hr);
        if (FAILED(hr = ID3D12GraphicsCommandList_Reset(list, allocator, NULL)))
            fail(29, "ID3D12GraphicsCommandList::Reset failed, %#lx", hr);
        for (h = 0; h < TS_HEAPS; h++)
        {
            for (q = 0; q < TS_QUERIES; q++)
                ID3D12GraphicsCommandList_EndQuery(list, heaps[h], D3D12_QUERY_TYPE_TIMESTAMP, q);
            if (round == 2)
                ID3D12GraphicsCommandList_ResolveQueryData(list, heaps[h], D3D12_QUERY_TYPE_TIMESTAMP,
                                                           0, TS_QUERIES, results,
                                                           sizeof(UINT64) * TS_QUERIES * h);
        }
        for (h = 0; round == 1 && h < TS_HEAPS; h++)
            ID3D12GraphicsCommandList_ResolveQueryData(list, heaps[h], D3D12_QUERY_TYPE_TIMESTAMP,
                                                       0, TS_QUERIES, results,
                                                       sizeof(UINT64) * TS_QUERIES * h);
        if (FAILED(hr = ID3D12GraphicsCommandList_Close(list)))
            fail(29, "ID3D12GraphicsCommandList::Close failed, %#lx", hr);
        ID3D12CommandQueue_ExecuteCommandLists(queue, 1, (ID3D12CommandList **)&list);
        wait_gpu(29);

        if (FAILED(hr = ID3D12Resource_Map(results, 0, &range, (void **)&ticks)))
            fail(29, "mapping the timestamp readback buffer failed, %#lx", hr);
        first = last = ticks[0];
        for (q = 0; q < TS_HEAPS * TS_QUERIES; q++)
        {
            if (!ticks[q])
                fail(29, "round %d: timestamp %d of query heap %d is 0", round, q % TS_QUERIES,
                     q / TS_QUERIES + 1);
            if (ticks[q] < last)
                fail(29, "round %d: timestamp %d of query heap %d is %llu, earlier than the "
                     "one written before it, %llu", round, q % TS_QUERIES, q / TS_QUERIES + 1,
                     (unsigned long long)ticks[q], (unsigned long long)last);
            last = ticks[q];
            if (!on_mullion && q % TS_QUERIES == TS_QUERIES - 1
                && ticks[q] == ticks[q - (TS_QUERIES - 1)])
                fail(29, "round %d: the %d timestamps of query heap %d are all %llu", round,
                     TS_QUERIES, q / TS_QUERIES + 1, (unsigned long long)ticks[q]);
        }
        ID3D12Resource_Unmap(results, 0, &written);
        if (last - first > 10 * frequency)
            fail(29, "round %d: the timestamps span %llu ticks, more than 10 seconds at %llu Hz",
                 round, (unsigned long long)(last - first), (unsigned long long)frequency);
        /* The buffer still holds the first round's values, so the second
         * round has to be later than all of them. */
        if (round == 2 && first <= previous)
            fail(29, "round 2: timestamp %llu is not later than the last of round 1, %llu",
                 (unsigned long long)first, (unsigned long long)previous);
        previous = last;
    }
    say("%d timestamp query heaps of %d queries, written and read back twice", TS_HEAPS,
        TS_QUERIES);

    ID3D12Resource_Release(results);
    for (h = 0; h < TS_HEAPS; h++) ID3D12QueryHeap_Release(heaps[h]);
}

/* Submit the closed command list and wait for it, exiting with <status>. */
static void execute(int status)
{
    HRESULT hr;

    if (FAILED(hr = ID3D12GraphicsCommandList_Close(list)))
        fail(status, "ID3D12GraphicsCommandList::Close failed, %#lx", hr);
    ID3D12CommandQueue_ExecuteCommandLists(queue, 1, (ID3D12CommandList **)&list);
    wait_gpu(status);
}

/* Start recording the command list again, exiting with <status>. */
static void record(int status)
{
    HRESULT hr;

    if (FAILED(hr = ID3D12CommandAllocator_Reset(allocator)))
        fail(status, "ID3D12CommandAllocator::Reset failed, %#lx", hr);
    if (FAILED(hr = ID3D12GraphicsCommandList_Reset(list, allocator, NULL)))
        fail(status, "ID3D12GraphicsCommandList::Reset failed, %#lx", hr);
}

static ID3D12Resource *create_buffer(D3D12_HEAP_TYPE type, UINT64 size, D3D12_RESOURCE_FLAGS flags,
                                     D3D12_RESOURCE_STATES state, int status)
{
    D3D12_HEAP_PROPERTIES heap_props = { type, D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                                         D3D12_MEMORY_POOL_UNKNOWN, 0, 0 };
    D3D12_RESOURCE_DESC desc = {0};
    ID3D12Resource *buffer;
    HRESULT hr;

    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = flags;
    if (FAILED(hr = ID3D12Device_CreateCommittedResource(device, &heap_props, D3D12_HEAP_FLAG_NONE,
                                                         &desc, state, NULL, &IID_ID3D12Resource,
                                                         (void **)&buffer)))
        fail(status, "creating a buffer of heap type %u failed, %#lx", type, hr);
    return buffer;
}

/* The root signature of the <count> parameters <params>. Every failure exits
 * with <status>. */
static ID3D12RootSignature *create_signature(const D3D12_ROOT_PARAMETER *params, UINT count, int status)
{
    D3D12_ROOT_SIGNATURE_DESC desc = { count, params, 0, NULL, D3D12_ROOT_SIGNATURE_FLAG_NONE };
    PFN_D3D12_SERIALIZE_ROOT_SIGNATURE serialize;
    ID3D12RootSignature *signature;
    ID3DBlob *blob, *errors = NULL;
    HRESULT hr;

    serialize = (PFN_D3D12_SERIALIZE_ROOT_SIGNATURE)(void *)GetProcAddress(
        GetModuleHandleA("d3d12.dll"), "D3D12SerializeRootSignature");
    if (!serialize)
        fail(status, "d3d12.dll has no D3D12SerializeRootSignature");
    if (FAILED(hr = serialize(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)))
        fail(status, "D3D12SerializeRootSignature failed, %#lx", hr);
    if (FAILED(hr = ID3D12Device_CreateRootSignature(device, 0, ID3D10Blob_GetBufferPointer(blob),
                                                     ID3D10Blob_GetBufferSize(blob),
                                                     &IID_ID3D12RootSignature, (void **)&signature)))
        fail(status, "CreateRootSignature failed, %#lx", hr);
    ID3D10Blob_Release(blob);
    return signature;
}

/* A compute pipeline of the <size> bytes of compiled code at <code> with the
 * <count> root parameters <params>. Every failure exits with <status>. */
static void create_compiled_pipeline(const void *code, SIZE_T size,
                                     const D3D12_ROOT_PARAMETER *params, UINT count,
                                     ID3D12RootSignature **signature,
                                     ID3D12PipelineState **pipeline, int status)
{
    D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc = {0};
    HRESULT hr;

    *signature = create_signature(params, count, status);
    pipeline_desc.pRootSignature = *signature;
    pipeline_desc.CS.pShaderBytecode = code;
    pipeline_desc.CS.BytecodeLength = size;
    if (FAILED(hr = ID3D12Device_CreateComputePipelineState(device, &pipeline_desc,
                                                            &IID_ID3D12PipelineState,
                                                            (void **)pipeline)))
        fail(status, "CreateComputePipelineState failed, %#lx", hr);
}

/* A compute pipeline of the HLSL <code> with the <count> root parameters
 * <params>, with Wine's HLSL compiler. Every failure exits with <status>. */
static void create_compute_pipeline(const char *code, const D3D12_ROOT_PARAMETER *params,
                                    UINT count, ID3D12RootSignature **signature,
                                    ID3D12PipelineState **pipeline, int status)
{
    ID3DBlob *blob, *errors = NULL;
    pD3DCompile compile;
    HRESULT hr;

    compile = (pD3DCompile)(void *)GetProcAddress(LoadLibraryA("d3dcompiler_47.dll"), "D3DCompile");
    if (!compile)
        fail(status, "d3dcompiler_47.dll has no D3DCompile");
    if (FAILED(hr = compile(code, strlen(code), NULL, NULL, NULL, "main", "cs_5_0", 0, 0, &blob,
                            &errors)))
        fail(status, "D3DCompile failed, %#lx: %s", hr,
             errors ? (const char *)ID3D10Blob_GetBufferPointer(errors) : "no messages");
    create_compiled_pipeline(ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob),
                             params, count, signature, pipeline, status);
    ID3D10Blob_Release(blob);
}

/* The compute pipeline of the HLSL <code>, whose root parameters are a table
 * with the textures t0 to t<textures - 1>, the buffer u0 and <constants>
 * constants in b0. Every failure exits with 30. */
static void create_pipeline(const char *code, UINT textures, UINT constants,
                            ID3D12RootSignature **signature, ID3D12PipelineState **pipeline)
{
    D3D12_DESCRIPTOR_RANGE range = { D3D12_DESCRIPTOR_RANGE_TYPE_SRV, textures, 0, 0, 0 };
    D3D12_ROOT_PARAMETER params[3] = {0};

    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable.NumDescriptorRanges = 1;
    params[0].DescriptorTable.pDescriptorRanges = &range;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[2].Constants.Num32BitValues = constants;
    create_compute_pipeline(code, params, constants ? 3 : 2, signature, pipeline, 30);
}

/* The two kinds of reserved BC7 textures that vkd3d-proton backs in full
 * where the driver has sparse images of BC formats but not these: one with
 * R32G32B32A32_UINT among its castable formats, whose view of that format has
 * to give the bytes of the blocks copied to it, and an array with a mip tail,
 * which only has to be created. Every failure exits with 30. */
static void reserved_fallbacks(void)
{
    static const char code[] =
        "Texture2D<uint4> image : register(t0);\n"
        "RWByteAddressBuffer data : register(u0);\n"
        "[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID)\n"
        "{ data.Store4((id.y * 8 + id.x) * 16, image.Load(int3(id.xy, 0))); }\n";
    const UINT pitch = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT, size = 8 * 8 * 16;
    DXGI_FORMAT castable[2] = { DXGI_FORMAT_BC7_UNORM, DXGI_FORMAT_R32G32B32A32_UINT };
    D3D12_DESCRIPTOR_HEAP_DESC descriptors = { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1,
                                               D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
    D3D12_TEXTURE_COPY_LOCATION texture_loc = {0}, buffer_loc = {0};
    D3D12_TILE_RANGE_FLAGS flags = D3D12_TILE_RANGE_FLAG_NONE;
    ID3D12Resource *texture, *array, *upload, *stored, *result;
    D3D12_TILED_RESOURCE_COORDINATE tile = {0};
    D3D12_TILE_REGION_SIZE region = { 1, FALSE, 0, 0, 0 };
    D3D12_SHADER_RESOURCE_VIEW_DESC view = {0};
    UINT heap_offset = 0, tile_count = 1, i;
    D3D12_RANGE range = { 0, size }, none = { 0, 0 };
    ID3D12DescriptorHeap *descriptor_heap;
    D3D12_HEAP_DESC heap_desc = {0};
    D3D12_RESOURCE_DESC desc = {0};
    ID3D12RootSignature *signature;
    ID3D12PipelineState *pipeline;
    ID3D12Device10 *device10;
    ID3D12Heap *heap;
    BYTE *data;
    HRESULT hr;

    if (FAILED(hr = ID3D12Device_QueryInterface(device, &IID_ID3D12Device10, (void **)&device10)))
        fail(30, "the device has no ID3D12Device10, %#lx", hr);
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = 256;
    desc.Height = 256;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_BC7_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_64KB_UNDEFINED_SWIZZLE;
    if (FAILED(hr = ID3D12Device10_CreateReservedResource2(device10, &desc,
                                                           D3D12_BARRIER_LAYOUT_COMMON, NULL, NULL,
                                                           2, castable, &IID_ID3D12Resource,
                                                           (void **)&texture)))
        fail(30, "creating a reserved BC7 texture castable to R32G32B32A32_UINT failed, %#lx", hr);
    desc.Width = desc.Height = 1024;
    desc.DepthOrArraySize = 2;
    desc.MipLevels = 11;
    if (FAILED(hr = ID3D12Device_CreateReservedResource(device, &desc, D3D12_RESOURCE_STATE_COMMON,
                                                        NULL, &IID_ID3D12Resource, (void **)&array)))
        fail(30, "creating a reserved array of BC7 textures with all mips failed, %#lx", hr);

    heap_desc.SizeInBytes = 65536;
    heap_desc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap_desc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
    if (FAILED(hr = ID3D12Device_CreateHeap(device, &heap_desc, &IID_ID3D12Heap, (void **)&heap)))
        fail(30, "creating a heap of one tile failed, %#lx", hr);
    if (FAILED(hr = ID3D12Device_CreateDescriptorHeap(device, &descriptors,
                                                      &IID_ID3D12DescriptorHeap,
                                                      (void **)&descriptor_heap)))
        fail(30, "CreateDescriptorHeap(CBV_SRV_UAV) failed, %#lx", hr);
    ID3D12CommandQueue_UpdateTileMappings(queue, texture, 1, &tile, &region, heap, 1, &flags,
                                          &heap_offset, &tile_count, D3D12_TILE_MAPPING_FLAG_NONE);
    view.Format = DXGI_FORMAT_R32G32B32A32_UINT;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture2D.MipLevels = 1;
    ID3D12Device_CreateShaderResourceView(
        device, texture, &view,
        ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(descriptor_heap));
    create_pipeline(code, 1, 0, &signature, &pipeline);

    upload = create_buffer(D3D12_HEAP_TYPE_UPLOAD, pitch * 8, D3D12_RESOURCE_FLAG_NONE,
                           D3D12_RESOURCE_STATE_GENERIC_READ, 30);
    stored = create_buffer(D3D12_HEAP_TYPE_DEFAULT, size, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                           D3D12_RESOURCE_STATE_COMMON, 30);
    result = create_buffer(D3D12_HEAP_TYPE_READBACK, size, D3D12_RESOURCE_FLAG_NONE,
                           D3D12_RESOURCE_STATE_COPY_DEST, 30);
    if (FAILED(hr = ID3D12Resource_Map(upload, 0, &none, (void **)&data)))
        fail(30, "mapping the upload buffer failed, %#lx", hr);
    for (i = 0; i < size; i++) data[i / 128 * pitch + i % 128] = (BYTE)(i * 7 + i / 128 + 1);
    ID3D12Resource_Unmap(upload, 0, NULL);

    record(30);
    texture_loc.pResource = texture;
    texture_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    buffer_loc.pResource = upload;
    buffer_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    buffer_loc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_BC7_UNORM;
    buffer_loc.PlacedFootprint.Footprint.Width = 32;
    buffer_loc.PlacedFootprint.Footprint.Height = 32;
    buffer_loc.PlacedFootprint.Footprint.Depth = 1;
    buffer_loc.PlacedFootprint.Footprint.RowPitch = pitch;
    transition(texture, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    ID3D12GraphicsCommandList_CopyTextureRegion(list, &texture_loc, 0, 0, 0, &buffer_loc, NULL);
    transition(texture, D3D12_RESOURCE_STATE_COPY_DEST,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    ID3D12GraphicsCommandList_SetDescriptorHeaps(list, 1, &descriptor_heap);
    ID3D12GraphicsCommandList_SetComputeRootSignature(list, signature);
    ID3D12GraphicsCommandList_SetPipelineState(list, pipeline);
    ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(
        list, 0, ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(descriptor_heap));
    ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(
        list, 1, ID3D12Resource_GetGPUVirtualAddress(stored));
    ID3D12GraphicsCommandList_Dispatch(list, 1, 1, 1);
    transition(stored, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList_CopyResource(list, result, stored);
    execute(30);

    if (FAILED(hr = ID3D12Resource_Map(result, 0, &range, (void **)&data)))
        fail(30, "mapping the readback buffer failed, %#lx", hr);
    for (i = 0; i < size; i++)
        if (data[i] != (BYTE)(i * 7 + i / 128 + 1))
            fail(30, "byte %u of a reserved BC7 texture read as R32G32B32A32_UINT is %#x, not %#x",
                 i, data[i], (BYTE)(i * 7 + i / 128 + 1));
    ID3D12Resource_Unmap(result, 0, &none);
    say("reserved BC7 texture read as R32G32B32A32_UINT, and a reserved BC7 array with all mips");

    ID3D12PipelineState_Release(pipeline);
    ID3D12RootSignature_Release(signature);
    ID3D12DescriptorHeap_Release(descriptor_heap);
    ID3D12Resource_Release(result);
    ID3D12Resource_Release(stored);
    ID3D12Resource_Release(upload);
    ID3D12Resource_Release(array);
    ID3D12Resource_Release(texture);
    ID3D12Heap_Release(heap);
    ID3D12Device10_Release(device10);
}

/* The bits set in <value>. */
static UINT32 bits(UINT32 value)
{
    UINT32 n = 0;

    for (; value; value &= value - 1) n++;
    return n;
}

/* The highest bit set in <value>, or ~0 without one. */
static UINT32 highest_bit(UINT32 value)
{
    UINT32 n = ~0u;

    for (; value; value >>= 1) n++;
    return n;
}

/* Counts the bits of and finds the highest bit in the sign-extended low half
 * of 1024 words and in the masks of their comparison with their neighbours.
 * Metal's compiler counts only the low 16 bits of a value it knows to be
 * sign-extended, so KosmicKrisp and Mullion count the reversed bits. Every
 * failure exits with 31. */
static void bit_counts(void)
{
    static const char code[] =
        "ByteAddressBuffer words : register(t0);\n"
        "RWByteAddressBuffer counts : register(u0);\n"
        "[numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID)\n"
        "{\n"
        "    uint x = words.Load(id.x * 4), y = words.Load((id.x ^ 1) * 4);\n"
        "    uint extended = (uint)((int)(x << 16) >> 16);\n"
        "    uint mask = x > y ? 0xffffffff : 0;\n"
        "    counts.Store4(id.x * 16, uint4(countbits(extended), firstbithigh(extended),\n"
        "                                   countbits(mask), firstbithigh(mask)));\n"
        "}\n";
    static const char *const names[4] = { "countbits of a 16-bit value",
                                          "firstbithigh of a 16-bit value", "countbits of a mask",
                                          "firstbithigh of a mask" };
    const UINT count = 1024, size = count * 16;
    ID3D12Resource *upload, *stored, *result;
    D3D12_RANGE range = { 0, size }, none = { 0, 0 };
    D3D12_ROOT_PARAMETER params[2] = {0};
    ID3D12RootSignature *signature;
    ID3D12PipelineState *pipeline;
    UINT32 *words, *counts;
    HRESULT hr;
    UINT i, j;

    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    create_compute_pipeline(code, params, 2, &signature, &pipeline, 31);
    upload = create_buffer(D3D12_HEAP_TYPE_UPLOAD, count * 4, D3D12_RESOURCE_FLAG_NONE,
                           D3D12_RESOURCE_STATE_GENERIC_READ, 31);
    stored = create_buffer(D3D12_HEAP_TYPE_DEFAULT, size, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                           D3D12_RESOURCE_STATE_COMMON, 31);
    result = create_buffer(D3D12_HEAP_TYPE_READBACK, size, D3D12_RESOURCE_FLAG_NONE,
                           D3D12_RESOURCE_STATE_COPY_DEST, 31);
    if (FAILED(hr = ID3D12Resource_Map(upload, 0, &none, (void **)&words)))
        fail(31, "mapping the upload buffer failed, %#lx", hr);
    for (i = 0; i < count; i++) words[i] = i * 0x9e3779b1u;

    record(31);
    ID3D12GraphicsCommandList_SetComputeRootSignature(list, signature);
    ID3D12GraphicsCommandList_SetPipelineState(list, pipeline);
    ID3D12GraphicsCommandList_SetComputeRootShaderResourceView(
        list, 0, ID3D12Resource_GetGPUVirtualAddress(upload));
    ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(
        list, 1, ID3D12Resource_GetGPUVirtualAddress(stored));
    ID3D12GraphicsCommandList_Dispatch(list, count / 64, 1, 1);
    transition(stored, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList_CopyResource(list, result, stored);
    execute(31);

    if (FAILED(hr = ID3D12Resource_Map(result, 0, &range, (void **)&counts)))
        fail(31, "mapping the readback buffer failed, %#lx", hr);
    for (i = 0; i < count; i++)
    {
        UINT32 x = i * 0x9e3779b1u, y = (i ^ 1) * 0x9e3779b1u;
        UINT32 extended = (UINT32)(INT32)(INT16)x, mask = x > y ? ~0u : 0;
        UINT32 want[4] = { bits(extended), highest_bit(extended), bits(mask), highest_bit(mask) };

        for (j = 0; j < 4; j++)
            if (counts[i * 4 + j] != want[j])
                fail(31, "%s gives %#x, not %#x, for %#x and %#x", names[j], counts[i * 4 + j],
                     want[j], x, y);
    }
    ID3D12Resource_Unmap(result, 0, &none);
    say("bits of 16-bit values and of masks counted");

    ID3D12Resource_Release(result);
    ID3D12Resource_Release(stored);
    ID3D12Resource_Release(upload);
    ID3D12PipelineState_Release(pipeline);
    ID3D12RootSignature_Release(signature);
}

/* Adds two selected values whose conditions exclude each other. One of them is
 * 0 when its condition is false, the other is not, and still counts when the
 * condition of the first is true. dxbc-spirv lost it in shaders that allow
 * refactoring, which Wine's compiler never does. Every failure exits with 34. */
static void selected_sums(void)
{
    const UINT count = 64, size = count * 8;
    ID3D12Resource *upload, *stored, *result;
    D3D12_RANGE range = { 0, size }, none = { 0, 0 };
    D3D12_ROOT_PARAMETER params[2] = {0};
    ID3D12RootSignature *signature;
    ID3D12PipelineState *pipeline;
    struct { UINT32 n; float x, y, z; } *words;
    float *sums;
    HRESULT hr;
    UINT i, j;

    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    create_compiled_pipeline(sums_dxbc, sizeof(sums_dxbc), params, 2, &signature, &pipeline, 34);
    upload = create_buffer(D3D12_HEAP_TYPE_UPLOAD, count * sizeof(*words), D3D12_RESOURCE_FLAG_NONE,
                           D3D12_RESOURCE_STATE_GENERIC_READ, 34);
    stored = create_buffer(D3D12_HEAP_TYPE_DEFAULT, size, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                           D3D12_RESOURCE_STATE_COMMON, 34);
    result = create_buffer(D3D12_HEAP_TYPE_READBACK, size, D3D12_RESOURCE_FLAG_NONE,
                           D3D12_RESOURCE_STATE_COPY_DEST, 34);
    if (FAILED(hr = ID3D12Resource_Map(upload, 0, &none, (void **)&words)))
        fail(34, "mapping the upload buffer failed, %#lx", hr);
    for (i = 0; i < count; i++)
    {
        words[i].n = i % 4;
        words[i].x = 1000.0f + i;
        words[i].y = 2000.0f + i;
        words[i].z = 0.5f + i;
    }
    ID3D12Resource_Unmap(upload, 0, NULL);

    record(34);
    ID3D12GraphicsCommandList_SetComputeRootSignature(list, signature);
    ID3D12GraphicsCommandList_SetPipelineState(list, pipeline);
    ID3D12GraphicsCommandList_SetComputeRootShaderResourceView(
        list, 0, ID3D12Resource_GetGPUVirtualAddress(upload));
    ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(
        list, 1, ID3D12Resource_GetGPUVirtualAddress(stored));
    ID3D12GraphicsCommandList_Dispatch(list, 1, 1, 1);
    transition(stored, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList_CopyResource(list, result, stored);
    execute(34);

    if (FAILED(hr = ID3D12Resource_Map(result, 0, &range, (void **)&sums)))
        fail(34, "mapping the readback buffer failed, %#lx", hr);
    for (i = 0; i < count; i++)
    {
        const float x = 1000.0f + i, y = 2000.0f + i, z = 0.5f + i;
        const float want[2] = { (i % 4 == 1 ? x : 0) + (i % 4 == 2 ? y : z),
                                (i % 4 == 1 ? x : z) + (i % 4 == 2 ? y : 0) };

        for (j = 0; j < 2; j++)
            if (sums[i * 2 + j] != want[j])
                fail(34, "the %s sum of two selected values is %g, not %g, for case %u",
                     j ? "second" : "first", sums[i * 2 + j], want[j], i % 4);
    }
    ID3D12Resource_Unmap(result, 0, &none);
    say("sums of selected values are right");

    ID3D12Resource_Release(result);
    ID3D12Resource_Release(stored);
    ID3D12Resource_Release(upload);
    ID3D12PipelineState_Release(pipeline);
    ID3D12RootSignature_Release(signature);
}

/* Runs d3d12bools.comp, DXIL of Mesa's compiler as Godot's games ship it, on
 * 1024 words. The compiler leaves the checksum to its caller. Every failure
 * exits with 32. */
static void mesa_dxil(void)
{
    const UINT count = 1024, size = count * 4;
    ID3D12Resource *upload, *stored, *result;
    D3D12_RANGE range = { 0, size }, none = { 0, 0 };
    D3D12_ROOT_PARAMETER param = {0};
    ID3D12RootSignature *signature;
    DWORD code[sizeof(d3d12bools_code) / sizeof(d3d12bools_code[0])];
    ID3D12PipelineState *pipeline;
    UINT32 *words;
    HRESULT hr;
    UINT i;

    memcpy(code, d3d12bools_code, sizeof(code));
    set_dxbc_checksum(code, sizeof(code));
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    create_compiled_pipeline(code, sizeof(code), &param, 1, &signature, &pipeline, 32);
    upload = create_buffer(D3D12_HEAP_TYPE_UPLOAD, size, D3D12_RESOURCE_FLAG_NONE,
                           D3D12_RESOURCE_STATE_GENERIC_READ, 32);
    stored = create_buffer(D3D12_HEAP_TYPE_DEFAULT, size, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                           D3D12_RESOURCE_STATE_COMMON, 32);
    result = create_buffer(D3D12_HEAP_TYPE_READBACK, size, D3D12_RESOURCE_FLAG_NONE,
                           D3D12_RESOURCE_STATE_COPY_DEST, 32);
    if (FAILED(hr = ID3D12Resource_Map(upload, 0, &none, (void **)&words)))
        fail(32, "mapping the upload buffer failed, %#lx", hr);
    for (i = 0; i < count; i++) words[i] = i * 0x9e3779b1u;

    record(32);
    ID3D12GraphicsCommandList_CopyResource(list, stored, upload);
    transition(stored, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12GraphicsCommandList_SetComputeRootSignature(list, signature);
    ID3D12GraphicsCommandList_SetPipelineState(list, pipeline);
    ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(
        list, 0, ID3D12Resource_GetGPUVirtualAddress(stored));
    ID3D12GraphicsCommandList_Dispatch(list, count / 64, 1, 1);
    transition(stored, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList_CopyResource(list, result, stored);
    execute(32);

    if (FAILED(hr = ID3D12Resource_Map(result, 0, &range, (void **)&words)))
        fail(32, "mapping the readback buffer failed, %#lx", hr);
    for (i = 0; i < count; i++)
    {
        UINT32 x = i * 0x9e3779b1u, want = 0, bit;
        BOOL found = FALSE;

        for (bit = 3; bit < 32 && !found; bit += 5, want++) found = x >> bit & 1;
        if (!found) want |= 0x80000000;
        if (words[i] != want)
            fail(32, "DXIL of Mesa's compiler gives %#x, not %#x, for %#x", words[i], want, x);
    }
    ID3D12Resource_Unmap(result, 0, &none);
    say("DXIL of Mesa's compiler run");

    ID3D12Resource_Release(result);
    ID3D12Resource_Release(stored);
    ID3D12Resource_Release(upload);
    ID3D12PipelineState_Release(pipeline);
    ID3D12RootSignature_Release(signature);
}

#define CENTROID_SIDE 8 /* as in d3d12centroid.hlsl */

/* What the pixel shader of d3d12centroid.hlsl stores for a pixel. */
struct seen
{
    UINT32 coverage;
    float input[2], evaluated[2], position[4];
};

enum
{
    STORES_COVERAGE = 1,
    STORES_INPUT = 2,
    STORES_EVALUATED = 4,
    STORES_POSITION = 8,
};

struct code
{
    const char *name;
    const void *vs, *ps;
    UINT vs_size, ps_size;
    UINT stores;
    const float *place; /* of what sample 1 of 4 stores, or NULL for the centroid */
};

/* Draws with <code> on a target of <samples> samples with <mask> and leaves
 * what the pixel shader stored in <seen>. */
static void draw_centroids(const struct code *code, UINT samples, UINT mask, struct seen *seen)
{
    const UINT size = CENTROID_SIDE * CENTROID_SIDE * sizeof(*seen);
    const D3D12_VIEWPORT viewport = { 0, 0, CENTROID_SIDE, CENTROID_SIDE, 0, 1 };
    const D3D12_RECT scissor = { 0, 0, CENTROID_SIDE, CENTROID_SIDE };
    D3D12_HEAP_PROPERTIES heap_props = { D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                                         D3D12_MEMORY_POOL_UNKNOWN, 0, 0 };
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = {0};
    D3D12_RANGE range = { 0, size }, none = { 0, 0 };
    ID3D12Resource *target, *stored, *result;
    D3D12_RESOURCE_DESC target_desc = {0};
    D3D12_ROOT_PARAMETER param = {0};
    ID3D12RootSignature *signature;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv;
    ID3D12PipelineState *pipeline;
    void *data;
    HRESULT hr;

    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    param.Descriptor.ShaderRegister = 1;
    signature = create_signature(&param, 1, 33);
    desc.pRootSignature = signature;
    desc.VS.pShaderBytecode = code->vs;
    desc.VS.BytecodeLength = code->vs_size;
    desc.PS.pShaderBytecode = code->ps;
    desc.PS.BytecodeLength = code->ps_size;
    desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    desc.SampleMask = mask;
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = FORMAT;
    desc.SampleDesc.Count = samples;
    if (FAILED(hr = ID3D12Device_CreateGraphicsPipelineState(device, &desc, &IID_ID3D12PipelineState,
                                                             (void **)&pipeline)))
        fail(33, "CreateGraphicsPipelineState with %s failed, %#lx", code->name, hr);

    target_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    target_desc.Width = target_desc.Height = CENTROID_SIDE;
    target_desc.DepthOrArraySize = target_desc.MipLevels = 1;
    target_desc.Format = FORMAT;
    target_desc.SampleDesc.Count = samples;
    target_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    if (FAILED(hr = ID3D12Device_CreateCommittedResource(device, &heap_props, D3D12_HEAP_FLAG_NONE,
                                                         &target_desc, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                         NULL, &IID_ID3D12Resource, (void **)&target)))
        fail(33, "creating a target with %u samples failed, %#lx", samples, hr);
    stored = create_buffer(D3D12_HEAP_TYPE_DEFAULT, size, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                           D3D12_RESOURCE_STATE_COMMON, 33);
    result = create_buffer(D3D12_HEAP_TYPE_READBACK, size, D3D12_RESOURCE_FLAG_NONE,
                           D3D12_RESOURCE_STATE_COPY_DEST, 33);

    record(33);
    rtv = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(rtv_heap);
    ID3D12Device_CreateRenderTargetView(device, target, NULL, rtv);
    ID3D12GraphicsCommandList_ClearRenderTargetView(list, rtv, clear_color, 0, NULL);
    ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &rtv, FALSE, NULL);
    ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, signature);
    ID3D12GraphicsCommandList_SetPipelineState(list, pipeline);
    ID3D12GraphicsCommandList_SetGraphicsRootUnorderedAccessView(
        list, 0, ID3D12Resource_GetGPUVirtualAddress(stored));
    ID3D12GraphicsCommandList_RSSetViewports(list, 1, &viewport);
    ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &scissor);
    ID3D12GraphicsCommandList_IASetPrimitiveTopology(list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D12GraphicsCommandList_DrawInstanced(list, 3, 1, 0, 0);
    transition(stored, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList_CopyResource(list, result, stored);
    execute(33);

    if (FAILED(hr = ID3D12Resource_Map(result, 0, &range, &data)))
        fail(33, "mapping the readback buffer failed, %#lx", hr);
    memcpy(seen, data, size);
    ID3D12Resource_Unmap(result, 0, &none);
    ID3D12Resource_Release(result);
    ID3D12Resource_Release(stored);
    ID3D12Resource_Release(target);
    ID3D12PipelineState_Release(pipeline);
    ID3D12RootSignature_Release(signature);
}

static BOOL is_near(float value, float want, float error)
{
    return value > want - error && value < want + error;
}

static BOOL is_at(const float *place, float x, float y)
{
    return is_near(place[0], x, 0.01f) && is_near(place[1], y, 0.01f);
}

/* Checks the centroids and the coverage, also in shaders that run per sample.
 * With all samples in the mask, a centroid is at the center of a pixel that is
 * covered whole, and else at its first covered sample. With fewer it is always
 * at the first covered sample that the mask has. In a shader that runs per
 * sample an input or SV_Position is at the sample with the sample modifier, and
 * a plain SV_Position at the center. The coverage is that of the whole pixel.
 * Every failure exits with 33. */
static void centroids(void)
{
    /* The triangle covers the right half of the first column of pixels, up to
     * the diagonal: the places of samples 1 and 3 of 4, which it covers there,
     * and the center. */
    static const float first[2] = { 14 / 16.0f, 6 / 16.0f }, third[2] = { 10 / 16.0f, 14 / 16.0f };
    static const float center[2] = { 0.5f, 0.5f };
    static const struct
    {
        UINT samples, mask, part_coverage, coverage;
        const float *part, *whole;
    } rows[] = {
        /* The center of a pixel of the first column is on the edge there. */
        { 1, ~0u, 0, 1, NULL, center },
        { 4, ~0u, 0xa, 0xf, first, center },
        { 4, 0x6, 0, 0, first, first },
        { 4, 0x8, 0, 0, third, third },
    };
    const UINT all = STORES_COVERAGE | STORES_INPUT | STORES_EVALUATED | STORES_POSITION;
    DWORD vs_dxil[ARRAYSIZE(centroid_vs_dxil)], ps_dxil[ARRAYSIZE(centroid_ps_dxil)];
    DWORD ps_plain_position_dxil[ARRAYSIZE(centroid_ps_plain_position_dxil)];
    DWORD ps_sample_position_dxil[ARRAYSIZE(centroid_ps_sample_position_dxil)];
    const struct code codes[] = {
        { "DXBC", centroid_vs_dxbc, centroid_ps_dxbc, sizeof(centroid_vs_dxbc), sizeof(centroid_ps_dxbc),
          all, NULL },
        { "DXIL", vs_dxil, ps_dxil, sizeof(vs_dxil), sizeof(ps_dxil), all, NULL },
        { "DXBC per sample", centroid_vs_dxbc, centroid_ps_sample_dxbc, sizeof(centroid_vs_dxbc),
          sizeof(centroid_ps_sample_dxbc), STORES_INPUT, first },
        { "DXBC per sample, plain position", centroid_vs_dxbc, centroid_ps_plain_position_dxbc,
          sizeof(centroid_vs_dxbc), sizeof(centroid_ps_plain_position_dxbc),
          STORES_POSITION | STORES_COVERAGE, center },
        { "DXIL per sample, plain position", vs_dxil, ps_plain_position_dxil, sizeof(vs_dxil),
          sizeof(ps_plain_position_dxil), STORES_POSITION | STORES_COVERAGE, center },
        { "DXBC with only a sample position", centroid_vs_dxbc, centroid_ps_sample_position_dxbc,
          sizeof(centroid_vs_dxbc), sizeof(centroid_ps_sample_position_dxbc), STORES_POSITION, first },
        { "DXIL with only a sample position", vs_dxil, ps_sample_position_dxil, sizeof(vs_dxil),
          sizeof(ps_sample_position_dxil), STORES_POSITION, first },
    };
    struct seen seen[CENTROID_SIDE * CENTROID_SIDE];
    UINT c, r, i;

    /* dxc leaves the checksum to dxil.dll. */
    memcpy(vs_dxil, centroid_vs_dxil, sizeof(vs_dxil));
    memcpy(ps_dxil, centroid_ps_dxil, sizeof(ps_dxil));
    memcpy(ps_plain_position_dxil, centroid_ps_plain_position_dxil, sizeof(ps_plain_position_dxil));
    memcpy(ps_sample_position_dxil, centroid_ps_sample_position_dxil, sizeof(ps_sample_position_dxil));
    set_dxbc_checksum(vs_dxil, sizeof(vs_dxil));
    set_dxbc_checksum(ps_dxil, sizeof(ps_dxil));
    set_dxbc_checksum(ps_plain_position_dxil, sizeof(ps_plain_position_dxil));
    set_dxbc_checksum(ps_sample_position_dxil, sizeof(ps_sample_position_dxil));
    for (c = 0; c < ARRAYSIZE(codes); c++)
        for (r = 0; r < ARRAYSIZE(rows); r++)
        {
            const UINT stores = codes[c].stores;

            if (codes[c].place && (rows[r].samples != 4 || rows[r].mask != ~0u)) continue;
            /* Mullion takes a shader for one that runs per sample only when it has
             * a sample index, and lets the first covered sample alone write (#710). */
            if (on_mullion && codes[c].ps == centroid_ps_sample_dxbc) continue;
            draw_centroids(&codes[c], rows[r].samples, rows[r].mask, seen);
            for (i = 0; i < ARRAYSIZE(seen); i++)
            {
                const UINT x = i % CENTROID_SIDE, y = i / CENTROID_SIDE;
                const float *place = codes[c].place ? codes[c].place : x ? rows[r].whole : rows[r].part;
                const UINT coverage = x ? rows[r].coverage : rows[r].part_coverage;
                const float at_x = place ? x + place[0] : 0, at_y = place ? y + place[1] : 0;
                const float depth = (2 * at_x + at_y) / 32, w = 64 / (16 + at_x + 2 * at_y);

                if (x + y > CENTROID_SIDE - 2) continue; /* on the diagonal or past it */
                if (stores & STORES_INPUT && place && !is_at(seen[i].input, x + place[0], y + place[1]))
                    fail(33, "%s: the input of pixel %u, %u is at %g, %g, not %g, %g, with %u samples "
                         "and mask %#x", codes[c].name, x, y, seen[i].input[0], seen[i].input[1],
                         x + place[0], y + place[1], rows[r].samples, rows[r].mask);
                if (stores & STORES_EVALUATED && place &&
                    !is_at(seen[i].evaluated, x + place[0], y + place[1]))
                    fail(33, "%s: EvaluateAttributeCentroid of pixel %u, %u is at %g, %g, not %g, %g, with %u "
                         "samples and mask %#x", codes[c].name, x, y, seen[i].evaluated[0],
                         seen[i].evaluated[1], x + place[0], y + place[1], rows[r].samples, rows[r].mask);
                if (stores & STORES_POSITION && place &&
                    !is_at(seen[i].position, x + place[0], y + place[1]))
                    fail(33, "%s: SV_Position of pixel %u, %u is at %g, %g, not %g, %g, with %u "
                         "samples and mask %#x", codes[c].name, x, y, seen[i].position[0],
                         seen[i].position[1], x + place[0], y + place[1], rows[r].samples, rows[r].mask);
                if (stores & STORES_POSITION && place && !is_near(seen[i].position[2], depth, 0.001f))
                    fail(33, "%s: SV_Position of pixel %u, %u has z %g, not %g, with %u samples "
                         "and mask %#x", codes[c].name, x, y, seen[i].position[2], depth, rows[r].samples,
                         rows[r].mask);
                if (stores & STORES_POSITION && place && !is_near(seen[i].position[3], w, 0.001f))
                    fail(33, "%s: SV_Position of pixel %u, %u has w %g, not %g, with %u samples "
                         "and mask %#x", codes[c].name, x, y, seen[i].position[3], w, rows[r].samples,
                         rows[r].mask);
                if (stores & STORES_COVERAGE && coverage && seen[i].coverage != coverage)
                    fail(33, "%s: SV_Coverage of pixel %u, %u is %#x, not %#x, with %u samples", codes[c].name,
                         x, y, seen[i].coverage, coverage, rows[r].samples);
            }
        }
    say("centroids, positions per sample and coverage, with DXBC and DXIL");
}

/* Fill <data> with block <n> of a texture: BC1 or BC7 of one mode, with
 * colors that depend on <n> and an alpha that is not 0 in any texel. */
static void bc_block(BYTE *data, DXGI_FORMAT format, UINT n)
{
    UINT hash = (n + 1) * 2654435761u;

    if (format == DXGI_FORMAT_BC1_UNORM)
    {
        /* color0 > color1 = 0 selects four colors, and index 0 is color0. */
        memset(data, 0, 8);
        data[0] = hash >> 16 | 1;
        data[1] = hash >> 24;
        return;
    }
    /* Mode 6, whose alpha ends at bit 63: both alphas are 127 of 127. */
    memcpy(data, &hash, 4);
    memcpy(data + 8, &hash, 4);
    memcpy(data + 12, &hash, 4);
    data[0] = (data[0] & 0x80) | 0x40;
    data[4] = hash >> 13;
    data[5] = hash >> 21;
    data[6] = 0xfe | (hash >> 29 & 1);
    data[7] = 0xff;
}

static ID3D12Resource *create_reserved(UINT width, UINT height, UINT mips, DXGI_FORMAT format)
{
    D3D12_RESOURCE_DESC desc = {0};
    ID3D12Resource *texture;
    HRESULT hr;

    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = mips;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_64KB_UNDEFINED_SWIZZLE;
    if (FAILED(hr = ID3D12Device_CreateReservedResource(
                   device, &desc, D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                   (void **)&texture)))
        fail(30, "creating a reserved %ux%u texture of format %u with %u mips failed, %#lx", width,
             height, format, mips, hr);
    return texture;
}

#define MAX_MIPS 12
#define TILE_BLOCK 1000000 /* bc_block's number for the first block of CopyTiles */

/* Write every mip of a reserved texture of <width> x <height> texels and
 * <format>, and of a committed one, then with CopyTiles the tile below the
 * first one, and return how many things are wrong, after a line for each: a
 * tile shape other than the standard one, another number of tiles in mip 0,
 * and mips that differ between the two textures in a shader's reads, or from
 * the written blocks in a copy back. The tiles are mapped in another texture
 * first and the mappings copied from there. With <sparse> the first tile gets
 * no memory and has to read 0, which it does not in a texture with all its
 * memory, and tile (1, 1) gets its mapping from a 260x260 texture. Where that
 * one has all its memory there is no mapping to copy, and the tile has to keep
 * its own. A BC1 texture is created with MipLevels 0, which stands for all.
 * The tile shape and CopyTiles are left out for a texture no higher than a
 * tile, and for one narrower than a tile whose mips are all packed: D3D12
 * allows that, and CopyTiles does not reach packed mips. */
static UINT bad_mips(UINT width, UINT height, DXGI_FORMAT format, BOOL sparse)
{
    static const char code[] =
        "Texture2D<float4> image : register(t0), want : register(t1);\n"
        "RWStructuredBuffer<uint> wrong : register(u0);\n"
        "cbuffer constants : register(b0) { uint2 size; uint mip; };\n"
        "[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID)\n"
        "{\n"
        "    int3 at = int3(id.xy, mip);\n"
        "    if (all(id.xy < size) && any(image.Load(at) != want.Load(at)))\n"
        "        InterlockedAdd(wrong[mip], 1);\n"
        "}\n";
    const D3D12_RESOURCE_STATES read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |
                                       D3D12_RESOURCE_STATE_COPY_SOURCE;
    const UINT bc = format == DXGI_FORMAT_BC1_UNORM ? 1 : 7, block_size = bc == 1 ? 8 : 16;
    /* The standard shape of a tile, and the rows and row size of its blocks. */
    const UINT tile_width = bc == 1 ? 512 : 256, tile_height = 256;
    const UINT tile_rows = tile_height / 4, tile_pitch = tile_width / 4 * block_size;
    /* Whether mip 0 has a second tile below the first. */
    BOOL tiled = height > tile_height;
    D3D12_HEAP_PROPERTIES default_heap = { D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                                           D3D12_MEMORY_POOL_UNKNOWN, 0, 0 };
    D3D12_DESCRIPTOR_HEAP_DESC descriptors = { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2,
                                               D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
    D3D12_TEXTURE_COPY_LOCATION texture_loc = {0}, buffer_loc = {0};
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprints[MAX_MIPS];
    D3D12_TILE_RANGE_FLAGS flags = D3D12_TILE_RANGE_FLAG_NONE;
    /* reserved, committed, the reserved one mapped first, and the 260x260 one */
    ID3D12Resource *textures[4] = {0}, *upload, *wrong, *result;
    D3D12_TILED_RESOURCE_COORDINATE tile = {0}, below = { 0, 1, 0, 0 }, other = { 1, 1, 0, 0 };
    D3D12_TILE_REGION_SIZE region = {0}, one = { 1, FALSE, 0, 0, 0 };
    D3D12_BOX box = { 0, 0, 0, min(width, tile_width),
                      tiled ? min(height - tile_height, tile_height) : 0, 1 };
    D3D12_SUBRESOURCE_TILING tiling = {0};
    D3D12_PACKED_MIP_INFO packed = {0};
    D3D12_SHADER_RESOURCE_VIEW_DESC view = {0};
    UINT64 row_sizes[MAX_MIPS], tile_data, size;
    UINT rows[MAX_MIPS], heap_offset = 0, tilings = 1, tiles, mips, mip, i, n, x, y, bad = 0;
    D3D12_CPU_DESCRIPTOR_HANDLE descriptor;
    ID3D12DescriptorHeap *descriptor_heap;
    D3D12_HEAP_DESC heap_desc = {0};
    D3D12_RESOURCE_DESC desc = {0};
    ID3D12RootSignature *signature;
    ID3D12PipelineState *pipeline;
    D3D12_TILE_SHAPE shape;
    ID3D12Heap *heap;
    BYTE *data;
    HRESULT hr;

    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    for (i = max(width, height); i; i >>= 1) desc.MipLevels++;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    if (FAILED(hr = ID3D12Device_CreateCommittedResource(
                   device, &default_heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                   NULL, &IID_ID3D12Resource, (void **)&textures[1])))
        fail(30, "creating a committed BC%u texture failed, %#lx", bc, hr);
    ID3D12Device_GetCopyableFootprints(device, &desc, 0, desc.MipLevels, 0, footprints, rows,
                                       row_sizes, &size);
    /* The blocks of the tile follow those of the mips. */
    tile_data = (size + 511) & ~511ull;
    mips = desc.MipLevels;
    textures[0] = create_reserved(width, height, bc == 1 ? 0 : mips, format);
    textures[2] = create_reserved(width, height, mips, format);
    if (sparse) textures[3] = create_reserved(260, 260, 9, format);
    ID3D12Device_GetResourceTiling(device, textures[0], &tiles, &packed, &shape, &tilings, 0,
                                   &tiling);
    if (tiled && width < tile_width && !packed.NumStandardMips)
    {
        say("all mips of a reserved %ux%u BC%u texture are packed, its tile shape and CopyTiles "
            "are left out", width, height, bc);
        tiled = FALSE;
    }
    if (tiled &&
        (!packed.NumStandardMips ||
         shape.WidthInTexels != tile_width || shape.HeightInTexels != tile_height ||
         shape.DepthInTexels != 1 || tiling.WidthInTiles != (width + tile_width - 1) / tile_width ||
         tiling.HeightInTiles != (height + tile_height - 1) / tile_height))
    {
        say("a reserved %ux%u BC%u texture has tiles of %ux%ux%u texels, not %ux%ux1, %ux%u of "
            "them in mip 0, and %u mips that are not packed", width, height, bc,
            shape.WidthInTexels, shape.HeightInTexels, shape.DepthInTexels, tile_width,
            tile_height, tiling.WidthInTiles, tiling.HeightInTiles, packed.NumStandardMips);
        bad++;
    }
    heap_desc.SizeInBytes = (UINT64)(tiles + 1) * 65536;
    heap_desc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap_desc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
    if (FAILED(hr = ID3D12Device_CreateHeap(device, &heap_desc, &IID_ID3D12Heap, (void **)&heap)))
        fail(30, "creating a heap of %u tiles failed, %#lx", tiles, hr);
    tile.X = sparse;
    region.NumTiles = tiles - sparse;
    ID3D12CommandQueue_UpdateTileMappings(queue, textures[2], 1, &tile, &region, heap, 1, &flags,
                                          &heap_offset, &region.NumTiles,
                                          D3D12_TILE_MAPPING_FLAG_NONE);
    ID3D12CommandQueue_CopyTileMappings(queue, textures[0], &tile, textures[2], &tile, &region,
                                        D3D12_TILE_MAPPING_FLAG_NONE);
    if (sparse)
    {
        /* The last page, which no tile of the other two textures has. */
        ID3D12CommandQueue_UpdateTileMappings(queue, textures[3], 1, NULL, &one, heap, 1, &flags,
                                              &tiles, &one.NumTiles, D3D12_TILE_MAPPING_FLAG_NONE);
        tile.X = 0;
        ID3D12CommandQueue_CopyTileMappings(queue, textures[0], &other, textures[3], &tile, &one,
                                            D3D12_TILE_MAPPING_FLAG_NONE);
    }

    if (FAILED(hr = ID3D12Device_CreateDescriptorHeap(device, &descriptors,
                                                      &IID_ID3D12DescriptorHeap,
                                                      (void **)&descriptor_heap)))
        fail(30, "CreateDescriptorHeap(CBV_SRV_UAV) failed, %#lx", hr);
    view.Format = format;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture2D.MipLevels = mips;
    descriptor = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(descriptor_heap);
    for (i = 0; i < 2; i++)
    {
        ID3D12Device_CreateShaderResourceView(device, textures[i], &view, descriptor);
        descriptor.ptr += ID3D12Device_GetDescriptorHandleIncrementSize(
            device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }
    create_pipeline(code, 2, 3, &signature, &pipeline);

    upload = create_buffer(D3D12_HEAP_TYPE_UPLOAD, tile_data + 65536, D3D12_RESOURCE_FLAG_NONE,
                           D3D12_RESOURCE_STATE_GENERIC_READ, 30);
    wrong = create_buffer(D3D12_HEAP_TYPE_DEFAULT, MAX_MIPS * 4,
                          D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON,
                          30);
    result = create_buffer(D3D12_HEAP_TYPE_READBACK, tile_data + MAX_MIPS * 4,
                           D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, 30);
    if (FAILED(hr = ID3D12Resource_Map(upload, 0, NULL, (void **)&data)))
        fail(30, "mapping the upload buffer failed, %#lx", hr);
    for (mip = 0, n = 0; mip < mips; mip++)
        for (y = 0; y < rows[mip]; y++)
            for (x = 0; x < row_sizes[mip]; x += block_size)
                bc_block(data + footprints[mip].Offset + y * footprints[mip].Footprint.RowPitch + x,
                         format, n++);
    for (i = 0; i < 65536 / block_size; i++)
        bc_block(data + tile_data + i * block_size, format, TILE_BLOCK + i);

    record(30);
    texture_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    buffer_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    buffer_loc.pResource = upload;
    for (i = 0; i < 2; i++)
    {
        texture_loc.pResource = textures[i];
        for (mip = 0; mip < mips; mip++)
        {
            texture_loc.SubresourceIndex = mip;
            buffer_loc.PlacedFootprint = footprints[mip];
            ID3D12GraphicsCommandList_CopyTextureRegion(list, &texture_loc, 0, 0, 0, &buffer_loc,
                                                        NULL);
        }
        if (tiled && !i)
            ID3D12GraphicsCommandList_CopyTiles(
                list, textures[0], &below, &one, upload, tile_data,
                D3D12_TILE_COPY_FLAG_LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE);
        else if (tiled)
        {
            texture_loc.SubresourceIndex = 0;
            buffer_loc.PlacedFootprint = footprints[0];
            buffer_loc.PlacedFootprint.Offset = tile_data;
            buffer_loc.PlacedFootprint.Footprint.Width = tile_width;
            buffer_loc.PlacedFootprint.Footprint.Height = tile_height;
            buffer_loc.PlacedFootprint.Footprint.RowPitch = tile_pitch;
            ID3D12GraphicsCommandList_CopyTextureRegion(list, &texture_loc, 0, tile_height, 0,
                                                        &buffer_loc, &box);
        }
        transition(textures[i], D3D12_RESOURCE_STATE_COPY_DEST, read);
    }
    texture_loc.pResource = textures[0];
    buffer_loc.pResource = result;
    for (mip = 0; mip < mips; mip++)
    {
        texture_loc.SubresourceIndex = mip;
        buffer_loc.PlacedFootprint = footprints[mip];
        ID3D12GraphicsCommandList_CopyTextureRegion(list, &buffer_loc, 0, 0, 0, &texture_loc, NULL);
    }
    ID3D12GraphicsCommandList_SetDescriptorHeaps(list, 1, &descriptor_heap);
    ID3D12GraphicsCommandList_SetComputeRootSignature(list, signature);
    ID3D12GraphicsCommandList_SetPipelineState(list, pipeline);
    ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(
        list, 0, ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(descriptor_heap));
    ID3D12GraphicsCommandList_SetComputeRootUnorderedAccessView(
        list, 1, ID3D12Resource_GetGPUVirtualAddress(wrong));
    for (mip = 0; mip < mips; mip++)
    {
        UINT constants[3] = { max(width >> mip, 1), max(height >> mip, 1), mip };

        ID3D12GraphicsCommandList_SetComputeRoot32BitConstants(list, 2, 3, constants, 0);
        ID3D12GraphicsCommandList_Dispatch(list, (constants[0] + 7) / 8, (constants[1] + 7) / 8, 1);
    }
    transition(wrong, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    ID3D12GraphicsCommandList_CopyBufferRegion(list, result, tile_data, wrong, 0, MAX_MIPS * 4);
    execute(30);

    if (FAILED(hr = ID3D12Resource_Map(result, 0, NULL, (void **)&data)))
        fail(30, "mapping the readback buffer failed, %#lx", hr);
    for (mip = 0, n = 0; mip < mips; mip++)
    {
        UINT read_wrong = ((UINT *)(data + tile_data))[mip], copied_wrong = 0;
        UINT want_wrong = sparse && !mip ? tile_width * tile_height : 0;

        for (y = 0; y < rows[mip]; y++)
            for (x = 0; x < row_sizes[mip]; x += block_size)
            {
                BYTE want[16];

                bc_block(want, format, n++);
                if (want_wrong && x < tile_pitch && y < tile_rows)
                    memset(want, 0, sizeof(want));
                if (tiled && !mip && x < tile_pitch && y / tile_rows == 1)
                    bc_block(want, format,
                             TILE_BLOCK + (y - tile_rows) * (tile_width / 4) + x / block_size);
                copied_wrong += !!memcmp(data + footprints[mip].Offset + x +
                                             y * footprints[mip].Footprint.RowPitch,
                                         want, block_size);
            }
        if (read_wrong == want_wrong && !copied_wrong) continue;
        say("mip %u of a reserved %ux%u BC%u texture: a shader read %u texels unlike a committed "
            "one's, not %u, and %u blocks were copied back wrong", mip, width, height, bc,
            read_wrong, want_wrong, copied_wrong);
        bad++;
    }

    ID3D12Resource_Release(result);
    ID3D12Resource_Release(wrong);
    ID3D12Resource_Release(upload);
    ID3D12PipelineState_Release(pipeline);
    ID3D12RootSignature_Release(signature);
    ID3D12DescriptorHeap_Release(descriptor_heap);
    for (i = 0; i < 4; i++)
        if (textures[i]) ID3D12Resource_Release(textures[i]);
    ID3D12Heap_Release(heap);
    return bad;
}

/* Every mip of reserved BC textures, see bad_mips: 1024x1024, which has to be
 * sparse, and three sizes of which Metal loses mips in a sparse texture: 4x4
 * is a single block, whose mips are all lost. Exits with 30 if anything is
 * wrong. */
static void reserved_mips(void)
{
    static const DXGI_FORMAT formats[2] = { DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC7_UNORM };
    UINT i, bad = 0;

    for (i = 0; i < 2; i++)
    {
        bad += bad_mips(1024, 1024, formats[i], TRUE);
        bad += bad_mips(260, 260, formats[i], FALSE);
        bad += bad_mips(4, 4, formats[i], FALSE);
        bad += bad_mips(256, 2052, formats[i], FALSE);
    }
    if (bad) fail(30, "%u things are wrong in reserved BC textures", bad);
    say("every mip of reserved BC1 and BC7 textures read right, tiles have the standard shape, and "
        "one without memory reads zero");
}

static UINT64 memory_usage(IDXGIAdapter3 *adapter)
{
    DXGI_QUERY_VIDEO_MEMORY_INFO info;
    HRESULT hr;

    if (FAILED(hr = IDXGIAdapter3_QueryVideoMemoryInfo(adapter, 0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL,
                                                       &info)))
        fail(30, "QueryVideoMemoryInfo failed, %#lx", hr);
    return info.CurrentUsage;
}

/* Create a reserved BC7 texture of RESERVED_SIZE x RESERVED_SIZE texels, map
 * its tile (RESERVED_X, RESERVED_Y) to a heap of one tile, copy
 * RESERVED_BLOCKS x RESERVED_BLOCKS blocks to the start of that tile and of
 * the tile before it, which has no memory, and read both back: the first has
 * to hold the blocks, the second zeros. The adapter's memory usage must not
 * grow by a quarter of the texture's size meanwhile: a D3D12 without sparse
 * textures of BC formats backs all of it. A committed texture of that size
 * has to raise the usage by half of it or more, or the usage says nothing.
 * Every failure exits with 30. */
#define RESERVED_SIZE 16384
#define RESERVED_X 5
#define RESERVED_Y 3
#define RESERVED_TILE 256
#define RESERVED_BLOCKS 8

static void reserved_texture(IDXGIAdapter1 *adapter)
{
    const UINT64 full = (UINT64)RESERVED_SIZE * RESERVED_SIZE;
    const UINT pitch = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT, size = pitch * RESERVED_BLOCKS;
    D3D12_HEAP_DESC heap_desc = {0};
    D3D12_RESOURCE_DESC desc = {0};
    D3D12_TILED_RESOURCE_COORDINATE tile = { RESERVED_X, RESERVED_Y, 0, 0 };
    D3D12_TILE_REGION_SIZE region = { 1, FALSE, 0, 0, 0 };
    D3D12_TILE_RANGE_FLAGS flags = D3D12_TILE_RANGE_FLAG_NONE;
    D3D12_TEXTURE_COPY_LOCATION texture_loc = {0}, buffer_loc = {0};
    D3D12_RANGE range = { 0, 2 * size }, written = { 0, 0 };
    ID3D12Resource *texture, *buffers[2];
    UINT heap_offset = 0, tile_count = 1, tiles = 0;
    D3D12_TILE_SHAPE shape = {0};
    IDXGIAdapter3 *adapter3;
    D3D12_HEAP_PROPERTIES committed_heap = { D3D12_HEAP_TYPE_DEFAULT,
                                             D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                                             D3D12_MEMORY_POOL_UNKNOWN, 0, 0 };
    UINT64 before, after, with_committed;
    ID3D12Resource *committed;
    ID3D12Heap *heap;
    UINT i, x, y;
    BYTE *data;
    HRESULT hr;

    if (FAILED(hr = IDXGIAdapter1_QueryInterface(adapter, &IID_IDXGIAdapter3, (void **)&adapter3)))
        fail(30, "the adapter has no IDXGIAdapter3, %#lx", hr);
    buffers[0] = create_buffer(D3D12_HEAP_TYPE_UPLOAD, 2 * size, D3D12_RESOURCE_FLAG_NONE,
                               D3D12_RESOURCE_STATE_GENERIC_READ, 30);
    buffers[1] = create_buffer(D3D12_HEAP_TYPE_READBACK, 2 * size, D3D12_RESOURCE_FLAG_NONE,
                               D3D12_RESOURCE_STATE_COPY_DEST, 30);
    if (FAILED(hr = ID3D12Resource_Map(buffers[0], 0, &written, (void **)&data)))
        fail(30, "mapping the upload buffer failed, %#lx", hr);
    for (i = 0; i < 2 * size; i++) data[i] = (BYTE)(i * 7 + i / pitch + 1);
    ID3D12Resource_Unmap(buffers[0], 0, NULL);

    before = memory_usage(adapter3);
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = RESERVED_SIZE;
    desc.Height = RESERVED_SIZE;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_BC7_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_64KB_UNDEFINED_SWIZZLE;
    if (FAILED(hr = ID3D12Device_CreateReservedResource(device, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                                        NULL, &IID_ID3D12Resource, (void **)&texture)))
        fail(30, "creating a reserved BC7 texture failed, %#lx", hr);
    ID3D12Device_GetResourceTiling(device, texture, &tiles, NULL, &shape, NULL, 0, NULL);
    if (tiles != full / 65536 || shape.WidthInTexels != RESERVED_TILE ||
        shape.HeightInTexels != RESERVED_TILE)
        fail(30, "the reserved BC7 texture has %u tiles of %ux%u texels", tiles, shape.WidthInTexels,
             shape.HeightInTexels);
    heap_desc.SizeInBytes = 65536;
    heap_desc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap_desc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
    if (FAILED(hr = ID3D12Device_CreateHeap(device, &heap_desc, &IID_ID3D12Heap, (void **)&heap)))
        fail(30, "creating a heap of one tile failed, %#lx", hr);
    ID3D12CommandQueue_UpdateTileMappings(queue, texture, 1, &tile, &region, heap, 1, &flags,
                                          &heap_offset, &tile_count, D3D12_TILE_MAPPING_FLAG_NONE);

    record(30);
    texture_loc.pResource = texture;
    texture_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    buffer_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    buffer_loc.PlacedFootprint.Footprint.Format = desc.Format;
    buffer_loc.PlacedFootprint.Footprint.Width = RESERVED_BLOCKS * 4;
    buffer_loc.PlacedFootprint.Footprint.Height = RESERVED_BLOCKS * 4;
    buffer_loc.PlacedFootprint.Footprint.Depth = 1;
    buffer_loc.PlacedFootprint.Footprint.RowPitch = pitch;
    /* The mapped tile first, then the one before it. */
    for (i = 0; i < 2; i++)
    {
        buffer_loc.pResource = buffers[0];
        buffer_loc.PlacedFootprint.Offset = i * size;
        ID3D12GraphicsCommandList_CopyTextureRegion(list, &texture_loc,
                                                    (RESERVED_X - i) * RESERVED_TILE,
                                                    RESERVED_Y * RESERVED_TILE, 0, &buffer_loc,
                                                    NULL);
    }
    transition(texture, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    for (i = 0; i < 2; i++)
    {
        D3D12_BOX box = { (RESERVED_X - i) * RESERVED_TILE, RESERVED_Y * RESERVED_TILE, 0,
                          (RESERVED_X - i) * RESERVED_TILE + RESERVED_BLOCKS * 4,
                          RESERVED_Y * RESERVED_TILE + RESERVED_BLOCKS * 4, 1 };
        buffer_loc.pResource = buffers[1];
        buffer_loc.PlacedFootprint.Offset = i * size;
        ID3D12GraphicsCommandList_CopyTextureRegion(list, &buffer_loc, 0, 0, 0, &texture_loc, &box);
    }
    execute(30);
    after = memory_usage(adapter3);
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    if (FAILED(hr = ID3D12Device_CreateCommittedResource(
                   device, &committed_heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON,
                   NULL, &IID_ID3D12Resource, (void **)&committed)))
        fail(30, "creating a committed BC7 texture failed, %#lx", hr);
    with_committed = memory_usage(adapter3);
    ID3D12Resource_Release(committed);

    if (FAILED(hr = ID3D12Resource_Map(buffers[1], 0, &range, (void **)&data)))
        fail(30, "mapping the readback buffer failed, %#lx", hr);
    for (i = 0; i < 2; i++)
        for (y = 0; y < RESERVED_BLOCKS; y++)
            for (x = 0; x < RESERVED_BLOCKS * 16; x++)
            {
                UINT at = i * size + y * pitch + x;
                BYTE want = i ? 0 : (BYTE)(at * 7 + y + 1);

                if (data[at] != want)
                    fail(30, "byte %u of block row %u in the %s tile of a reserved BC7 texture is "
                         "%#x, not %#x", x, y, i ? "unmapped" : "mapped", data[at], want);
            }
    ID3D12Resource_Unmap(buffers[1], 0, &written);
    if (after > before && after - before > full / 4)
        fail(30, "a reserved BC7 texture of %llu MiB with one tile mapped took %llu MiB",
             (unsigned long long)(full >> 20), (unsigned long long)((after - before) >> 20));
    if (with_committed < after + full / 2)
        fail(30, "a committed BC7 texture of %llu MiB changed the memory usage by %+lld KiB only",
             (unsigned long long)(full >> 20),
             ((long long)with_committed - (long long)after) / 1024);
    say("reserved BC7 texture of %llu MiB with one tile mapped: its blocks read back, memory "
        "usage %+lld KiB, a committed one %+lld KiB", (unsigned long long)(full >> 20),
        ((long long)after - (long long)before) / 1024,
        ((long long)with_committed - (long long)after) / 1024);

    ID3D12Resource_Release(texture);
    ID3D12Heap_Release(heap);
    ID3D12Resource_Release(buffers[0]);
    ID3D12Resource_Release(buffers[1]);
    IDXGIAdapter3_Release(adapter3);
}

static void check_luid(const char *which, LUID luid, LUID want)
{
    if (luid.LowPart != want.LowPart || luid.HighPart != want.HighPart)
        fail(8, "the device %s reports the LUID %08lx:%08lx, the adapter has %08lx:%08lx", which,
             luid.HighPart, luid.LowPart, want.HighPart, want.LowPart);
}

int main(int argc, char **argv)
{
    D3D12_COMMAND_QUEUE_DESC queue_desc = { D3D12_COMMAND_LIST_TYPE_DIRECT, 0,
                                            D3D12_COMMAND_QUEUE_FLAG_NONE, 0 };
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = { D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1,
                                             D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0 };
    D3D12_HEAP_PROPERTIES heap_props = { D3D12_HEAP_TYPE_READBACK, D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                                         D3D12_MEMORY_POOL_UNKNOWN, 0, 0 };
    D3D12_RESOURCE_DESC buffer_desc = {0};
    PFN_D3D12_CREATE_DEVICE create_device;
    PFN_CreateDXGIFactory1 create_factory;
    IDXGISwapChain1 *swapchain1, *refused;
    IDXGISwapChain3 *swapchain3;
    IDXGISwapChain4 *swapchain4;
    ID3D12Resource *buffers[2];
    ID3D12CommandQueue *compute;
    DXGI_FRAME_STATISTICS stats;
    DXGI_SWAP_CHAIN_DESC1 desc;
    DXGI_ADAPTER_DESC1 adapter_desc;
    DXGI_OUTPUT_DESC output_desc;
    IDXGIAdapter1 *adapter;
    IDXGIFactory2 *factory;
    ID3D12Device *device2;
    IDXGIOutput *output;
    HMODULE dxgi, d3d12;
    char name[512], output_name[128];
    HRESULT hr, stats_hr;
    HANDLE latency;
    BOOL fullscreen;
    HWND window;
    int i;

    /* DXGI and the adapter. */
    if (!(dxgi = LoadLibraryA("dxgi.dll")))
        fail(2, "cannot load dxgi.dll, error %lu", GetLastError());
    if (!(create_factory = (PFN_CreateDXGIFactory1)(void *)GetProcAddress(dxgi, "CreateDXGIFactory1")))
        fail(2, "dxgi.dll has no CreateDXGIFactory1");
    if (FAILED(hr = create_factory(&IID_IDXGIFactory2, (void **)&factory)))
        fail(3, "CreateDXGIFactory1 failed, %#lx", hr);
    if (FAILED(hr = IDXGIFactory2_EnumAdapters1(factory, 0, &adapter)))
        fail(4, "EnumAdapters1(0) failed, %#lx", hr);
    if (FAILED(hr = IDXGIAdapter1_GetDesc1(adapter, &adapter_desc)))
        fail(4, "IDXGIAdapter1::GetDesc1 failed, %#lx", hr);
    utf8(adapter_desc.Description, name, sizeof(name));
    say("dxgi adapter %s, LUID %08lx:%08lx", name, adapter_desc.AdapterLuid.HighPart,
        adapter_desc.AdapterLuid.LowPart);

    /* The devices, with and without the adapter. */
    if (!(d3d12 = LoadLibraryA("d3d12.dll")))
        fail(5, "cannot load d3d12.dll, error %lu", GetLastError());
    if (!(create_device = (PFN_D3D12_CREATE_DEVICE)(void *)GetProcAddress(d3d12, "D3D12CreateDevice")))
        fail(5, "d3d12.dll has no D3D12CreateDevice");
    if (FAILED(hr = create_device((IUnknown *)adapter, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device,
                                  (void **)&device)))
        fail(6, "D3D12CreateDevice on the dxgi adapter failed, %#lx", hr);
    if (FAILED(hr = create_device(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device,
                                  (void **)&device2)))
        fail(7, "D3D12CreateDevice without an adapter failed, %#lx", hr);
    check_luid("on the adapter", ID3D12Device_GetAdapterLuid(device), adapter_desc.AdapterLuid);
    check_luid("without an adapter", ID3D12Device_GetAdapterLuid(device2), adapter_desc.AdapterLuid);
    ID3D12Device_Release(device2);
    say("d3d12 devices with and without the adapter, both on its LUID");

    /* The queue and what each frame records with. */
    if (FAILED(hr = ID3D12Device_CreateCommandQueue(device, &queue_desc, &IID_ID3D12CommandQueue,
                                                    (void **)&queue)))
        fail(9, "CreateCommandQueue(DIRECT) failed, %#lx", hr);
    if (FAILED(hr = ID3D12Device_CreateCommandAllocator(device, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                        &IID_ID3D12CommandAllocator,
                                                        (void **)&allocator)))
        fail(14, "CreateCommandAllocator failed, %#lx", hr);
    if (FAILED(hr = ID3D12Device_CreateCommandList(device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                   allocator, NULL,
                                                   &IID_ID3D12GraphicsCommandList,
                                                   (void **)&list)))
        fail(14, "CreateCommandList failed, %#lx", hr);
    ID3D12GraphicsCommandList_Close(list);
    if (FAILED(hr = ID3D12Device_CreateFence(device, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence,
                                             (void **)&fence)))
        fail(14, "CreateFence failed, %#lx", hr);
    if (!(fence_event = CreateEventA(NULL, FALSE, FALSE, NULL)))
        fail(14, "CreateEvent failed, error %lu", GetLastError());
    if (FAILED(hr = ID3D12Device_CreateDescriptorHeap(device, &heap_desc,
                                                      &IID_ID3D12DescriptorHeap,
                                                      (void **)&rtv_heap)))
        fail(14, "CreateDescriptorHeap(RTV) failed, %#lx", hr);
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
    buffer_desc.Height = 1;
    buffer_desc.DepthOrArraySize = 1;
    buffer_desc.MipLevels = 1;
    buffer_desc.SampleDesc.Count = 1;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(hr = ID3D12Device_CreateCommittedResource(device, &heap_props, D3D12_HEAP_FLAG_NONE,
                                                         &buffer_desc,
                                                         D3D12_RESOURCE_STATE_COPY_DEST, NULL,
                                                         &IID_ID3D12Resource,
                                                         (void **)&readback)))
        fail(14, "creating the readback buffer failed, %#lx", hr);

    /* A flip-model swapchain for a visible window. */
    window = create_window("wine-build smoke test");
    swapchain_desc(&desc, 0);
    if (FAILED(hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)queue, window, &desc,
                                                         NULL, NULL, &swapchain1)))
        fail(11, "CreateSwapChainForHwnd failed, %#lx", hr);
    if (FAILED(hr = IDXGISwapChain1_QueryInterface(swapchain1, &IID_IDXGISwapChain3,
                                                   (void **)&swapchain3)))
        fail(12, "the swapchain has no IDXGISwapChain3, %#lx", hr);
    if (FAILED(hr = IDXGISwapChain1_QueryInterface(swapchain1, &IID_IDXGISwapChain4,
                                                   (void **)&swapchain4)))
        fail(12, "the swapchain has no IDXGISwapChain4, %#lx", hr);
    get_buffers(swapchain3, buffers, 13);
    frame(swapchain3, buffers, 1, 15);
    for (i = 1; i < FRAMES; i++) frame(swapchain3, buffers, 0, 15);
    say("swapchain %ux%u presents %d frames, the clear color reads back", WIDTH, HEIGHT, FRAMES);

    if (FAILED(hr = IDXGISwapChain1_GetContainingOutput(swapchain1, &output)))
        fail(16, "GetContainingOutput failed, %#lx", hr);
    if (FAILED(hr = IDXGIOutput_GetDesc(output, &output_desc)))
        fail(16, "IDXGIOutput::GetDesc failed, %#lx", hr);
    IDXGIOutput_Release(output);
    /* The first call, and the first after a mode change, may say the
     * statistics are disjoint; that is a valid answer too. */
    stats_hr = IDXGISwapChain1_GetFrameStatistics(swapchain1, &stats);
    if (FAILED(stats_hr) && stats_hr != DXGI_ERROR_FRAME_STATISTICS_DISJOINT)
        fail(17, "GetFrameStatistics failed, %#lx", stats_hr);
    output = NULL;
    if (FAILED(hr = IDXGISwapChain1_GetFullscreenState(swapchain1, &fullscreen, &output)))
        fail(17, "GetFullscreenState failed, %#lx", hr);
    if (fullscreen) fail(17, "GetFullscreenState says fullscreen for a windowed swapchain");
    if (output) IDXGIOutput_Release(output);
    say("output %s, frame statistics %#lx (present count %u), windowed",
        utf8(output_desc.DeviceName, output_name, sizeof(output_name)), stats_hr,
        SUCCEEDED(stats_hr) ? stats.PresentCount : 0);

    /* The same swapchain with other buffers. */
    release_buffers(buffers);
    if (FAILED(hr = IDXGISwapChain4_ResizeBuffers(swapchain4, 0, WIDTH * 2, HEIGHT * 2,
                                                  DXGI_FORMAT_UNKNOWN, 0)))
        fail(18, "ResizeBuffers failed, %#lx", hr);
    if (FAILED(hr = IDXGISwapChain1_GetDesc1(swapchain1, &desc)))
        fail(18, "GetDesc1 failed, %#lx", hr);
    if (desc.Width != WIDTH * 2 || desc.Height != HEIGHT * 2)
        fail(18, "the resized swapchain is %ux%u, not %ux%u", desc.Width, desc.Height,
             WIDTH * 2, HEIGHT * 2);
    get_buffers(swapchain3, buffers, 19);
    frame(swapchain3, buffers, 1, 20);
    for (i = 1; i < FRAMES; i++) frame(swapchain3, buffers, 0, 20);
    say("resized to %ux%u, presents again", desc.Width, desc.Height);
    release_buffers(buffers);
    IDXGISwapChain4_Release(swapchain4);
    IDXGISwapChain3_Release(swapchain3);
    IDXGISwapChain1_Release(swapchain1);
    DestroyWindow(window);

    /* A swapchain with a frame latency waitable object, on a window of its
     * own: each frame waits for the handle before it renders. */
    window = create_window("wine-build smoke test, waitable");
    swapchain_desc(&desc, DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
    if (FAILED(hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)queue, window, &desc,
                                                         NULL, NULL, &swapchain1)))
        fail(21, "CreateSwapChainForHwnd with a waitable object failed, %#lx", hr);
    if (FAILED(hr = IDXGISwapChain1_QueryInterface(swapchain1, &IID_IDXGISwapChain3,
                                                   (void **)&swapchain3)))
        fail(21, "the waitable swapchain has no IDXGISwapChain3, %#lx", hr);
    if (FAILED(hr = IDXGISwapChain3_SetMaximumFrameLatency(swapchain3, 1)))
        fail(22, "SetMaximumFrameLatency(1) failed, %#lx", hr);
    if (!(latency = IDXGISwapChain3_GetFrameLatencyWaitableObject(swapchain3)))
        fail(22, "GetFrameLatencyWaitableObject returned no handle");
    get_buffers(swapchain3, buffers, 21);
    for (i = 0; i < FRAMES; i++)
    {
        if (WaitForSingleObjectEx(latency, 5000, TRUE) != WAIT_OBJECT_0)
            fail(23, "the frame latency handle was not signaled within 5 seconds in frame %d", i);
        frame(swapchain3, buffers, i == 0, 24);
    }
    say("waitable swapchain presents %d frames", FRAMES);
    CloseHandle(latency);
    release_buffers(buffers);
    IDXGISwapChain3_Release(swapchain3);
    IDXGISwapChain1_Release(swapchain1);
    DestroyWindow(window);

    /* What Windows refuses: a swapchain on a queue that cannot present, and
     * one for the desktop window. */
    window = create_window("wine-build smoke test, refused");
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    if (FAILED(hr = ID3D12Device_CreateCommandQueue(device, &queue_desc, &IID_ID3D12CommandQueue,
                                                    (void **)&compute)))
        fail(25, "CreateCommandQueue(COMPUTE) failed, %#lx", hr);
    swapchain_desc(&desc, 0);
    hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)compute, window, &desc, NULL,
                                              NULL, &refused);
    if (SUCCEEDED(hr)) IDXGISwapChain1_Release(refused);
    if (hr != DXGI_ERROR_INVALID_CALL)
        fail(26, "CreateSwapChainForHwnd on a compute queue returned %#lx, not "
             "DXGI_ERROR_INVALID_CALL", hr);
    ID3D12CommandQueue_Release(compute);
    hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)queue, GetDesktopWindow(), &desc,
                                              NULL, NULL, &refused);
    if (SUCCEEDED(hr)) IDXGISwapChain1_Release(refused);
    if (hr != E_ACCESSDENIED)
        fail(27, "CreateSwapChainForHwnd for the desktop window returned %#lx, not "
             "E_ACCESSDENIED", hr);
    DestroyWindow(window);
    say("swapchains on a compute queue and for the desktop window are refused");

    on_mullion = argc > 1 && !strcmp(argv[1], "dxmt-mullion");
    timestamp_heaps();
    reserved_fallbacks();
    reserved_mips();
    reserved_texture(adapter);
    bit_counts();
    mesa_dxil();
    centroids();
    selected_sums();
    shared_texture();

    ID3D12Resource_Release(readback);
    ID3D12DescriptorHeap_Release(rtv_heap);
    CloseHandle(fence_event);
    ID3D12Fence_Release(fence);
    ID3D12GraphicsCommandList_Release(list);
    ID3D12CommandAllocator_Release(allocator);
    ID3D12CommandQueue_Release(queue);
    ID3D12Device_Release(device);
    IDXGIAdapter1_Release(adapter);
    IDXGIFactory2_Release(factory);
    say("d3d12 works on %s", name);
    return 0;
}
