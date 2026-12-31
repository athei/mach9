/* The DXMT program bundle-wine.sh builds for x86_64 and i686 and runs under
 * the bundled wine, once per case, with the case name as its argument. It
 * also builds for aarch64, for runs by hand:
 *
 * - bytecode: DXMT's D3D11 device reads shader bytecode within the length
 *   the application passes, not the container size the bytecode's own header
 *   states. CreateInputLayout and CreateGeometryShaderWithStreamOutput get a
 *   valid vertex shader with its full length, and the same bytecode with a
 *   length 16 bytes shorter than its header states. The first must succeed
 *   and the second fail. The buffer holds the whole shader either way, so the
 *   short length reads nothing the program did not initialise.
 *   CreatePixelShader returns E_INVALIDARG for one that reads
 *   SV_InnerCoverage, which needs the conservative rasterization that DXMT
 *   does not report, also if the container does not say so in its feature
 *   flags, and behind declarations for class linkage with a long length.
 * - swap-state: SwapDeviceContextState with the context state that is
 *   already installed, after the program released its own reference to it,
 *   keeps the state alive. The installed state is then the only holder.
 * - deferred: a deferred context the program releases after the device
 *   keeps the device alive and is destroyed before it.
 * - depth-bias: draws on a D24_UNORM_S8_UINT target, which DXMT stores in a
 *   float format, get the constant depth bias Direct3D gives a 24-bit
 *   buffer, DepthBias / (2^24 - 1), at a depth of 0.25, where Metal's own
 *   bias for a float buffer is half of it. Each check clears depth to 1 and
 *   the color to 0, draws a quad and reads back one pixel's depth and
 *   color: with a pixel shader at a DepthBias of +1000 and -1000, both in
 *   one render pass (the second draw switches DXMT's pipeline and bias, and
 *   under LESS its depth is the one left), with DepthBias 1000 and
 *   SlopeScaledDepthBias -2 on a sloped quad, the sloped quad without a
 *   pixel shader, and through a geometry shader (DXMT's mesh pipeline). The
 *   depth must be within 1 unit of 24 bits of the expected one, 3 with a
 *   slope term, the color the pixel shader's red, and without a pixel
 *   shader the cleared 0.
 * - geometry-index, tessellation-index: DXMT's geometry and tessellation
 *   pipelines (its mesh pipelines) load the indices themselves, with the
 *   index format they were built for, and read their draw arguments in the
 *   layout of an indexed or a non-indexed draw. Four units at different
 *   places, each a point the geometry shader makes a quad of, or a patch of
 *   four control points the hull and domain shaders make a quad of, are
 *   drawn two at a time in one render pass with nothing between the draws
 *   but IASetIndexBuffer: non-indexed then indexed, 16-bit then 32-bit
 *   indices, and the reverse of each. Each pass then reads back the centre
 *   of every unit, and exactly the two units drawn must be the pixel
 *   shader's red. The index values are chosen so that a draw on the
 *   pipeline of the draw before it lands on another unit.
 * - release-after-draw: a device released right after a draw is destroyed
 *   without a crash or a hang. With a 64x64 render target, an input layout,
 *   a vertex shader, a vertex buffer and a stream output buffer bound, and
 *   one of two geometry shaders created with stream output and no
 *   rasterized stream, the case unbinds the geometry shader, draws five
 *   points, flushes, clears the state and releases every object, the
 *   context and then the device. DXMT compiles the draw's shader variant
 *   and pipeline on worker threads and encodes the flushed draw on a thread
 *   of its command queue, which waits for that pipeline, so the device's
 *   release comes while both are still at work. The device must then be
 *   destroyed, and the process must get past its release.
 * - pass-through: DXMT takes a geometry shader that passes its triangles
 *   through as a pass-through, and no shader that differs from one. A quad
 *   patch the hull and domain shaders tessellate is drawn without a geometry
 *   shader and through one that passes the triangles through, which DXMT
 *   draws behind tessellation only as a pass-through: the pixel at the
 *   centre must be the pixel shader's red both times. The same patch then
 *   goes through layer_pass_gs of smoke/streamout.c, with a domain shader
 *   that writes a LAYER of 1, into a target of two slices: slice 1 must be
 *   red at the centre and slice 0 left as cleared. Then a triangle strip
 *   over the left half of the target goes through pass_gs_shdr and each
 *   geometry shader after it, with the default rasterizer state, which culls
 *   triangles turned away: one that passes its triangles through draws the
 *   vertex shader's red at the pixel read back, and each of the others
 *   draws what it computes: nothing there; for the one that moves the
 *   position to COLOR, the position's color; and for the one whose output
 *   drops the vertex shader's SV_ClipDistance of -1, the red D3D draws
 *   without the clip distance. A shader taken as a pass-through by mistake
 *   would draw the strip in red, or, for the last one, clip it away.
 * - swap-chain-detach: a swap chain released during DLL detach at process
 *   exit is destroyed and the process ends. The case creates a swap chain,
 *   presents once, waits until it can map a staging texture copied into
 *   after the present, and hands the swap chain to smoke/dxmthold.c's DLL,
 *   which holds the last reference and releases it in its
 *   DLL_PROCESS_DETACH, and prints the case's result from there.
 * - factory7: a factory from CreateDXGIFactory1 answers IDXGIFactory7,
 *   which Paint.NET asks for and exits without. The case then calls
 *   RegisterAdaptersChangedEvent and UnregisterAdaptersChangedEvent, the
 *   methods IDXGIFactory7 adds, and prints their results without checking
 *   them: DXMT, DXVK and Wine return E_NOTIMPL, and a later implementation
 *   may return S_OK. A factory that answers the IID without the two methods
 *   in its vtable can crash on the calls, which fails the run.
 * - cube-layers: a cube texture keeps all its layers when their count is no
 *   multiple of 6. Direct3D takes any count from 6 on, and views show whole
 *   cubes from any layer or all layers as an array. Textures of 8, 9, 11, 13
 *   and 14 layers with 1 and 2 mips get another value in each subresource. A
 *   staging copy must read all of them back, and a compute shader must find
 *   them in a cube array view from layer 0 and in one that ends at the last
 *   layer. The case stops at the first texture that fails: a write past the
 *   layers of a Metal texture leaves wrong values with 8, but restarts the
 *   GPU with 13. After them, a cube texture whose faces are not square must
 *   get E_INVALIDARG, since Metal aborts on a cube view of such an array.
 * - query-end: an occlusion query completes also when the command buffer it
 *   ends in has no draw. One query begins and ends around a draw, the others
 *   have a Flush, a clear or a deferred context in between, each as a count
 *   and as a predicate. FinishCommandList ends the queries that are still
 *   open, also 20 at once. GetData must return the draws' pixels within two
 *   seconds. The case stops at the first query that does not.
 * - typed-buffers: CheckFormatSupport reports BUFFER for the formats Metal
 *   has a texture buffer for, and for R32G32B32, which the shader converter
 *   reads as three R32 texels. A typed shader resource view of a buffer is
 *   created in exactly these, and an unordered access view in those that
 *   report it too, but not in B8G8R8A8_UNORM, whose texture buffers Metal
 *   only reads and whose bit is for textures. A compute shader loads four
 *   elements and one past the view through each view, which starts at
 *   element 1, once whole and once blue alone, and asks for the element
 *   count. The values are checked in the R32G32B32 formats,
 *   R32G32B32A32_FLOAT, B8G8R8A8_UNORM and, where it is reported,
 *   B8G8R8X8_UNORM, which reads an alpha of 1. In the other formats the
 *   run under Metal's validation is the check.
 * - depth-copy: DXMT keeps D24_UNORM_S8_UINT and D32_FLOAT_S8X24_UINT in a
 *   Metal format with another layout and converts them in copies from and to
 *   staging textures. A staging texture with another depth and stencil in
 *   each texel goes to a depth stencil texture and from there to a second
 *   staging texture, with 61 by 35 texels, two mips and two layers. The
 *   stencil must come back as it was, the depth too, D24 within 1 unit.
 * - shared-flush: what a device wrote to a shared texture without a keyed
 *   mutex before its Flush is what another device reads after it, as
 *   ID3D11Device::OpenSharedResource says. A second device opens a texture
 *   of the first. Each of them in turn writes it by a copy, a draw, a
 *   dispatch, a command list and a copy it submits before the Flush, each
 *   behind a dispatch that runs for many milliseconds, and the other one
 *   then reads every texel: a reader that does not come after the write
 *   finds the texels of the write before. Without such a write a Flush must
 *   return while its work runs, and also with one once the context has
 *   waited for a fence (ID3D11DeviceContext4::Wait): a later fence may be
 *   signaled only after the Flush, which would then never return.
 * - flush-wait: how the Flush of shared-flush waits. It waits for a write
 *   again once the fence of an earlier Wait is signaled, it returns while
 *   work submitted after the write still runs, and another thread can call
 *   the context during the wait.
 * - initial-data: every subresource gets its initial data, however many are
 *   created before the next Flush. Forty array textures with 320
 *   subresources each hold another value in every one, and staging copies
 *   must read all of them back. DXMT collects the uploads in a heap that
 *   some 9300 to 9700 fill.
 * - view-hazard: a texture that becomes a render target or an unordered
 *   access view leaves the shader resource slots it is bound to, also when
 *   its view replaced one of a texture that can only be read.
 * - list-discard: a dynamic buffer mapped with DISCARD after each run of one
 *   command list, which maps it too, keeps what each copy was to read.
 * - textures: descriptions Direct3D refuses, and two it takes, get the right
 *   answer. Metal has no texture for the first and aborts the process when
 *   DXMT passes one on. A multisampled texture with MipLevels 0 has one mip,
 *   and a dynamic R8G8_B8G8_UNORM one works, though Metal has no linear
 *   texture of that format. Nor has it one of 96 bit texels: the R32G32B32
 *   formats report support for buffers and vertices alone, and textures of
 *   them, which Direct3D leaves optional, are refused, but for staging ones
 *   and the typeless format, which gets no views.
 * - scissors: 4200 draws of one render pass, each after 16 new scissor
 *   rectangles, all reach the target. Metal's driver keeps 65535 rectangles
 *   for a render pass and aborts the process past them.
 * - fence-events: SetEventOnCompletion sets the event in the call for a value
 *   the fence has, and otherwise later the event it was given, although the
 *   program closed its handle and another event took the handle's value.
 * - depth-toggle: a draw without a pixel shader writes its depth after one
 *   with the depth test off, and none the other way around.
 * - atomic-bounds: an atomic past the end of a raw, structured or typed view
 *   changes nothing in the buffer behind it, and one at the view's end works.
 * - uav-usage: a dispatch counts in a buffer of which it uses the counter
 *   alone, and gets the size of one of which it uses nothing else.
 * - data-pitch: the initial data of 1D and 2D textures in default, dynamic
 *   and staging usage is read at a pitch of 0, which repeats the first row,
 *   of a row, of more and of 1 MiB. Nothing past its last texel is read: a
 *   page without access is there.
 * - staging-copies: UpdateSubresource and CopySubresourceRegion work between
 *   BC1 and R16G16B16A16_UINT textures in default and staging usage, in all
 *   16 pairs. A block is copied as a texel, to a place below the first row.
 * - srgb-copies: textures are copied to and from the sRGB twin of their
 *   format, whole and in part, also cube and 3D ones with mips, and keep
 *   their bytes. Without validation they did before too: Metal's API
 *   validation ends the process if both ends of a copy do not have the same
 *   pixel format.
 * - display-modes: the output has the same modes for R16G16B16A16_FLOAT as
 *   for R10G10B10A2_UNORM, in its list and as the closest one to each.
 * - failed-resize: a swap chain wider than a texture is not created. A
 *   ResizeBuffers to a size or format a swap chain cannot have fails and
 *   leaves the description and the buffer, which can still be presented.
 *   An allowed one after it works. All for a blt and a flip effect.
 * - held-buffer: ResizeBuffers gets DXGI_ERROR_INVALID_CALL and changes
 *   nothing while the program holds a back buffer, or a view of one, and
 *   works once they are released, also with a view still bound and right
 *   behind clears and presents that DXMT's queue has yet to run.
 * - frame-latency: only a swap chain with the waitable object flag has a
 *   maximum frame latency, of 1 to 16, and only one with a flip effect can
 *   have the flag. Everything else gets DXGI_ERROR_INVALID_CALL.
 * - vertical-blank: ten calls of WaitForVBlank behind a first one take at
 *   least nine refreshes of the current mode. There is no upper limit, since
 *   a loaded machine can miss refreshes. Without a display that has a
 *   refresh rate the case says that it is skipped.
 * - unset-outputs: an output a pixel shader writes in one branch only is 0
 *   in a pixel that does not take it. Direct3D leaves the value open; DXMT
 *   starts it at 0, as WARP does, and not at the value of another pixel.
 * - quad-derivatives: ddx_fine and ddy_fine of an input are right in the
 *   pixels of a quad others of which have returned before, for every set of
 *   those.
 * - quad-samples: in such pixels Sample, SampleBias, SampleCmp and the two LOD
 *   queries of an input have the LOD of the whole quad. The samples also from
 *   cube, array, 1D and 3D textures.
 * - mip-rounding: a nearest mip filter reads the upper of two mips at a LOD
 *   halfway between them, also where the bias or a clamp of the sampler puts
 *   it there, and the nearest one at other LODs.
 * - sampler-bias: SampleGrad reads and CalculateLevelOfDetail returns a LOD
 *   with the bias and the clamps of the sampler, as Sample does, and
 *   CalculateLevelOfDetailUnclamped one with the bias. A MinLOD above MaxLOD
 *   wins.
 * - packed-inputs: EvaluateAttributeSnapped, EvaluateAttributeCentroid and
 *   EvaluateAttributeAtSample of each of two inputs in one register.
 * - masked-centroid: a centroid is at the sample that the sample mask has, in
 *   a pixel covered in part or whole, as an input, evaluated and as
 *   SV_Position.
 * - unbound-uavs: a draw or dispatch without a view at the slot its shader
 *   writes to changes neither the buffer of the draw before it nor another
 *   one.
 * - sample-counts: a pixel shader writes a UAV once in each pixel with a
 *   covered sample in the sample mask, and in no other one. Without a target,
 *   or with a forced sample count, it does so whatever the mask, and without
 *   one an occlusion query counts the forced samples, also over passes of
 *   different counts and those of a command list that runs inside it. WARP
 *   uses the mask without a target if no count is forced, against D3D11.3
 *   3.5.6.4.
 * - resource-clamp: SetResourceMinLOD, which counts from the first mip of
 *   the texture, applies to Sample, SampleLevel, Gather and Load through
 *   views of all mips, of the later ones and of the first ones.
 * - early-stores: a pixel shader with [earlydepthstencil] stores to an
 *   R32_UINT texture and typed buffer in each pixel at 1, 2, 4 and 8
 *   samples, and with a depth buffer only where its test passes.
 * - uint-clears: ClearUnorderedAccessViewUint gives each channel of 2D,
 *   array and 3D textures and of typed buffers the lower bits of its value,
 *   in the UNORM, SNORM, FLOAT, UINT and SINT formats. The bytes of a copy
 *   are compared. A clear of one mip of one array slice leaves the others.
 *   Unordered access costs no texture its lossless compression, whose
 *   metadata the texture's size shows. Raw and structured buffers store
 *   the first value in each word.
 * - clear-view: ClearView of an unordered access view clears all of it
 *   without rectangles, else only what is in one of them. The formats and
 *   views are 2D and array textures, one mip of one slice, and typed, raw and
 *   structured buffers, whose views start behind the first element. An
 *   integer format takes the color's integers within its range. A 3D texture,
 *   which ClearView does not support, stays as it was.
 * - clamp-above-max: a SetResourceMinLOD clamp above the sampler's MaxLOD is
 *   the mip that all six sample functions read and CalculateLevelOfDetail
 *   returns, with linear and point mip filters, from 2D and cube textures and
 *   in a compute shader. A point filter rounds a clamp of 2.5 to mip 3, above
 *   the sampler's range and within it. The same holds for a clamp that the
 *   shader passes to Sample, SampleBias, SampleGrad and SampleCmp, which reads
 *   the last mip if the clamp is after it.
 * - compared-color: Sample, SampleBias, SampleGrad, SampleLevel, Load and
 *   Gather give 0, 0 and 1 beside red from R32_FLOAT, R16_UNORM, D32_FLOAT
 *   and D16_UNORM textures, those that the shader also compares and those
 *   that it does not, in a pixel and a compute shader. So does a Load outside
 *   of one, whose red is 0. The compute shader also reads D32_FLOAT and
 *   D16_UNORM textures with array slices, and with 4 samples.
 * - compared-nothing: the same reads give 0 in all components without a view
 *   and from one whose mips SetResourceMinLOD all takes off.
 * - uav-order: two draws of one render pass store to an element of a typed
 *   buffer from pixels in different tiles, and it keeps the second store.
 * - pass-sharing: two draws that put nodes into lists per pixel share a
 *   render pass, and each list has the second draw's node first.
 * - discard-lock: a pixel shader that discards and then takes a lock in a
 *   loop writes nothing behind the discard at 1 and 4 samples, nor for the
 *   samples that the sample mask excludes. At both sample counts each pixel
 *   that is drawn gets such a lock.
 * - resolve-samples: a render pass that loads targets of 8 samples, draws to
 *   them and is followed by their resolves leaves the right samples: the
 *   first target, resolved again, has the same texels in each round. Metal
 *   can store a wrong block of samples if such a pass resolves them itself,
 *   in 1 to 2 of 1000 rounds, so the case runs up to 8000 in 2.5 seconds.
 * - resolve-read: a draw to a target of 4 or 8 samples reads a texture that
 *   the target is resolved into next, and gets the texels from before the
 *   resolve, also with another pass of the same target between the two.
 * - resolve-clear: a texture cleared between a draw and the resolve into it
 *   has the resolved texels. The clear waits for a slow dispatch, so that it
 *   comes late in each round if the resolve does not wait for it.
 * - readonly-clear: a clear of depth and stencil, then a pass that has one of
 *   the two read-only and samples it. The draw gets the cleared values.
 * - sampled-store: a draw samples a texture, and the next one to the same
 *   target writes it through an unordered access view. The first one gets the
 *   texels from before the writes, in one pass and with a copy between.
 * - sample-position: a pixel shader has SV_Position with the sample modifier.
 *   Each of its runs gets the place, the depth and the w of its sample.
 * - resolve-format: a typeless target drawn to through a view of one format is
 *   resolved in another one, which says how to average the samples.
 *
 * The lifetime cases watch destruction through a tracker object attached
 * with SetPrivateDataInterface: the object holds the tracker's only
 * reference, so the tracker's last release is the object's destruction.
 *
 * Each case prints its results and one line saying whether its check
 * passed. The program exits 0 when it passed, 1 when it failed, 2 when
 * D3D11CreateDevice finds no adapter, 3 when it or another call the case
 * needs fails otherwise, and 4 without a known case name. */

#define COBJMACROS
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <initguid.h>
#include <math.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include "dxbc.h"
#include "sharedflush.h"

#if defined(__aarch64__) && !defined(__arm64ec__)
#define ARCH "aarch64"
#elif defined(__x86_64__)
#define ARCH "x86_64"
#elif defined(__i386__)
#define ARCH "i686"
#else
#error "unknown architecture"
#endif

#define PREFIX "wine-build smoke test: " ARCH " "

/* The vertex shader of Wine's d3d11 test_stream_output_vs: POSITION,
   COLOR0 and COLOR1 passed through. Its header states 0x194 bytes. */
static const DWORD vs_code[] = {
    0x43425844, 0xa67e993e, 0x1632c139, 0x02a7725f, 0xfb0221cd, 0x00000001, 0x00000194, 0x00000003,
    0x0000002c, 0x00000094, 0x000000fc, 0x4e475349, 0x00000060, 0x00000003, 0x00000008, 0x00000050,
    0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x00000f0f, 0x00000059, 0x00000000, 0x00000000,
    0x00000003, 0x00000001, 0x00000f0f, 0x00000059, 0x00000001, 0x00000000, 0x00000003, 0x00000002,
    0x00000f0f, 0x49534f50, 0x4e4f4954, 0x4c4f4300, 0xab00524f, 0x4e47534f, 0x00000060, 0x00000003,
    0x00000008, 0x00000050, 0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x0000000f, 0x00000059,
    0x00000000, 0x00000000, 0x00000003, 0x00000001, 0x0000000f, 0x00000059, 0x00000001, 0x00000000,
    0x00000003, 0x00000002, 0x0000000f, 0x49534f50, 0x4e4f4954, 0x4c4f4300, 0xab00524f, 0x52444853,
    0x00000090, 0x00010040, 0x00000024, 0x0300005f, 0x001010f2, 0x00000000, 0x0300005f, 0x001010f2,
    0x00000001, 0x0300005f, 0x001010f2, 0x00000002, 0x03000065, 0x001020f2, 0x00000000, 0x03000065,
    0x001020f2, 0x00000001, 0x03000065, 0x001020f2, 0x00000002, 0x05000036, 0x001020f2, 0x00000000,
    0x00101e46, 0x00000000, 0x05000036, 0x001020f2, 0x00000001, 0x00101e46, 0x00000001, 0x05000036,
    0x001020f2, 0x00000002, 0x00101e46, 0x00000002, 0x0100003e,
};

static const D3D11_INPUT_ELEMENT_DESC layout_desc[] = {
    {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
    {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
    {"COLOR", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
};

static const D3D11_SO_DECLARATION_ENTRY so_decl[] = {
    {0, "POSITION", 0, 0, 4, 0},
};

/* The default vertex shader of Wine's d3d11 draw_quad: POSITION as
   SV_POSITION. */
static const DWORD quad_vs_code[] = {
    0x43425844, 0x4fb19b86, 0x955fa240, 0x1a630688, 0x24eb9db4, 0x00000001, 0x000001e0, 0x00000006,
    0x00000038, 0x00000084, 0x000000d0, 0x00000134, 0x00000178, 0x000001ac, 0x53414e58, 0x00000044,
    0x00000044, 0xfffe0200, 0x00000020, 0x00000024, 0x00240000, 0x00240000, 0x00240000, 0x00240000,
    0x00240000, 0xfffe0200, 0x0200001f, 0x80000005, 0x900f0000, 0x02000001, 0xc00f0000, 0x80e40000,
    0x0000ffff, 0x50414e58, 0x00000044, 0x00000044, 0xfffe0200, 0x00000020, 0x00000024, 0x00240000,
    0x00240000, 0x00240000, 0x00240000, 0x00240000, 0xfffe0200, 0x0200001f, 0x80000005, 0x900f0000,
    0x02000001, 0xc00f0000, 0x80e40000, 0x0000ffff, 0x396e6f41, 0x0000005c, 0x0000005c, 0xfffe0200,
    0x00000034, 0x00000028, 0x00240000, 0x00240000, 0x00240000, 0x00240000, 0x00240001, 0x00000000,
    0xfffe0200, 0x0200001f, 0x80000005, 0x900f0000, 0x04000004, 0xc0030000, 0x90ff0000, 0xa0e40000,
    0x90e40000, 0x02000001, 0xc00c0000, 0x90e40000, 0x0000ffff, 0x52444853, 0x0000003c, 0x00010040,
    0x0000000f, 0x0300005f, 0x001010f2, 0x00000000, 0x04000067, 0x001020f2, 0x00000000, 0x00000001,
    0x05000036, 0x001020f2, 0x00000000, 0x00101e46, 0x00000000, 0x0100003e, 0x4e475349, 0x0000002c,
    0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x00000f0f,
    0x49534f50, 0x4e4f4954, 0xababab00, 0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020,
    0x00000000, 0x00000001, 0x00000003, 0x00000000, 0x0000000f, 0x505f5653, 0x5449534f, 0x004e4f49,
};

/* A pixel shader of Wine's d3d11 tests: float4(1.0f, 0.0f, 0.0f, 0.5f). */
static const DWORD red_ps_code[] = {
    0x43425844, 0xb70eda74, 0xc9a7f982, 0xebc31bbf, 0x952a1360, 0x00000001, 0x00000168, 0x00000005,
    0x00000034, 0x0000008c, 0x000000e4, 0x00000124, 0x00000134, 0x53414e58, 0x00000050, 0x00000050,
    0xffff0200, 0x0000002c, 0x00000024, 0x00240000, 0x00240000, 0x00240000, 0x00240000, 0x00240000,
    0xffff0200, 0x05000051, 0xa00f0000, 0x3f800000, 0x00000000, 0x00000000, 0x3f000000, 0x02000001,
    0x800f0800, 0xa0e40000, 0x0000ffff, 0x396e6f41, 0x00000050, 0x00000050, 0xffff0200, 0x0000002c,
    0x00000024, 0x00240000, 0x00240000, 0x00240000, 0x00240000, 0x00240000, 0xffff0200, 0x05000051,
    0xa00f0000, 0x3f800000, 0x00000000, 0x00000000, 0x3f000000, 0x02000001, 0x800f0800, 0xa0e40000,
    0x0000ffff, 0x52444853, 0x00000038, 0x00000040, 0x0000000e, 0x03000065, 0x001020f2, 0x00000000,
    0x08000036, 0x001020f2, 0x00000000, 0x00004002, 0x3f800000, 0x00000000, 0x00000000, 0x3f000000,
    0x0100003e, 0x4e475349, 0x00000008, 0x00000000, 0x00000008, 0x4e47534f, 0x0000002c, 0x00000001,
    0x00000008, 0x00000020, 0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x0000000f, 0x545f5653,
    0x45475241, 0xabab0054,
};

/* The simple_gs of Wine's d3d11 test_clear_state: a point at POSITION
   becomes a quad 0.2 * w wide in a triangle strip. It is not a pass-through
   shader, so DXMT draws it with its mesh pipeline. */
static const DWORD point_quad_gs_code[] = {
    0x43425844, 0x000ee786, 0xc624c269, 0x885a5cbe, 0x444b3b1f, 0x00000001, 0x0000023c, 0x00000003,
    0x0000002c, 0x00000060, 0x00000094, 0x4e475349, 0x0000002c, 0x00000001, 0x00000008, 0x00000020,
    0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x00000f0f, 0x49534f50, 0x4e4f4954, 0xababab00,
    0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000001, 0x00000003,
    0x00000000, 0x0000000f, 0x505f5653, 0x5449534f, 0x004e4f49, 0x52444853, 0x000001a0, 0x00020040,
    0x00000068, 0x0400005f, 0x002010f2, 0x00000001, 0x00000000, 0x02000068, 0x00000001, 0x0100085d,
    0x0100285c, 0x04000067, 0x001020f2, 0x00000000, 0x00000001, 0x0200005e, 0x00000004, 0x0f000032,
    0x00100032, 0x00000000, 0x80201ff6, 0x00000041, 0x00000000, 0x00000000, 0x00004002, 0x3dcccccd,
    0x3dcccccd, 0x00000000, 0x00000000, 0x00201046, 0x00000000, 0x00000000, 0x05000036, 0x00102032,
    0x00000000, 0x00100046, 0x00000000, 0x06000036, 0x001020c2, 0x00000000, 0x00201ea6, 0x00000000,
    0x00000000, 0x01000013, 0x05000036, 0x00102012, 0x00000000, 0x0010000a, 0x00000000, 0x0e000032,
    0x00100052, 0x00000000, 0x00201ff6, 0x00000000, 0x00000000, 0x00004002, 0x3dcccccd, 0x00000000,
    0x3dcccccd, 0x00000000, 0x00201106, 0x00000000, 0x00000000, 0x05000036, 0x00102022, 0x00000000,
    0x0010002a, 0x00000000, 0x06000036, 0x001020c2, 0x00000000, 0x00201ea6, 0x00000000, 0x00000000,
    0x01000013, 0x05000036, 0x00102012, 0x00000000, 0x0010000a, 0x00000000, 0x05000036, 0x00102022,
    0x00000000, 0x0010001a, 0x00000000, 0x06000036, 0x001020c2, 0x00000000, 0x00201ea6, 0x00000000,
    0x00000000, 0x01000013, 0x05000036, 0x00102032, 0x00000000, 0x00100086, 0x00000000, 0x06000036,
    0x001020c2, 0x00000000, 0x00201ea6, 0x00000000, 0x00000000, 0x01000013, 0x0100003e,
};

static const D3D11_INPUT_ELEMENT_DESC quad_layout_desc[] = {
    {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
};

/* The hull and domain shaders of Wine's d3d11 test_quad_tessellation: a
   quad domain over a patch of four SV_POSITION control points, the
   tessellation factors from constant buffer 0 (float4 edges, float2
   inside), clockwise triangles; the domain shader interpolates control
   points 0 and 1, and 2 and 3, along u, and the two results along v. */
static const DWORD quad_hs_code[] = {
    0x43425844, 0x1ab30cc8, 0x94174771, 0x61f4cdd0, 0xa287f62c, 0x00000001, 0x000002b8, 0x00000004,
    0x00000030, 0x00000064, 0x00000098, 0x0000015c, 0x4e475349, 0x0000002c, 0x00000001, 0x00000008,
    0x00000020, 0x00000000, 0x00000001, 0x00000003, 0x00000000, 0x00000f0f, 0x505f5653, 0x5449534f,
    0x004e4f49, 0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000000,
    0x00000003, 0x00000000, 0x0000000f, 0x505f5653, 0x5449534f, 0x004e4f49, 0x47534350, 0x000000bc,
    0x00000006, 0x00000008, 0x00000098, 0x00000000, 0x0000000b, 0x00000003, 0x00000000, 0x00000e01,
    0x00000098, 0x00000001, 0x0000000b, 0x00000003, 0x00000001, 0x00000e01, 0x00000098, 0x00000002,
    0x0000000b, 0x00000003, 0x00000002, 0x00000e01, 0x00000098, 0x00000003, 0x0000000b, 0x00000003,
    0x00000003, 0x00000e01, 0x000000a6, 0x00000000, 0x0000000c, 0x00000003, 0x00000004, 0x00000e01,
    0x000000a6, 0x00000001, 0x0000000c, 0x00000003, 0x00000005, 0x00000e01, 0x545f5653, 0x46737365,
    0x6f746361, 0x56530072, 0x736e495f, 0x54656469, 0x46737365, 0x6f746361, 0xabab0072, 0x58454853,
    0x00000154, 0x00030050, 0x00000055, 0x01000071, 0x01002093, 0x01002094, 0x01001895, 0x01000896,
    0x01001897, 0x0100086a, 0x04000059, 0x00208e46, 0x00000000, 0x00000002, 0x01000073, 0x04000067,
    0x00102012, 0x00000000, 0x0000000b, 0x06000036, 0x00102012, 0x00000000, 0x0020800a, 0x00000000,
    0x00000000, 0x0100003e, 0x01000073, 0x04000067, 0x00102012, 0x00000001, 0x0000000c, 0x06000036,
    0x00102012, 0x00000001, 0x0020801a, 0x00000000, 0x00000000, 0x0100003e, 0x01000073, 0x04000067,
    0x00102012, 0x00000002, 0x0000000d, 0x06000036, 0x00102012, 0x00000002, 0x0020802a, 0x00000000,
    0x00000000, 0x0100003e, 0x01000073, 0x04000067, 0x00102012, 0x00000003, 0x0000000e, 0x06000036,
    0x00102012, 0x00000003, 0x0020803a, 0x00000000, 0x00000000, 0x0100003e, 0x01000073, 0x04000067,
    0x00102012, 0x00000004, 0x0000000f, 0x06000036, 0x00102012, 0x00000004, 0x0020800a, 0x00000000,
    0x00000001, 0x0100003e, 0x01000073, 0x04000067, 0x00102012, 0x00000005, 0x00000010, 0x06000036,
    0x00102012, 0x00000005, 0x0020801a, 0x00000000, 0x00000001, 0x0100003e,
};

static const DWORD quad_ds_code[] = {
    0x43425844, 0xeb6b7631, 0x07f5469e, 0xed0cbf4a, 0x7158b3a6, 0x00000001, 0x00000284, 0x00000004,
    0x00000030, 0x00000064, 0x00000128, 0x0000015c, 0x4e475349, 0x0000002c, 0x00000001, 0x00000008,
    0x00000020, 0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x00000f0f, 0x505f5653, 0x5449534f,
    0x004e4f49, 0x47534350, 0x000000bc, 0x00000006, 0x00000008, 0x00000098, 0x00000000, 0x0000000b,
    0x00000003, 0x00000000, 0x00000001, 0x00000098, 0x00000001, 0x0000000b, 0x00000003, 0x00000001,
    0x00000001, 0x00000098, 0x00000002, 0x0000000b, 0x00000003, 0x00000002, 0x00000001, 0x00000098,
    0x00000003, 0x0000000b, 0x00000003, 0x00000003, 0x00000001, 0x000000a6, 0x00000000, 0x0000000c,
    0x00000003, 0x00000004, 0x00000001, 0x000000a6, 0x00000001, 0x0000000c, 0x00000003, 0x00000005,
    0x00000001, 0x545f5653, 0x46737365, 0x6f746361, 0x56530072, 0x736e495f, 0x54656469, 0x46737365,
    0x6f746361, 0xabab0072, 0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000,
    0x00000001, 0x00000003, 0x00000000, 0x0000000f, 0x505f5653, 0x5449534f, 0x004e4f49, 0x58454853,
    0x00000120, 0x00040050, 0x00000048, 0x01002093, 0x01001895, 0x0100086a, 0x0200005f, 0x0001c032,
    0x0400005f, 0x002190f2, 0x00000004, 0x00000000, 0x04000067, 0x001020f2, 0x00000000, 0x00000001,
    0x02000068, 0x00000002, 0x0a000000, 0x001000f2, 0x00000000, 0x80219e46, 0x00000041, 0x00000002,
    0x00000000, 0x00219e46, 0x00000003, 0x00000000, 0x09000032, 0x001000f2, 0x00000000, 0x0001c006,
    0x00100e46, 0x00000000, 0x00219e46, 0x00000002, 0x00000000, 0x0a000000, 0x001000f2, 0x00000001,
    0x80219e46, 0x00000041, 0x00000000, 0x00000000, 0x00219e46, 0x00000001, 0x00000000, 0x09000032,
    0x001000f2, 0x00000001, 0x0001c006, 0x00100e46, 0x00000001, 0x00219e46, 0x00000000, 0x00000000,
    0x08000000, 0x001000f2, 0x00000000, 0x00100e46, 0x00000000, 0x80100e46, 0x00000041, 0x00000001,
    0x08000032, 0x001020f2, 0x00000000, 0x0001c556, 0x00100e46, 0x00000000, 0x00100e46, 0x00000001,
    0x0100003e,
};

/* The chunks of the shaders of the pass-through case, assembled here as
   shader model 4.0, and 5.0 for the domain shader; build_shader makes the
   bytecode. Their shader chunks start with placeholders for their size and
   length, which build_shader fills in. */

/* SV_POSITION in register 0 and COLOR in register 1 */
#define COLOR_SIGNATURE(tag, position_mask, color_mask)                                                       \
    tag, 0x0000004c, 0x00000002, 0x00000008,                                                                  \
    0x00000038, 0x00000000, 0x00000001, 0x00000003, 0x00000000, position_mask,                               \
    0x00000044, 0x00000000, 0x00000000, 0x00000003, 0x00000001, color_mask,                                  \
    0x505f5653, 0x5449534f, 0x004e4f49, 0x4f4c4f43, 0xabab0052 /* "SV_POSITION", "COLOR" */
static const DWORD color_out_osgn[] = {COLOR_SIGNATURE(0x4e47534f, 0x0000000f, 0x0000000f)};
static const DWORD color_in_isgn[] = {COLOR_SIGNATURE(0x4e475349, 0x00000f0f, 0x00000f0f)};
static const DWORD color_ps_isgn[] = {COLOR_SIGNATURE(0x4e475349, 0x0000000f, 0x00000f0f)};

/* SV_POSITION in register 0, the signature of the domain shader's output */
static const DWORD position_in_isgn[] = {
    0x4e475349, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000001, 0x00000003,
    0x00000000, 0x00000f0f, 0x505f5653, 0x5449534f, 0x004e4f49,
};
static const DWORD position_out_osgn[] = {
    0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000001, 0x00000003,
    0x00000000, 0x0000000f, 0x505f5653, 0x5449534f, 0x004e4f49,
};

/* POSITION in register 0, the input signature of quad_vs_code */
static const DWORD position_vs_isgn[] = {
    0x4e475349, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000000, 0x00000003,
    0x00000000, 0x00000f0f, 0x49534f50, 0x4e4f4954, 0xababab00,
};

/* SV_TARGET in register 0, the output signature of red_ps_code */
static const DWORD target_ps_osgn[] = {
    0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000000, 0x00000003,
    0x00000000, 0x0000000f, 0x545f5653, 0x45475241, 0xabab0054,
};

/* SV_POSITION in register 0, COLOR in register 1 and SV_ClipDistance .x in
   register 2 */
#define CLIP_SIGNATURE(tag, position_mask, color_mask, clip_mask)                                             \
    tag, 0x00000074, 0x00000003, 0x00000008,                                                                  \
    0x00000050, 0x00000000, 0x00000001, 0x00000003, 0x00000000, position_mask,                               \
    0x0000005c, 0x00000000, 0x00000000, 0x00000003, 0x00000001, color_mask,                                  \
    0x00000064, 0x00000000, 0x00000002, 0x00000003, 0x00000002, clip_mask,                                   \
    0x505f5653, 0x5449534f, 0x004e4f49, 0x4f4c4f43, 0xabab0052,                                              \
    0x435f5653, 0x4470696c, 0x61747369, 0x0065636e /* "SV_POSITION", "COLOR", "SV_ClipDistance" */
static const DWORD clip_out_osgn[] = {CLIP_SIGNATURE(0x4e47534f, 0x0000000f, 0x0000000f, 0x00000e01)};
static const DWORD clip_in_isgn[] = {CLIP_SIGNATURE(0x4e475349, 0x00000f0f, 0x00000f0f, 0x00000101)};

/* SV_POSITION in register 0 and a uint LAYER .x in register 1, as in
   smoke/streamout.c: the output signature of layer_ds_shex and the input
   signature of layer_pass_gs_shdr */
#define LAYER_SIGNATURE(tag, position_mask, layer_mask)                                                       \
    tag, 0x0000004c, 0x00000002, 0x00000008,                                                                  \
    0x00000038, 0x00000000, 0x00000001, 0x00000003, 0x00000000, position_mask,                               \
    0x00000044, 0x00000000, 0x00000000, 0x00000001, 0x00000001, layer_mask,                                  \
    0x505f5653, 0x5449534f, 0x004e4f49, 0x4559414c, 0xabab0052 /* "SV_POSITION", "LAYER" */
static const DWORD layer_out_osgn[] = {LAYER_SIGNATURE(0x4e47534f, 0x0000000f, 0x00000e01)};
static const DWORD layer_gs_isgn[] = {LAYER_SIGNATURE(0x4e475349, 0x00000f0f, 0x00000101)};

/* SV_POSITION in register 0 and SV_RenderTargetArrayIndex .x in register 1 */
static const DWORD layer_gs_osgn[] = {
    0x4e47534f, 0x00000060, 0x00000002, 0x00000008,
    0x00000038, 0x00000000, 0x00000001, 0x00000003, 0x00000000, 0x0000000f,
    0x00000044, 0x00000000, 0x00000004, 0x00000001, 0x00000001, 0x00000e01,
    0x505f5653, 0x5449534f, 0x004e4f49,                         /* "SV_POSITION" */
    0x525f5653, 0x65646e65, 0x72615472, 0x41746567, 0x79617272, 0x65646e49, 0xabab0078, /* "SV_RenderTargetArrayIndex" */
};

/* layer_pass_gs of smoke/streamout.c, the same chunks, which build_shader
   makes the same bytecode of: the triangle passed through, LAYER as
   SV_RenderTargetArrayIndex */
#define LAYER_PASS_VERTEX(v)                                                                                 \
    0x06000036, 0x001020f2, 0x00000000, 0x00201e46, v, 0x00000000, /* mov o0, v[v][0] */                   \
    0x06000036, 0x00102012, 0x00000001, 0x0020100a, v, 0x00000001, /* mov o1.x, v[v][1].x */               \
    0x01000013                                                     /* emit */
static const DWORD layer_pass_gs_shdr[] = {
    0x52444853, 0x000000fc, 0x00020040, 0x0000003f,
    0x05000061, 0x002010f2, 0x00000003, 0x00000000, 0x00000001, /* dcl_input_siv v[3][0].xyzw, position */
    0x0400005f, 0x00201012, 0x00000003, 0x00000001,             /* dcl_input v[3][1].x */
    0x0100185d,                                                 /* dcl_inputprimitive triangle */
    0x0100285c,                                                 /* dcl_outputtopology trianglestrip */
    0x04000067, 0x001020f2, 0x00000000, 0x00000001,             /* dcl_output_siv o0.xyzw, position */
    0x04000067, 0x00102012, 0x00000001, 0x00000004,             /* dcl_output_siv o1.x, rendertarget_array_index */
    0x0200005e, 0x00000003,                                     /* dcl_maxout 3 */
    LAYER_PASS_VERTEX(0), LAYER_PASS_VERTEX(1), LAYER_PASS_VERTEX(2),
    0x0100003e,                                                 /* ret */
};

/* The shader chunk of quad_ds_code with a LAYER of 1 in o1.x */
static const DWORD layer_ds_shex[] = {
    0x58454853, 0, 0x00040050, 0,
    0x01002093, 0x01001895, 0x0100086a, 0x0200005f, 0x0001c032, 0x0400005f, 0x002190f2, 0x00000004,
    0x00000000, 0x04000067, 0x001020f2, 0x00000000, 0x00000001,
    0x03000065, 0x00102012, 0x00000001,                         /* dcl_output o1.x */
    0x02000068, 0x00000002, 0x0a000000, 0x001000f2, 0x00000000, 0x80219e46, 0x00000041, 0x00000002,
    0x00000000, 0x00219e46, 0x00000003, 0x00000000, 0x09000032, 0x001000f2, 0x00000000, 0x0001c006,
    0x00100e46, 0x00000000, 0x00219e46, 0x00000002, 0x00000000, 0x0a000000, 0x001000f2, 0x00000001,
    0x80219e46, 0x00000041, 0x00000000, 0x00000000, 0x00219e46, 0x00000001, 0x00000000, 0x09000032,
    0x001000f2, 0x00000001, 0x0001c006, 0x00100e46, 0x00000001, 0x00219e46, 0x00000000, 0x00000000,
    0x08000000, 0x001000f2, 0x00000000, 0x00100e46, 0x00000000, 0x80100e46, 0x00000041, 0x00000001,
    0x08000032, 0x001020f2, 0x00000000, 0x0001c556, 0x00100e46, 0x00000000, 0x00100e46, 0x00000001,
    0x05000036, 0x00102012, 0x00000001, 0x00004001, 0x00000001, /* mov o1.x, l(1) */
    0x0100003e,                                                 /* ret */
};
/* The input and patch constant signature chunks of quad_ds_code */
#define QUAD_DS_ISGN ((const DWORD *)quad_ds_code + 12)
#define QUAD_DS_ISGN_WORDS 13
#define QUAD_DS_PCSG ((const DWORD *)quad_ds_code + 25)
#define QUAD_DS_PCSG_WORDS 49

/* The position passed through, COLOR red and SV_ClipDistance -1, which clips
   every vertex */
static const DWORD clip_vs_shdr[] = {
    0x52444853, 0, 0x00010040, 0,
    0x0300005f, 0x001010f2, 0x00000000,                         /* dcl_input v0.xyzw */
    0x04000067, 0x001020f2, 0x00000000, 0x00000001,             /* dcl_output_siv o0.xyzw, position */
    0x03000065, 0x001020f2, 0x00000001,                         /* dcl_output o1.xyzw */
    0x04000067, 0x00102012, 0x00000002, 0x00000002,             /* dcl_output_siv o2.x, clip_distance */
    0x05000036, 0x001020f2, 0x00000000, 0x00101e46, 0x00000000, /* mov o0, v0 */
    0x08000036, 0x001020f2, 0x00000001, 0x00004002, 0x3f800000, 0x00000000, 0x00000000, 0x3f800000,
                                                                /* mov o1, l(1.0, 0.0, 0.0, 1.0) */
    0x05000036, 0x00102012, 0x00000002, 0x00004001, 0xbf800000, /* mov o2.x, l(-1.0) */
    0x0100003e,                                                 /* ret */
};

/* The position passed through and COLOR red */
static const DWORD color_vs_shdr[] = {
    0x52444853, 0, 0x00010040, 0,
    0x0300005f, 0x001010f2, 0x00000000,                         /* dcl_input v0.xyzw */
    0x04000067, 0x001020f2, 0x00000000, 0x00000001,             /* dcl_output_siv o0.xyzw, position */
    0x03000065, 0x001020f2, 0x00000001,                         /* dcl_output o1.xyzw */
    0x05000036, 0x001020f2, 0x00000000, 0x00101e46, 0x00000000, /* mov o0, v0 */
    0x08000036, 0x001020f2, 0x00000001, 0x00004002, 0x3f800000, 0x00000000, 0x00000000, 0x3f800000,
                                                                /* mov o1, l(1.0, 0.0, 0.0, 1.0) */
    0x0100003e,                                                 /* ret */
};

/* COLOR as the target's color */
static const DWORD color_ps_shdr[] = {
    0x52444853, 0, 0x00000040, 0,
    0x03001062, 0x001010f2, 0x00000001,                         /* dcl_input_ps linear v1.xyzw */
    0x03000065, 0x001020f2, 0x00000000,                         /* dcl_output o0.xyzw */
    0x05000036, 0x001020f2, 0x00000000, 0x00101e46, 0x00000001, /* mov o0, v1 */
    0x0100003e,                                                 /* ret */
};

/* The geometry shaders of a triangle with SV_POSITION and COLOR in and out:
   one that passes its triangle through, the vertices emitted in order, and
   shaders that differ from it in one point each, which DXMT must not take
   as a pass-through. Each draws the vertex shader's red at the pixel the
   case reads back only if it is taken as one. */
#define COLOR_GS_HEAD(topology)                                                                                \
    0x52444853, 0, 0x00020040, 0,                                                                             \
    0x05000061, 0x002010f2, 0x00000003, 0x00000000, 0x00000001, /* dcl_input_siv v[3][0].xyzw, position */   \
    0x0400005f, 0x002010f2, 0x00000003, 0x00000001,             /* dcl_input v[3][1].xyzw */                 \
    0x0100185d,                                                 /* dcl_inputprimitive triangle */            \
    topology,                                                   /* dcl_outputtopology */                     \
    0x04000067, 0x001020f2, 0x00000000, 0x00000001,             /* dcl_output_siv o0.xyzw, position */       \
    0x03000065, 0x001020f2, 0x00000001,                         /* dcl_output o1.xyzw */                     \
    0x0200005e, 0x00000003                                      /* dcl_maxout 3 */
#define SM4_TRIANGLESTRIP 0x0100285c /* dcl_outputtopology trianglestrip */
#define SM4_POINTLIST 0x0100085c     /* dcl_outputtopology pointlist */
#define SM4_EMIT 0x01000013          /* emit */
#define SM4_RET 0x0100003e           /* ret */
#define MOV_POSITION(v) 0x06000036, 0x001020f2, 0x00000000, 0x00201e46, v, 0x00000000 /* mov o0, v[v][0] */
#define MOV_COLOR(v) 0x06000036, 0x001020f2, 0x00000001, 0x00201e46, v, 0x00000001    /* mov o1, v[v][1] */
#define PASS_VERTEX(v) MOV_POSITION(v), MOV_COLOR(v), SM4_EMIT

static const DWORD pass_gs_shdr[] = {
    COLOR_GS_HEAD(SM4_TRIANGLESTRIP), PASS_VERTEX(0), PASS_VERTEX(1), PASS_VERTEX(2), SM4_RET,
};
/* The vertices in the other order, which turns the triangles away */
static const DWORD order_gs_shdr[] = {
    COLOR_GS_HEAD(SM4_TRIANGLESTRIP), PASS_VERTEX(0), PASS_VERTEX(2), PASS_VERTEX(1), SM4_RET,
};
/* The outputs written for the first vertex only and emitted three times:
   they are undefined after the first emit */
static const DWORD first_gs_shdr[] = {
    COLOR_GS_HEAD(SM4_TRIANGLESTRIP), PASS_VERTEX(0), SM4_EMIT, SM4_EMIT, SM4_RET,
};
/* Two vertices, no triangle */
static const DWORD part_gs_shdr[] = {
    COLOR_GS_HEAD(SM4_TRIANGLESTRIP), PASS_VERTEX(0), PASS_VERTEX(1), SM4_RET,
};
/* The vertices as points */
static const DWORD points_gs_shdr[] = {
    COLOR_GS_HEAD(SM4_POINTLIST), PASS_VERTEX(0), PASS_VERTEX(1), PASS_VERTEX(2), SM4_RET,
};
/* A constant position off the target */
#define CONSTANT_VERTEX(v)                                                                                     \
    0x08000036, 0x001020f2, 0x00000000, 0x00004002, 0x40000000, 0x40000000, 0x3f000000, 0x3f800000,          \
                                                                /* mov o0, l(2.0, 2.0, 0.5, 1.0) */          \
    MOV_COLOR(v), SM4_EMIT
static const DWORD constant_gs_shdr[] = {
    COLOR_GS_HEAD(SM4_TRIANGLESTRIP), CONSTANT_VERTEX(0), CONSTANT_VERTEX(1), CONSTANT_VERTEX(2), SM4_RET,
};
/* x and y of the position swapped */
#define SWIZZLE_VERTEX(v)                                                                                      \
    0x06000036, 0x001020f2, 0x00000000, 0x00201e16, v, 0x00000000, /* mov o0, v[v][0].yxzw */                \
    MOV_COLOR(v), SM4_EMIT
static const DWORD swizzle_gs_shdr[] = {
    COLOR_GS_HEAD(SM4_TRIANGLESTRIP), SWIZZLE_VERTEX(0), SWIZZLE_VERTEX(1), SWIZZLE_VERTEX(2), SM4_RET,
};
/* x of the position negated */
#define NEGATE_VERTEX(v)                                                                                       \
    0x07000036, 0x00102012, 0x00000000, 0x8020100a, 0x00000041, v, 0x00000000, /* mov o0.x, -v[v][0].x */   \
    0x06000036, 0x001020e2, 0x00000000, 0x00201e56, v, 0x00000000,             /* mov o0.yzw, v[v][0].yyzw */ \
    MOV_COLOR(v), SM4_EMIT
static const DWORD negate_gs_shdr[] = {
    COLOR_GS_HEAD(SM4_TRIANGLESTRIP), NEGATE_VERTEX(0), NEGATE_VERTEX(1), NEGATE_VERTEX(2), SM4_RET,
};
/* The position saturated, which puts every vertex of the half quad at x 0 */
#define SATURATE_VERTEX(v)                                                                                     \
    0x06002036, 0x001020f2, 0x00000000, 0x00201e46, v, 0x00000000, /* mov_sat o0, v[v][0] */                 \
    MOV_COLOR(v), SM4_EMIT
static const DWORD saturate_gs_shdr[] = {
    COLOR_GS_HEAD(SM4_TRIANGLESTRIP), SATURATE_VERTEX(0), SATURATE_VERTEX(1), SATURATE_VERTEX(2), SM4_RET,
};
/* COLOR from the position's register: the pixel's color is the position */
#define REGISTER_VERTEX(v)                                                                                     \
    MOV_POSITION(v), 0x06000036, 0x001020f2, 0x00000001, 0x00201e46, v, 0x00000000, /* mov o1, v[v][0] */   \
    SM4_EMIT
static const DWORD register_gs_shdr[] = {
    COLOR_GS_HEAD(SM4_TRIANGLESTRIP), REGISTER_VERTEX(0), REGISTER_VERTEX(1), REGISTER_VERTEX(2), SM4_RET,
};

/* A geometry shader that passes the domain shader's triangles through */
static const DWORD position_pass_gs_shdr[] = {
    0x52444853, 0, 0x00020040, 0,
    0x05000061, 0x002010f2, 0x00000003, 0x00000000, 0x00000001, /* dcl_input_siv v[3][0].xyzw, position */
    0x0100185d,                                                 /* dcl_inputprimitive triangle */
    SM4_TRIANGLESTRIP,
    0x04000067, 0x001020f2, 0x00000000, 0x00000001,             /* dcl_output_siv o0.xyzw, position */
    0x0200005e, 0x00000003,                                     /* dcl_maxout 3 */
    MOV_POSITION(0), SM4_EMIT, MOV_POSITION(1), SM4_EMIT, MOV_POSITION(2), SM4_EMIT, SM4_RET,
};

/* The private data key the trackers are attached under. */
static const GUID tracker_key = {0x5bd6c0a4, 0x1d0e, 0x4a4b, {0x9b, 0x3e, 0x6a, 0x71, 0x2c, 0x84, 0x10, 0x93}};

struct tracker
{
    IUnknown IUnknown_iface;
    LONG refcount;
    /* The position of its last release among all trackers' (1, 2, ...),
       0 while it is referenced. */
    int destroyed;
};

static int destroy_count;

static HRESULT STDMETHODCALLTYPE tracker_QueryInterface(IUnknown *iface, REFIID iid, void **out)
{
    static const GUID iid_unknown = {0x00000000, 0x0000, 0x0000, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};

    if (!memcmp(iid, &iid_unknown, sizeof(GUID)))
    {
        IUnknown_AddRef(iface);
        *out = iface;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE tracker_AddRef(IUnknown *iface)
{
    struct tracker *tracker = (struct tracker *)iface;

    return InterlockedIncrement(&tracker->refcount);
}

static ULONG STDMETHODCALLTYPE tracker_Release(IUnknown *iface)
{
    struct tracker *tracker = (struct tracker *)iface;
    LONG refcount = InterlockedDecrement(&tracker->refcount);

    if (!refcount)
        tracker->destroyed = ++destroy_count;
    return refcount;
}

static IUnknownVtbl tracker_vtbl = {tracker_QueryInterface, tracker_AddRef, tracker_Release};

static IUnknown *tracker_init(struct tracker *tracker)
{
    tracker->IUnknown_iface.lpVtbl = &tracker_vtbl;
    tracker->refcount = 1;
    tracker->destroyed = 0;
    return &tracker->IUnknown_iface;
}

/* tracker_hand_over: after SetPrivateDataInterface returned hr, drop the
   program's own reference to the tracker, and return whether the object
   now holds the only one. */
static int tracker_hand_over(struct tracker *tracker, HRESULT hr)
{
    IUnknown_Release(&tracker->IUnknown_iface);
    return SUCCEEDED(hr) && tracker->refcount == 1;
}

/* fail_now: end the process with status 1 after a failed lifetime check.
   DXMT can have used freed memory by then, so no DLL detach code may run. */
static void fail_now(const char *name)
{
    printf(PREFIX "%s check FAILED\n", name);
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 1);
}

/* float4 main(uint inner : SV_InnerCoverage) : SV_Target { return inner & 1; } */
static const DWORD inner_ps_code[] = {
    0x43425844, 0x073496bb, 0xeb2e1624, 0xae8c4253, 0x22cf5276, 0x00000001, 0x000000e4, 0x00000004,
    0x00000030, 0x00000040, 0x00000074, 0x000000d4, 0x4e475349, 0x00000008, 0x00000000, 0x00000008,
    0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000000, 0x00000003,
    0x00000000, 0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x58454853, 0x00000058, 0x00000050,
    0x00000016, 0x0100086a, 0x0200005f, 0x0002a001, 0x03000065, 0x001020f2, 0x00000000, 0x02000068,
    0x00000001, 0x06000001, 0x00100012, 0x00000000, 0x0002a00a, 0x00004001, 0x00000001, 0x05000056,
    0x001020f2, 0x00000000, 0x00100006, 0x00000000, 0x0100003e, 0x30494653, 0x00000008, 0x00000400,
    0x00000000,
};

static int check_bytecode(ID3D11Device *device, ID3D11DeviceContext *context)
{
    /* An empty dcl_function_table and an empty dcl_interface, each with its length in the second dword */
    static const DWORD linkage[] = {0x80000091, 4, 0, 0, 0x80000092, 5, 0, 0, 0x00010000};
    enum { SIZE = 6, FLAGS_OFFSET = 11, CHUNK_SIZE = 30, PROGRAM_LENGTH = 32, DCL_INPUT = 34 };
    const UINT full = sizeof(vs_code), cut = sizeof(vs_code) - 16;
    ID3D11InputLayout *il_full = NULL, *il_cut = NULL;
    ID3D11GeometryShader *gs_full = NULL, *gs_cut = NULL;
    ID3D11PixelShader *ps_inner = NULL, *ps_unflagged = NULL, *ps_linked = NULL;
    HRESULT hr_full, hr_cut, hr_gs_full, hr_gs_cut, hr_inner, hr_unflagged, hr_linked;
    DWORD unflagged[ARRAYSIZE(inner_ps_code)], linked[ARRAYSIZE(inner_ps_code) + ARRAYSIZE(linkage)];
    UINT stride = 16, i, flags = 0;
    int ok;

    hr_full = ID3D11Device_CreateInputLayout(device, layout_desc, 3, vs_code, full, &il_full);
    hr_cut = ID3D11Device_CreateInputLayout(device, layout_desc, 3, vs_code, cut, &il_cut);
    hr_gs_full = ID3D11Device_CreateGeometryShaderWithStreamOutput(
        device, vs_code, full, so_decl, 1, &stride, 1, D3D11_SO_NO_RASTERIZED_STREAM, NULL, &gs_full);
    hr_gs_cut = ID3D11Device_CreateGeometryShaderWithStreamOutput(
        device, vs_code, cut, so_decl, 1, &stride, 1, D3D11_SO_NO_RASTERIZED_STREAM, NULL, &gs_cut);
    hr_inner = ID3D11Device_CreatePixelShader(device, inner_ps_code, sizeof(inner_ps_code), NULL, &ps_inner);
    /* The same with another name for the chunk of the feature flags, SFI0 */
    for (i = 0; i < ARRAYSIZE(unflagged); i++)
    {
        const BOOL is_flags = inner_ps_code[i] == 0x30494653;

        unflagged[i] = is_flags ? 0x30585858 : inner_ps_code[i];
        flags += is_flags;
    }
    set_dxbc_checksum(unflagged, sizeof(unflagged));
    hr_unflagged = ID3D11Device_CreatePixelShader(device, unflagged, sizeof(unflagged), NULL, &ps_unflagged);
    /* And with declarations for class linkage in front of the input's */
    memcpy(linked, inner_ps_code, DCL_INPUT * sizeof(DWORD));
    memcpy(linked + DCL_INPUT, linkage, sizeof(linkage));
    memcpy(linked + DCL_INPUT + ARRAYSIZE(linkage), inner_ps_code + DCL_INPUT,
           sizeof(inner_ps_code) - DCL_INPUT * sizeof(DWORD));
    linked[SIZE] += sizeof(linkage);
    linked[FLAGS_OFFSET] += sizeof(linkage);
    linked[CHUNK_SIZE] += sizeof(linkage);
    linked[PROGRAM_LENGTH] += ARRAYSIZE(linkage);
    set_dxbc_checksum(linked, sizeof(linked));
    hr_linked = ID3D11Device_CreatePixelShader(device, linked, sizeof(linked), NULL, &ps_linked);
    ok = SUCCEEDED(hr_full) && FAILED(hr_cut) && SUCCEEDED(hr_gs_full) && FAILED(hr_gs_cut) && flags == 1
         && hr_inner == E_INVALIDARG && hr_unflagged == E_INVALIDARG && hr_linked == E_INVALIDARG;

    printf(PREFIX "bytecode: input layout full %#lx short %#lx, stream output full %#lx short %#lx\n",
           (unsigned long)hr_full, (unsigned long)hr_cut, (unsigned long)hr_gs_full, (unsigned long)hr_gs_cut);
    printf(PREFIX "bytecode: pixel shader with inner coverage %#lx, without the feature flags %#lx,"
                  " with class linkage %#lx\n",
           (unsigned long)hr_inner, (unsigned long)hr_unflagged, (unsigned long)hr_linked);
    printf(PREFIX "bytecode check %s\n", ok ? "ok" : "FAILED");

    if (ps_inner)
        ID3D11PixelShader_Release(ps_inner);
    if (ps_unflagged)
        ID3D11PixelShader_Release(ps_unflagged);
    if (ps_linked)
        ID3D11PixelShader_Release(ps_linked);
    if (il_full)
        ID3D11InputLayout_Release(il_full);
    if (il_cut)
        ID3D11InputLayout_Release(il_cut);
    if (gs_full)
        ID3D11GeometryShader_Release(gs_full);
    if (gs_cut)
        ID3D11GeometryShader_Release(gs_cut);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return ok ? 0 : 1;
}

static int check_swap_state(ID3D11Device *device, ID3D11DeviceContext *context)
{
    ID3DDeviceContextState *state, *previous = NULL;
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    ID3D11DeviceContext1 *context1;
    ID3D11Device1 *device1;
    struct tracker tracker;
    int alive, ok;
    HRESULT hr;

    if (FAILED(hr = ID3D11Device_QueryInterface(device, &IID_ID3D11Device1, (void **)&device1))
        || FAILED(hr = ID3D11DeviceContext_QueryInterface(context, &IID_ID3D11DeviceContext1, (void **)&context1)))
    {
        printf(PREFIX "swap-state: no ID3D11Device1 or ID3D11DeviceContext1, %#lx\n", (unsigned long)hr);
        return 3;
    }
    hr = ID3D11Device1_CreateDeviceContextState(device1, 0, &level, 1, D3D11_SDK_VERSION, &IID_ID3D11Device1,
                                                NULL, &state);
    if (FAILED(hr))
    {
        printf(PREFIX "swap-state: CreateDeviceContextState failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    hr = ID3DDeviceContextState_SetPrivateDataInterface(state, &tracker_key, tracker_init(&tracker));
    if (!tracker_hand_over(&tracker, hr))
    {
        printf(PREFIX "swap-state: SetPrivateDataInterface %#lx, tracker references %ld\n", (unsigned long)hr,
               tracker.refcount);
        return 3;
    }

    /* Install the state, which the context then holds, and release the
       program's reference: the installed state is the only holder. */
    ID3D11DeviceContext1_SwapDeviceContextState(context1, state, &previous);
    ID3DDeviceContextState_Release(state);
    if (!previous || tracker.destroyed)
    {
        printf(PREFIX "swap-state: first swap returned %p, state destroyed %d\n", (void *)previous,
               tracker.destroyed);
        return 3;
    }

    /* Swap in the installed state through that released pointer. */
    ID3D11DeviceContext1_SwapDeviceContextState(context1, state, NULL);
    alive = !tracker.destroyed;
    printf(PREFIX "swap-state: installed state %s by swapping it in again\n", alive ? "kept" : "destroyed");
    if (!alive)
    {
        fail_now("swap-state");
        return 1;
    }

    /* Swapping the previous state back in releases the last reference, which
       shows that the tracker records the state's destruction. */
    ID3D11DeviceContext1_SwapDeviceContextState(context1, previous, NULL);
    ok = tracker.destroyed != 0;
    printf(PREFIX "swap-state: state %s when swapped out\n", ok ? "destroyed" : "kept");
    printf(PREFIX "swap-state check %s\n", ok ? "ok" : "FAILED");

    ID3DDeviceContextState_Release(previous);
    ID3D11DeviceContext1_Release(context1);
    ID3D11Device1_Release(device1);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return ok ? 0 : 1;
}

static int check_deferred(ID3D11Device *device, ID3D11DeviceContext *context)
{
    struct tracker device_tracker, deferred_tracker;
    ID3D11DeviceContext *deferred;
    int alive, ok;
    HRESULT hr;

    if (FAILED(hr = ID3D11Device_CreateDeferredContext(device, 0, &deferred)))
    {
        printf(PREFIX "deferred: CreateDeferredContext failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    hr = ID3D11Device_SetPrivateDataInterface(device, &tracker_key, tracker_init(&device_tracker));
    if (!tracker_hand_over(&device_tracker, hr))
    {
        printf(PREFIX "deferred: device SetPrivateDataInterface %#lx, tracker references %ld\n",
               (unsigned long)hr, device_tracker.refcount);
        return 3;
    }
    hr = ID3D11DeviceContext_SetPrivateDataInterface(deferred, &tracker_key, tracker_init(&deferred_tracker));
    if (!tracker_hand_over(&deferred_tracker, hr))
    {
        printf(PREFIX "deferred: context SetPrivateDataInterface %#lx, tracker references %ld\n",
               (unsigned long)hr, deferred_tracker.refcount);
        return 3;
    }

    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    alive = !device_tracker.destroyed;
    ID3D11DeviceContext_Release(deferred);
    ok = alive && deferred_tracker.destroyed && device_tracker.destroyed
         && deferred_tracker.destroyed < device_tracker.destroyed;

    printf(PREFIX "deferred: device %s after its release; destroyed in order: device %d, deferred context %d\n",
           alive ? "kept" : "destroyed", device_tracker.destroyed, deferred_tracker.destroyed);
    if (!ok)
    {
        fail_now("deferred");
        return 1;
    }
    printf(PREFIX "deferred check ok\n");
    return 0;
}

#define BIAS_SIZE 64
/* The pixel read back, near the centre, inside every quad drawn. */
#define BIAS_X 31
#define BIAS_Y 31
#define D24_MAX 16777215.0

struct bias_target
{
    ID3D11Texture2D *color, *color_staging, *depth, *depth_staging;
    ID3D11RenderTargetView *rtv;
    ID3D11DepthStencilView *dsv;
};

static HRESULT create_bias_texture(ID3D11Device *device, DXGI_FORMAT format, UINT bind, BOOL staging,
                                   ID3D11Texture2D **texture)
{
    D3D11_TEXTURE2D_DESC desc = {0};

    desc.Width = BIAS_SIZE;
    desc.Height = BIAS_SIZE;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = staging ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT;
    desc.BindFlags = staging ? 0 : bind;
    desc.CPUAccessFlags = staging ? D3D11_CPU_ACCESS_READ : 0;
    return ID3D11Device_CreateTexture2D(device, &desc, NULL, texture);
}

/* read_bias_pixel: copy both targets to their staging textures and return
   the 24-bit depth and the color of the pixel read back, or FALSE when a
   Map fails. */
static BOOL read_bias_pixel(ID3D11DeviceContext *context, struct bias_target *target, UINT *depth, UINT *color)
{
    D3D11_MAPPED_SUBRESOURCE map;

    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)target->depth_staging,
                                     (ID3D11Resource *)target->depth);
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)target->color_staging,
                                     (ID3D11Resource *)target->color);
    if (FAILED(ID3D11DeviceContext_Map(context, (ID3D11Resource *)target->depth_staging, 0, D3D11_MAP_READ, 0, &map)))
        return FALSE;
    /* D24_UNORM_S8_UINT: depth in the low 24 bits, stencil in the high 8 */
    *depth = ((const UINT *)((const BYTE *)map.pData + BIAS_Y * map.RowPitch))[BIAS_X] & 0xffffff;
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)target->depth_staging, 0);
    if (FAILED(ID3D11DeviceContext_Map(context, (ID3D11Resource *)target->color_staging, 0, D3D11_MAP_READ, 0, &map)))
        return FALSE;
    *color = ((const UINT *)((const BYTE *)map.pData + BIAS_Y * map.RowPitch))[BIAS_X];
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)target->color_staging, 0);
    return TRUE;
}

/* draw_bias: clear, then for each of the draws DepthBias values set a
   rasterizer state with it and draw count vertices of the bound input, all
   in one render pass, and return the pixel's depth and color. */
static BOOL draw_bias(ID3D11Device *device, ID3D11DeviceContext *context, struct bias_target *target,
                      const int *depth_biases, UINT draws, float slope_scaled_depth_bias, UINT count, UINT *depth,
                      UINT *color)
{
    static const float zero[4];
    D3D11_RASTERIZER_DESC rs_desc = {0};
    ID3D11RasterizerState *rs[2] = {0};
    BOOL ok = TRUE;
    UINT i;

    if (draws > ARRAYSIZE(rs))
        return FALSE;
    rs_desc.FillMode = D3D11_FILL_SOLID;
    rs_desc.CullMode = D3D11_CULL_NONE;
    rs_desc.SlopeScaledDepthBias = slope_scaled_depth_bias;
    rs_desc.DepthClipEnable = TRUE;
    for (i = 0; i < draws && ok; i++)
    {
        rs_desc.DepthBias = depth_biases[i];
        ok = SUCCEEDED(ID3D11Device_CreateRasterizerState(device, &rs_desc, &rs[i]));
    }
    if (ok)
    {
        ID3D11DeviceContext_ClearRenderTargetView(context, target->rtv, zero);
        ID3D11DeviceContext_ClearDepthStencilView(context, target->dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL,
                                                  1.0f, 0);
        for (i = 0; i < draws; i++)
        {
            ID3D11DeviceContext_RSSetState(context, rs[i]);
            ID3D11DeviceContext_Draw(context, count, 0);
        }
        ID3D11DeviceContext_RSSetState(context, NULL);
        ok = read_bias_pixel(context, target, depth, color);
    }
    for (i = 0; i < draws; i++)
        if (rs[i])
            ID3D11RasterizerState_Release(rs[i]);
    return ok;
}

/* check_bias_result: print one draw's result and return whether its depth is
   within tolerance units of expected and its color is want_color. */
static int check_bias_result(const char *what, UINT depth, double expected, UINT tolerance, UINT color,
                             UINT want_color)
{
    UINT want = (UINT)(expected + 0.5);
    UINT diff = depth > want ? depth - want : want - depth;
    int ok = diff <= tolerance && (color & 0x00ffffff) == want_color;

    printf(PREFIX "depth-bias: %s: depth %#x, expected %#x (+-%u), color %#x %s\n", what, depth, want, tolerance,
           color, ok ? "ok" : "FAILED");
    return ok;
}

static int check_depth_bias(ID3D11Device *device, ID3D11DeviceContext *context)
{
    /* Triangle strips over the whole target: flat at 0.25, and sloped from
       0.375 at the bottom to 0.125 at the top. */
    static const float flat_quad[] = {
        -1.0f, -1.0f, 0.25f, -1.0f, 1.0f, 0.25f, 1.0f, -1.0f, 0.25f, 1.0f, 1.0f, 0.25f,
    };
    static const float sloped_quad[] = {
        -1.0f, -1.0f, 0.375f, -1.0f, 1.0f, 0.125f, 1.0f, -1.0f, 0.375f, 1.0f, 1.0f, 0.125f,
    };
    /* One point for the geometry shader; vs_code reads POSITION, COLOR and
       COLOR1. */
    static const float point[] = {
        0.0f, 0.0f, 0.25f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
    };
    /* The pixel shader's red with any alpha, and the cleared color. */
    static const UINT red = 0x0000ff, cleared = 0;
    static const int plus[] = {1000}, minus[] = {-1000}, none[] = {0}, plus_then_minus[] = {1000, -1000};
    D3D11_BUFFER_DESC buffer_desc = {0};
    D3D11_SUBRESOURCE_DATA data = {0};
    ID3D11Buffer *flat_vb = NULL, *sloped_vb = NULL, *point_vb = NULL;
    ID3D11InputLayout *quad_layout = NULL, *point_layout = NULL;
    ID3D11VertexShader *quad_vs = NULL, *point_vs = NULL;
    ID3D11GeometryShader *gs = NULL;
    ID3D11PixelShader *ps = NULL;
    struct bias_target target = {0};
    UINT quad_stride = 3 * sizeof(float), point_stride = 12 * sizeof(float), offset = 0;
    UINT depth, color, sloped_ref;
    D3D11_VIEWPORT vp = {0.0f, 0.0f, BIAS_SIZE, BIAS_SIZE, 0.0f, 1.0f};
    /* MaxDepthSlope of the sloped quad: 0.25 over BIAS_SIZE rows */
    const double slope = 0.25 / BIAS_SIZE;
    int ok = 1, ret = 3;
    HRESULT hr;

    buffer_desc.Usage = D3D11_USAGE_DEFAULT;
    buffer_desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    buffer_desc.ByteWidth = sizeof(flat_quad);
    data.pSysMem = flat_quad;
    if (FAILED(hr = ID3D11Device_CreateBuffer(device, &buffer_desc, &data, &flat_vb)))
        goto done;
    data.pSysMem = sloped_quad;
    if (FAILED(hr = ID3D11Device_CreateBuffer(device, &buffer_desc, &data, &sloped_vb)))
        goto done;
    buffer_desc.ByteWidth = sizeof(point);
    data.pSysMem = point;
    if (FAILED(hr = ID3D11Device_CreateBuffer(device, &buffer_desc, &data, &point_vb)))
        goto done;
    if (FAILED(hr = ID3D11Device_CreateVertexShader(device, quad_vs_code, sizeof(quad_vs_code), NULL, &quad_vs))
        || FAILED(hr = ID3D11Device_CreateVertexShader(device, vs_code, sizeof(vs_code), NULL, &point_vs))
        || FAILED(hr = ID3D11Device_CreateGeometryShader(device, point_quad_gs_code, sizeof(point_quad_gs_code),
                                                         NULL, &gs))
        || FAILED(hr = ID3D11Device_CreatePixelShader(device, red_ps_code, sizeof(red_ps_code), NULL, &ps))
        || FAILED(hr = ID3D11Device_CreateInputLayout(device, quad_layout_desc, 1, quad_vs_code,
                                                      sizeof(quad_vs_code), &quad_layout))
        || FAILED(hr = ID3D11Device_CreateInputLayout(device, layout_desc, 3, vs_code, sizeof(vs_code),
                                                      &point_layout)))
        goto done;
    if (FAILED(hr = create_bias_texture(device, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET, FALSE,
                                        &target.color))
        || FAILED(hr = create_bias_texture(device, DXGI_FORMAT_R8G8B8A8_UNORM, 0, TRUE, &target.color_staging))
        || FAILED(hr = create_bias_texture(device, DXGI_FORMAT_D24_UNORM_S8_UINT, D3D11_BIND_DEPTH_STENCIL, FALSE,
                                           &target.depth))
        || FAILED(hr = create_bias_texture(device, DXGI_FORMAT_D24_UNORM_S8_UINT, 0, TRUE, &target.depth_staging))
        || FAILED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target.color, NULL,
                                                           &target.rtv))
        || FAILED(hr = ID3D11Device_CreateDepthStencilView(device, (ID3D11Resource *)target.depth, NULL,
                                                           &target.dsv)))
        goto done;

    ID3D11DeviceContext_OMSetRenderTargets(context, 1, &target.rtv, target.dsv);
    ID3D11DeviceContext_RSSetViewports(context, 1, &vp);
    ID3D11DeviceContext_IASetInputLayout(context, quad_layout);
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11DeviceContext_VSSetShader(context, quad_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);
    hr = E_FAIL;

    /* A constant bias of each sign, with a pixel shader. */
    ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &flat_vb, &quad_stride, &offset);
    if (!draw_bias(device, context, &target, plus, 1, 0.0f, 4, &depth, &color))
        goto done;
    ok &= check_bias_result("pixel shader, DepthBias 1000", depth, 0.25 * D24_MAX + 1000, 1, color, red);
    if (!draw_bias(device, context, &target, minus, 1, 0.0f, 4, &depth, &color))
        goto done;
    ok &= check_bias_result("pixel shader, DepthBias -1000", depth, 0.25 * D24_MAX - 1000, 1, color, red);

    /* +1000, then -1000 in the same render pass, which switches the pipeline
       and the bias between the draws: under LESS the second draw's depth is
       the one left. */
    if (!draw_bias(device, context, &target, plus_then_minus, 2, 0.0f, 4, &depth, &color))
        goto done;
    ok &= check_bias_result("pixel shader, DepthBias 1000 then -1000 in one pass", depth, 0.25 * D24_MAX - 1000, 1,
                            color, red);

    /* Both terms, of opposite signs, on the sloped quad; the reference is
       the same draw without a bias. */
    ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &sloped_vb, &quad_stride, &offset);
    if (!draw_bias(device, context, &target, none, 1, 0.0f, 4, &sloped_ref, &color))
        goto done;
    if (!draw_bias(device, context, &target, plus, 1, -2.0f, 4, &depth, &color))
        goto done;
    ok &= check_bias_result("pixel shader, DepthBias 1000, SlopeScaledDepthBias -2", depth,
                            sloped_ref + 1000 - 2.0 * slope * D24_MAX, 3, color, red);

    /* The same without a pixel shader: depth only, the color stays
       cleared. */
    ID3D11DeviceContext_PSSetShader(context, NULL, NULL, 0);
    if (!draw_bias(device, context, &target, plus, 1, -2.0f, 4, &depth, &color))
        goto done;
    ok &= check_bias_result("no pixel shader, DepthBias 1000, SlopeScaledDepthBias -2", depth,
                            sloped_ref + 1000 - 2.0 * slope * D24_MAX, 3, color, cleared);

    /* Through the geometry shader, with the pixel shader. */
    ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(context, point_layout);
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &point_vb, &point_stride, &offset);
    ID3D11DeviceContext_VSSetShader(context, point_vs, NULL, 0);
    ID3D11DeviceContext_GSSetShader(context, gs, NULL, 0);
    if (!draw_bias(device, context, &target, plus, 1, 0.0f, 1, &depth, &color))
        goto done;
    ok &= check_bias_result("geometry shader, DepthBias 1000", depth, 0.25 * D24_MAX + 1000, 1, color, red);
    ID3D11DeviceContext_GSSetShader(context, NULL, NULL, 0);

    printf(PREFIX "depth-bias check %s\n", ok ? "ok" : "FAILED");
    ret = ok ? 0 : 1;

done:
    if (ret == 3)
        printf(PREFIX "depth-bias: setup or readback failed, %#lx\n", (unsigned long)hr);
    if (target.dsv)
        ID3D11DepthStencilView_Release(target.dsv);
    if (target.rtv)
        ID3D11RenderTargetView_Release(target.rtv);
    if (target.depth_staging)
        ID3D11Texture2D_Release(target.depth_staging);
    if (target.depth)
        ID3D11Texture2D_Release(target.depth);
    if (target.color_staging)
        ID3D11Texture2D_Release(target.color_staging);
    if (target.color)
        ID3D11Texture2D_Release(target.color);
    if (point_layout)
        ID3D11InputLayout_Release(point_layout);
    if (quad_layout)
        ID3D11InputLayout_Release(quad_layout);
    if (ps)
        ID3D11PixelShader_Release(ps);
    if (gs)
        ID3D11GeometryShader_Release(gs);
    if (point_vs)
        ID3D11VertexShader_Release(point_vs);
    if (quad_vs)
        ID3D11VertexShader_Release(quad_vs);
    if (point_vb)
        ID3D11Buffer_Release(point_vb);
    if (sloped_vb)
        ID3D11Buffer_Release(sloped_vb);
    if (flat_vb)
        ID3D11Buffer_Release(flat_vb);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return ret;
}

/* The units of the index cases sit side by side on the middle row of a
   BIAS_SIZE target, unit u centred at x = -0.75 + 0.5 * u. */
#define INDEX_UNITS 4
#define INDEX_UNIT_X(u) (-0.75f + 0.5f * (u))
#define INDEX_UNIT_PIXEL(u) (BIAS_SIZE / 8 + (u) * BIAS_SIZE / 4)

/* The index buffers in units; each unit u stands for the vertices
   u * n to u * n + n - 1 of a unit of n vertices. */
static const UINT index16_units[] = {2, 1, 0, 0};
static const UINT index32_units[] = {0, 3};

struct index_draw
{
    /* DXGI_FORMAT_UNKNOWN for a non-indexed draw */
    DXGI_FORMAT format;
    /* The first vertex or index, in units */
    UINT start;
};

/* Each pass draws two units and must light exactly those (the mask). On
   the pipeline of the first draw, the second one would read the vertices
   of unit 0 instead of those in the comment: DrawIndexed takes StartIndex
   for its first vertex, Draw reads the indices of index16_units[3], and
   indices of the other width read as these give unit 0 too, except in the
   last pass with patches, which then read vertices past the buffer. */
static const struct
{
    const char *what;
    struct index_draw draws[2];
    UINT lit;
} index_passes[] = {
    /* 0 instead of 2 */
    {"Draw, then DrawIndexed", {{DXGI_FORMAT_UNKNOWN, 0}, {DXGI_FORMAT_R16_UINT, 0}}, 0x5},
    /* 0 instead of 3 */
    {"R16, then R32 indices", {{DXGI_FORMAT_R16_UINT, 1}, {DXGI_FORMAT_R32_UINT, 1}}, 0xa},
    /* 0 instead of 3 */
    {"DrawIndexed, then Draw", {{DXGI_FORMAT_R16_UINT, 0}, {DXGI_FORMAT_UNKNOWN, 3}}, 0xc},
    /* 0 instead of 1 */
    {"R32, then R16 indices", {{DXGI_FORMAT_R32_UINT, 1}, {DXGI_FORMAT_R16_UINT, 1}}, 0xa},
};

/* check_index_draws: with the shaders, input layout, topology and vertex
   buffer of INDEX_UNITS units of n vertices each bound, run index_passes
   and return 0 when each lit the units it should, 1 when one did not and
   3 when the setup or a readback failed. */
static int check_index_draws(ID3D11Device *device, ID3D11DeviceContext *context, const char *name, UINT n)
{
    static const float zero[4];
    D3D11_VIEWPORT vp = {0.0f, 0.0f, BIAS_SIZE, BIAS_SIZE, 0.0f, 1.0f};
    D3D11_BUFFER_DESC buffer_desc = {0};
    D3D11_SUBRESOURCE_DATA data = {0};
    D3D11_RASTERIZER_DESC rs_desc = {0};
    ID3D11Texture2D *color = NULL, *staging = NULL;
    ID3D11Buffer *ib16 = NULL, *ib32 = NULL;
    ID3D11RasterizerState *rs = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    D3D11_MAPPED_SUBRESOURCE map;
    USHORT indices16[ARRAYSIZE(index16_units) * 4];
    UINT indices32[ARRAYSIZE(index32_units) * 4];
    UINT i, j, u, lit;
    int ok = 1, ret = 3;
    HRESULT hr = E_INVALIDARG;

    if (n > 4)
        goto done;
    for (i = 0; i < ARRAYSIZE(index16_units); i++)
        for (j = 0; j < n; j++)
            indices16[i * n + j] = index16_units[i] * n + j;
    for (i = 0; i < ARRAYSIZE(index32_units); i++)
        for (j = 0; j < n; j++)
            indices32[i * n + j] = index32_units[i] * n + j;
    buffer_desc.Usage = D3D11_USAGE_DEFAULT;
    buffer_desc.BindFlags = D3D11_BIND_INDEX_BUFFER;
    buffer_desc.ByteWidth = ARRAYSIZE(index16_units) * n * sizeof(*indices16);
    data.pSysMem = indices16;
    if (FAILED(hr = ID3D11Device_CreateBuffer(device, &buffer_desc, &data, &ib16)))
        goto done;
    buffer_desc.ByteWidth = ARRAYSIZE(index32_units) * n * sizeof(*indices32);
    data.pSysMem = indices32;
    if (FAILED(hr = ID3D11Device_CreateBuffer(device, &buffer_desc, &data, &ib32)))
        goto done;
    rs_desc.FillMode = D3D11_FILL_SOLID;
    rs_desc.CullMode = D3D11_CULL_NONE;
    rs_desc.DepthClipEnable = TRUE;
    if (FAILED(hr = ID3D11Device_CreateRasterizerState(device, &rs_desc, &rs))
        || FAILED(hr = create_bias_texture(device, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET, FALSE,
                                           &color))
        || FAILED(hr = create_bias_texture(device, DXGI_FORMAT_R8G8B8A8_UNORM, 0, TRUE, &staging))
        || FAILED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)color, NULL, &rtv)))
        goto done;

    ID3D11DeviceContext_OMSetRenderTargets(context, 1, &rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(context, 1, &vp);
    ID3D11DeviceContext_RSSetState(context, rs);
    for (i = 0; i < ARRAYSIZE(index_passes); i++)
    {
        /* The clear before and the copy after end the render pass, so the
           first draw of each pass builds its own pipeline. */
        ID3D11DeviceContext_ClearRenderTargetView(context, rtv, zero);
        for (j = 0; j < ARRAYSIZE(index_passes[i].draws); j++)
        {
            const struct index_draw *draw = &index_passes[i].draws[j];

            if (draw->format == DXGI_FORMAT_UNKNOWN)
            {
                ID3D11DeviceContext_Draw(context, n, draw->start * n);
                continue;
            }
            ID3D11DeviceContext_IASetIndexBuffer(context, draw->format == DXGI_FORMAT_R16_UINT ? ib16 : ib32,
                                                 draw->format, 0);
            ID3D11DeviceContext_DrawIndexed(context, n, draw->start * n, 0);
        }
        ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)color);
        if (FAILED(hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map)))
            goto done;
        lit = 0;
        for (u = 0; u < INDEX_UNITS; u++)
        {
            UINT pixel = ((const UINT *)((const BYTE *)map.pData + BIAS_SIZE / 2 * map.RowPitch))[INDEX_UNIT_PIXEL(u)];

            /* The pixel shader's red with any alpha */
            if ((pixel & 0x00ffffff) == 0x0000ff)
                lit |= 1u << u;
        }
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
        printf(PREFIX "%s: %s: units lit %#x, expected %#x %s\n", name, index_passes[i].what, lit,
               index_passes[i].lit, lit == index_passes[i].lit ? "ok" : "FAILED");
        ok &= lit == index_passes[i].lit;
    }
    printf(PREFIX "%s check %s\n", name, ok ? "ok" : "FAILED");
    ret = ok ? 0 : 1;

done:
    if (ret == 3)
        printf(PREFIX "%s: setup or readback failed, %#lx\n", name, (unsigned long)hr);
    ID3D11DeviceContext_RSSetState(context, NULL);
    if (rtv)
        ID3D11RenderTargetView_Release(rtv);
    if (staging)
        ID3D11Texture2D_Release(staging);
    if (color)
        ID3D11Texture2D_Release(color);
    if (rs)
        ID3D11RasterizerState_Release(rs);
    if (ib32)
        ID3D11Buffer_Release(ib32);
    if (ib16)
        ID3D11Buffer_Release(ib16);
    return ret;
}

static int check_geometry_index(ID3D11Device *device, ID3D11DeviceContext *context)
{
    /* One point per unit for the geometry shader; vs_code reads POSITION,
       COLOR and COLOR1. */
    float points[INDEX_UNITS][12] = {{0}};
    D3D11_BUFFER_DESC buffer_desc = {0};
    D3D11_SUBRESOURCE_DATA data = {0};
    ID3D11InputLayout *layout = NULL;
    ID3D11GeometryShader *gs = NULL;
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    ID3D11Buffer *vb = NULL;
    UINT stride = sizeof(points[0]), offset = 0, u;
    int ret = 3;
    HRESULT hr;

    for (u = 0; u < INDEX_UNITS; u++)
    {
        points[u][0] = INDEX_UNIT_X(u);
        points[u][2] = 0.5f;
        points[u][3] = 1.0f;
    }
    buffer_desc.Usage = D3D11_USAGE_DEFAULT;
    buffer_desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    buffer_desc.ByteWidth = sizeof(points);
    data.pSysMem = points;
    if (FAILED(hr = ID3D11Device_CreateBuffer(device, &buffer_desc, &data, &vb))
        || FAILED(hr = ID3D11Device_CreateVertexShader(device, vs_code, sizeof(vs_code), NULL, &vs))
        || FAILED(hr = ID3D11Device_CreateGeometryShader(device, point_quad_gs_code, sizeof(point_quad_gs_code),
                                                         NULL, &gs))
        || FAILED(hr = ID3D11Device_CreatePixelShader(device, red_ps_code, sizeof(red_ps_code), NULL, &ps))
        || FAILED(hr = ID3D11Device_CreateInputLayout(device, layout_desc, 3, vs_code, sizeof(vs_code), &layout)))
    {
        printf(PREFIX "geometry-index: setup failed, %#lx\n", (unsigned long)hr);
        goto done;
    }

    ID3D11DeviceContext_IASetInputLayout(context, layout);
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &vb, &stride, &offset);
    ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
    ID3D11DeviceContext_GSSetShader(context, gs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);
    ret = check_index_draws(device, context, "geometry-index", 1);
    ID3D11DeviceContext_GSSetShader(context, NULL, NULL, 0);

done:
    if (layout)
        ID3D11InputLayout_Release(layout);
    if (ps)
        ID3D11PixelShader_Release(ps);
    if (gs)
        ID3D11GeometryShader_Release(gs);
    if (vs)
        ID3D11VertexShader_Release(vs);
    if (vb)
        ID3D11Buffer_Release(vb);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return ret;
}

static int check_tessellation_index(ID3D11Device *device, ID3D11DeviceContext *context)
{
    /* Tessellation factors of 1: each patch becomes the two triangles of
       its quad. */
    static const float factors[8] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    /* One patch per unit, a quad 0.4 wide: control points 0 and 1 along
       the bottom, 2 and 3 along the top. */
    float patches[INDEX_UNITS][4][3];
    D3D11_BUFFER_DESC buffer_desc = {0};
    D3D11_SUBRESOURCE_DATA data = {0};
    ID3D11InputLayout *layout = NULL;
    ID3D11Buffer *vb = NULL, *cb = NULL;
    ID3D11VertexShader *vs = NULL;
    ID3D11HullShader *hs = NULL;
    ID3D11DomainShader *ds = NULL;
    ID3D11PixelShader *ps = NULL;
    UINT stride = sizeof(patches[0][0]), offset = 0, u, k;
    int ret = 3;
    HRESULT hr;

    for (u = 0; u < INDEX_UNITS; u++)
    {
        for (k = 0; k < 4; k++)
        {
            patches[u][k][0] = INDEX_UNIT_X(u) + (k & 1 ? 0.2f : -0.2f);
            patches[u][k][1] = k & 2 ? 0.2f : -0.2f;
            patches[u][k][2] = 0.5f;
        }
    }
    buffer_desc.Usage = D3D11_USAGE_DEFAULT;
    buffer_desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    buffer_desc.ByteWidth = sizeof(patches);
    data.pSysMem = patches;
    if (FAILED(hr = ID3D11Device_CreateBuffer(device, &buffer_desc, &data, &vb)))
        goto failed;
    buffer_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    buffer_desc.ByteWidth = sizeof(factors);
    data.pSysMem = factors;
    if (FAILED(hr = ID3D11Device_CreateBuffer(device, &buffer_desc, &data, &cb))
        || FAILED(hr = ID3D11Device_CreateVertexShader(device, quad_vs_code, sizeof(quad_vs_code), NULL, &vs))
        || FAILED(hr = ID3D11Device_CreateHullShader(device, quad_hs_code, sizeof(quad_hs_code), NULL, &hs))
        || FAILED(hr = ID3D11Device_CreateDomainShader(device, quad_ds_code, sizeof(quad_ds_code), NULL, &ds))
        || FAILED(hr = ID3D11Device_CreatePixelShader(device, red_ps_code, sizeof(red_ps_code), NULL, &ps))
        || FAILED(hr = ID3D11Device_CreateInputLayout(device, quad_layout_desc, 1, quad_vs_code,
                                                      sizeof(quad_vs_code), &layout)))
        goto failed;

    ID3D11DeviceContext_IASetInputLayout(context, layout);
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST);
    ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &vb, &stride, &offset);
    ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
    ID3D11DeviceContext_HSSetShader(context, hs, NULL, 0);
    ID3D11DeviceContext_HSSetConstantBuffers(context, 0, 1, &cb);
    ID3D11DeviceContext_DSSetShader(context, ds, NULL, 0);
    ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);
    ret = check_index_draws(device, context, "tessellation-index", 4);
    ID3D11DeviceContext_HSSetShader(context, NULL, NULL, 0);
    ID3D11DeviceContext_DSSetShader(context, NULL, NULL, 0);
    goto done;

failed:
    printf(PREFIX "tessellation-index: setup failed, %#lx\n", (unsigned long)hr);
done:
    if (layout)
        ID3D11InputLayout_Release(layout);
    if (ps)
        ID3D11PixelShader_Release(ps);
    if (ds)
        ID3D11DomainShader_Release(ds);
    if (hs)
        ID3D11HullShader_Release(hs);
    if (vs)
        ID3D11VertexShader_Release(vs);
    if (cb)
        ID3D11Buffer_Release(cb);
    if (vb)
        ID3D11Buffer_Release(vb);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return ret;
}

static int check_release_after_draw(ID3D11Device *device, ID3D11DeviceContext *context)
{
    /* stream output of COLOR, for the second geometry shader */
    static const D3D11_SO_DECLARATION_ENTRY so_color_decl[] = {
        {0, "COLOR", 0, 0, 4, 0},
    };
    /* Five points for vs_code, which reads POSITION, COLOR and COLOR1. */
    static const float points[5][12] = {
        {-0.5f, -0.5f, 0.5f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f},
        {0.5f, -0.5f, 0.5f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f},
        {-0.5f, 0.5f, 0.5f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f},
        {0.5f, 0.5f, 0.5f, 1.0f, 1.0f, 1.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, 0.5f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f},
    };
    D3D11_VIEWPORT vp = {0.0f, 0.0f, BIAS_SIZE, BIAS_SIZE, 0.0f, 1.0f};
    D3D11_BUFFER_DESC buffer_desc = {0};
    D3D11_SUBRESOURCE_DATA data = {0};
    ID3D11GeometryShader *gs_position = NULL, *gs_color = NULL;
    ID3D11Buffer *vb = NULL, *so = NULL;
    ID3D11InputLayout *layout = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    ID3D11VertexShader *vs = NULL;
    ID3D11Texture2D *color = NULL;
    UINT stride = sizeof(points[0]), so_stride = 16, offset = 0;
    struct tracker tracker;
    HRESULT hr;

    hr = ID3D11Device_SetPrivateDataInterface(device, &tracker_key, tracker_init(&tracker));
    if (!tracker_hand_over(&tracker, hr))
    {
        printf(PREFIX "release-after-draw: SetPrivateDataInterface %#lx, tracker references %ld\n",
               (unsigned long)hr, tracker.refcount);
        return 3;
    }
    buffer_desc.Usage = D3D11_USAGE_DEFAULT;
    buffer_desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    buffer_desc.ByteWidth = sizeof(points);
    data.pSysMem = points;
    if (FAILED(hr = ID3D11Device_CreateBuffer(device, &buffer_desc, &data, &vb)))
        goto failed;
    buffer_desc.BindFlags = D3D11_BIND_STREAM_OUTPUT;
    buffer_desc.ByteWidth = 64 * so_stride;
    if (FAILED(hr = ID3D11Device_CreateBuffer(device, &buffer_desc, NULL, &so))
        || FAILED(hr = ID3D11Device_CreateVertexShader(device, vs_code, sizeof(vs_code), NULL, &vs))
        || FAILED(hr = ID3D11Device_CreateInputLayout(device, layout_desc, 3, vs_code, sizeof(vs_code), &layout))
        || FAILED(hr = ID3D11Device_CreateGeometryShaderWithStreamOutput(
                      device, vs_code, sizeof(vs_code), so_decl, 1, &so_stride, 1, D3D11_SO_NO_RASTERIZED_STREAM,
                      NULL, &gs_position))
        || FAILED(hr = ID3D11Device_CreateGeometryShaderWithStreamOutput(
                      device, vs_code, sizeof(vs_code), so_color_decl, 1, &so_stride, 1,
                      D3D11_SO_NO_RASTERIZED_STREAM, NULL, &gs_color))
        || FAILED(hr = create_bias_texture(device, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET, FALSE,
                                           &color))
        || FAILED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)color, NULL, &rtv)))
        goto failed;

    ID3D11DeviceContext_OMSetRenderTargets(context, 1, &rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(context, 1, &vp);
    ID3D11DeviceContext_IASetInputLayout(context, layout);
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &vb, &stride, &offset);
    ID3D11DeviceContext_SOSetTargets(context, 1, &so, &offset);
    ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
    ID3D11DeviceContext_GSSetShader(context, gs_position, NULL, 0);

    /* The draw and the release, in the order of the program the crash was
       found with. */
    ID3D11DeviceContext_GSSetShader(context, NULL, NULL, 0);
    ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(context, layout);
    ID3D11DeviceContext_Draw(context, 5, 0);
    ID3D11DeviceContext_Flush(context);
    ID3D11DeviceContext_ClearState(context);

    ID3D11RenderTargetView_Release(rtv);
    ID3D11Texture2D_Release(color);
    ID3D11GeometryShader_Release(gs_color);
    ID3D11GeometryShader_Release(gs_position);
    ID3D11InputLayout_Release(layout);
    ID3D11VertexShader_Release(vs);
    ID3D11Buffer_Release(so);
    ID3D11Buffer_Release(vb);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);

    printf(PREFIX "release-after-draw: device %s by its release\n", tracker.destroyed ? "destroyed" : "kept");
    if (!tracker.destroyed)
    {
        fail_now("release-after-draw");
        return 1;
    }
    printf(PREFIX "release-after-draw check ok\n");
    return 0;

failed:
    printf(PREFIX "release-after-draw: setup failed, %#lx\n", (unsigned long)hr);
    if (rtv)
        ID3D11RenderTargetView_Release(rtv);
    if (color)
        ID3D11Texture2D_Release(color);
    if (gs_color)
        ID3D11GeometryShader_Release(gs_color);
    if (gs_position)
        ID3D11GeometryShader_Release(gs_position);
    if (layout)
        ID3D11InputLayout_Release(layout);
    if (vs)
        ID3D11VertexShader_Release(vs);
    if (so)
        ID3D11Buffer_Release(so);
    if (vb)
        ID3D11Buffer_Release(vb);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return 3;
}

#define SHADER_WORDS 256

struct chunk
{
    const DWORD *words;
    UINT count;
};

#define CHUNK(a) {a, ARRAYSIZE(a)}

/* build_container: the DXBC container of the count chunks in out, of
   SHADER_WORDS words, with its checksum. The last chunk is the shader
   chunk, whose size and length are set from its word count. Returns the
   container's size, 0 when it does not fit. */
static UINT build_container(DWORD *out, const struct chunk *chunks, UINT count)
{
    UINT size = 32 + 4 * count, i;
    DWORD *shader;

    if (count > 4)
        return 0;
    memset(out, 0, 32);
    memcpy(out, "DXBC", 4);
    out[5] = 1;
    out[7] = count;
    for (i = 0; i < count; i++)
    {
        if (size + 4 * chunks[i].count > SHADER_WORDS * sizeof(*out))
            return 0;
        out[8 + i] = size;
        memcpy((BYTE *)out + size, chunks[i].words, 4 * chunks[i].count);
        size += 4 * chunks[i].count;
    }
    shader = (DWORD *)((BYTE *)out + out[8 + count - 1]);
    shader[1] = 4 * (chunks[count - 1].count - 2);
    shader[3] = chunks[count - 1].count - 2;
    out[6] = size;
    set_dxbc_checksum(out, size);
    return size;
}

/* build_shader: build_container of an input signature, an output signature
   and a shader chunk */
static UINT build_shader(DWORD *out, struct chunk isgn, struct chunk osgn, struct chunk shdr)
{
    const struct chunk chunks[] = {isgn, osgn, shdr};

    return build_container(out, chunks, ARRAYSIZE(chunks));
}

static HRESULT create_gs(ID3D11Device *device, struct chunk isgn, struct chunk osgn, struct chunk shdr,
                         ID3D11GeometryShader **gs)
{
    DWORD code[SHADER_WORDS];
    UINT size = build_shader(code, isgn, osgn, shdr);

    return size ? ID3D11Device_CreateGeometryShader(device, code, size, NULL, gs) : E_INVALIDARG;
}

/* draw_pixel: clear the target to 0, draw count vertices and return the
   pixel at x, y in *pixel, or FALSE when the readback fails */
static BOOL draw_pixel(ID3D11DeviceContext *context, ID3D11RenderTargetView *rtv, ID3D11Texture2D *color,
                       ID3D11Texture2D *staging, UINT count, UINT x, UINT y, UINT *pixel)
{
    static const float zero[4];
    D3D11_MAPPED_SUBRESOURCE map;

    ID3D11DeviceContext_ClearRenderTargetView(context, rtv, zero);
    ID3D11DeviceContext_Draw(context, count, 0);
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)color);
    if (FAILED(ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map)))
        return FALSE;
    *pixel = ((const UINT *)((const BYTE *)map.pData + y * map.RowPitch))[x];
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
    return TRUE;
}

/* draw_slices: clear both slices of the target to 0, draw count vertices
   and return the pixel at x, y of slice 0 and of slice 1, or FALSE when the
   readback fails */
static BOOL draw_slices(ID3D11DeviceContext *context, ID3D11RenderTargetView *rtv, ID3D11Texture2D *color,
                        ID3D11Texture2D *staging, UINT count, UINT x, UINT y, UINT *pixels)
{
    static const float zero[4];
    D3D11_MAPPED_SUBRESOURCE map;
    UINT slice;

    ID3D11DeviceContext_ClearRenderTargetView(context, rtv, zero);
    ID3D11DeviceContext_Draw(context, count, 0);
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)color);
    for (slice = 0; slice < 2; slice++)
    {
        if (FAILED(ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, slice, D3D11_MAP_READ, 0, &map)))
            return FALSE;
        pixels[slice] = ((const UINT *)((const BYTE *)map.pData + y * map.RowPitch))[x];
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, slice);
    }
    return TRUE;
}

static HRESULT create_slices(ID3D11Device *device, ID3D11Texture2D **color, ID3D11Texture2D **staging,
                             ID3D11RenderTargetView **rtv)
{
    D3D11_TEXTURE2D_DESC desc = {0};
    HRESULT hr;

    desc.Width = BIAS_SIZE;
    desc.Height = BIAS_SIZE;
    desc.MipLevels = 1;
    desc.ArraySize = 2;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, color)))
        return hr;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, staging)))
        return hr;
    return ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)*color, NULL, rtv);
}

/* Red with any alpha, as red_ps_code and color_vs_shdr give it */
#define IS_RED(pixel) (((pixel) & 0x00ffffff) == 0x0000ff)

enum pass_through_result
{
    /* the vertex shader's red, as a pass-through draws it */
    DRAWS_RED,
    /* nothing at the pixel read back */
    DRAWS_NOTHING,
    /* the position's color: no red, about 0.5 green */
    DRAWS_POSITION,
};

static int check_pass_through(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const struct
    {
        const char *what;
        struct chunk isgn, shdr;
        /* through clip_vs_shdr instead of color_vs_shdr */
        BOOL clip;
        enum pass_through_result result;
    } variants[] = {
        {"passes its triangle through", CHUNK(color_in_isgn), CHUNK(pass_gs_shdr), FALSE, DRAWS_RED},
        {"emits the vertices in another order", CHUNK(color_in_isgn), CHUNK(order_gs_shdr), FALSE, DRAWS_NOTHING},
        {"writes the outputs for its first vertex only", CHUNK(color_in_isgn), CHUNK(first_gs_shdr), FALSE,
         DRAWS_NOTHING},
        {"emits two vertices", CHUNK(color_in_isgn), CHUNK(part_gs_shdr), FALSE, DRAWS_NOTHING},
        {"emits points", CHUNK(color_in_isgn), CHUNK(points_gs_shdr), FALSE, DRAWS_NOTHING},
        {"moves a constant to the position", CHUNK(color_in_isgn), CHUNK(constant_gs_shdr), FALSE, DRAWS_NOTHING},
        {"swaps x and y", CHUNK(color_in_isgn), CHUNK(swizzle_gs_shdr), FALSE, DRAWS_NOTHING},
        {"negates x", CHUNK(color_in_isgn), CHUNK(negate_gs_shdr), FALSE, DRAWS_NOTHING},
        {"saturates the position", CHUNK(color_in_isgn), CHUNK(saturate_gs_shdr), FALSE, DRAWS_NOTHING},
        {"moves the position to COLOR", CHUNK(color_in_isgn), CHUNK(register_gs_shdr), FALSE, DRAWS_POSITION},
        /* The vertex shader's clip distance of -1 clips everything; D3D clips
           by the geometry shader's output, which has none */
        {"drops the vertex shader's SV_ClipDistance", CHUNK(clip_in_isgn), CHUNK(pass_gs_shdr), TRUE, DRAWS_RED},
    };
    /* Tessellation factors of 1: the patch becomes the two triangles of its
       quad. */
    static const float factors[8] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    /* A triangle strip over the left half of the target; the patch of four
       control points of a quad around the centre, 0 and 1 along the
       bottom, 2 and 3 along the top. */
    static const float half_quad[] = {
        -1.0f, -1.0f, 0.5f, -1.0f, 1.0f, 0.5f, 0.0f, -1.0f, 0.5f, 0.0f, 1.0f, 0.5f,
    };
    static const float patch[] = {
        -0.5f, -0.5f, 0.5f, 0.5f, -0.5f, 0.5f, -0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f,
    };
    D3D11_VIEWPORT vp = {0.0f, 0.0f, BIAS_SIZE, BIAS_SIZE, 0.0f, 1.0f};
    D3D11_BUFFER_DESC buffer_desc = {0};
    D3D11_SUBRESOURCE_DATA data = {0};
    D3D11_RASTERIZER_DESC rs_desc = {0};
    ID3D11GeometryShader *gs[ARRAYSIZE(variants)] = {0}, *tess_gs = NULL, *layer_gs = NULL;
    ID3D11Buffer *quad_vb = NULL, *patch_vb = NULL, *cb = NULL;
    ID3D11Texture2D *color = NULL, *staging = NULL, *slices = NULL, *slices_staging = NULL;
    ID3D11VertexShader *color_vs = NULL, *clip_vs = NULL, *vs = NULL;
    ID3D11PixelShader *color_ps = NULL, *ps = NULL;
    ID3D11RasterizerState *no_cull = NULL;
    ID3D11InputLayout *layout = NULL;
    ID3D11RenderTargetView *rtv = NULL, *slices_rtv = NULL;
    ID3D11HullShader *hs = NULL;
    ID3D11DomainShader *ds = NULL, *layer_ds = NULL;
    UINT stride = 3 * sizeof(float), offset = 0, pixel, pixels[2], size, i;
    const struct chunk layer_ds_chunks[] = {
        {QUAD_DS_ISGN, QUAD_DS_ISGN_WORDS}, {QUAD_DS_PCSG, QUAD_DS_PCSG_WORDS}, CHUNK(layer_out_osgn),
        CHUNK(layer_ds_shex),
    };
    DWORD code[SHADER_WORDS];
    int ok = 1, ret = 3;
    HRESULT hr;

    buffer_desc.Usage = D3D11_USAGE_DEFAULT;
    buffer_desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    buffer_desc.ByteWidth = sizeof(half_quad);
    data.pSysMem = half_quad;
    if (FAILED(hr = ID3D11Device_CreateBuffer(device, &buffer_desc, &data, &quad_vb)))
        goto done;
    buffer_desc.ByteWidth = sizeof(patch);
    data.pSysMem = patch;
    if (FAILED(hr = ID3D11Device_CreateBuffer(device, &buffer_desc, &data, &patch_vb)))
        goto done;
    buffer_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    buffer_desc.ByteWidth = sizeof(factors);
    data.pSysMem = factors;
    if (FAILED(hr = ID3D11Device_CreateBuffer(device, &buffer_desc, &data, &cb)))
        goto done;
    hr = E_INVALIDARG;
    if (!(size = build_shader(code, (struct chunk)CHUNK(position_vs_isgn), (struct chunk)CHUNK(color_out_osgn),
                              (struct chunk)CHUNK(color_vs_shdr)))
        || FAILED(hr = ID3D11Device_CreateVertexShader(device, code, size, NULL, &color_vs)))
        goto done;
    hr = E_INVALIDARG;
    if (!(size = build_shader(code, (struct chunk)CHUNK(position_vs_isgn), (struct chunk)CHUNK(clip_out_osgn),
                              (struct chunk)CHUNK(clip_vs_shdr)))
        || FAILED(hr = ID3D11Device_CreateVertexShader(device, code, size, NULL, &clip_vs)))
        goto done;
    hr = E_INVALIDARG;
    if (!(size = build_container(code, layer_ds_chunks, ARRAYSIZE(layer_ds_chunks)))
        || FAILED(hr = ID3D11Device_CreateDomainShader(device, code, size, NULL, &layer_ds)))
        goto done;
    hr = E_INVALIDARG;
    if (!(size = build_shader(code, (struct chunk)CHUNK(color_ps_isgn), (struct chunk)CHUNK(target_ps_osgn),
                              (struct chunk)CHUNK(color_ps_shdr)))
        || FAILED(hr = ID3D11Device_CreatePixelShader(device, code, size, NULL, &color_ps)))
        goto done;
    for (i = 0; i < ARRAYSIZE(variants); i++)
        if (FAILED(hr = create_gs(device, variants[i].isgn, (struct chunk)CHUNK(color_out_osgn), variants[i].shdr,
                                  &gs[i])))
            goto done;
    rs_desc.FillMode = D3D11_FILL_SOLID;
    rs_desc.CullMode = D3D11_CULL_NONE;
    rs_desc.DepthClipEnable = TRUE;
    if (FAILED(hr = create_gs(device, (struct chunk)CHUNK(position_in_isgn), (struct chunk)CHUNK(position_out_osgn),
                              (struct chunk)CHUNK(position_pass_gs_shdr), &tess_gs))
        || FAILED(hr = create_gs(device, (struct chunk)CHUNK(layer_gs_isgn), (struct chunk)CHUNK(layer_gs_osgn),
                                 (struct chunk)CHUNK(layer_pass_gs_shdr), &layer_gs))
        || FAILED(hr = create_slices(device, &slices, &slices_staging, &slices_rtv))
        || FAILED(hr = ID3D11Device_CreateVertexShader(device, quad_vs_code, sizeof(quad_vs_code), NULL, &vs))
        || FAILED(hr = ID3D11Device_CreateHullShader(device, quad_hs_code, sizeof(quad_hs_code), NULL, &hs))
        || FAILED(hr = ID3D11Device_CreateDomainShader(device, quad_ds_code, sizeof(quad_ds_code), NULL, &ds))
        || FAILED(hr = ID3D11Device_CreatePixelShader(device, red_ps_code, sizeof(red_ps_code), NULL, &ps))
        || FAILED(hr = ID3D11Device_CreateInputLayout(device, quad_layout_desc, 1, quad_vs_code,
                                                      sizeof(quad_vs_code), &layout))
        || FAILED(hr = ID3D11Device_CreateRasterizerState(device, &rs_desc, &no_cull))
        || FAILED(hr = create_bias_texture(device, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET, FALSE,
                                           &color))
        || FAILED(hr = create_bias_texture(device, DXGI_FORMAT_R8G8B8A8_UNORM, 0, TRUE, &staging))
        || FAILED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)color, NULL, &rtv)))
        goto done;

    ID3D11DeviceContext_OMSetRenderTargets(context, 1, &rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(context, 1, &vp);
    ID3D11DeviceContext_IASetInputLayout(context, layout);
    hr = E_FAIL;

    /* Tessellation with and without the pass-through geometry shader, which
       DXMT draws only when it takes the shader as a pass-through. */
    ID3D11DeviceContext_RSSetState(context, no_cull);
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_4_CONTROL_POINT_PATCHLIST);
    ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &patch_vb, &stride, &offset);
    ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
    ID3D11DeviceContext_HSSetShader(context, hs, NULL, 0);
    ID3D11DeviceContext_HSSetConstantBuffers(context, 0, 1, &cb);
    ID3D11DeviceContext_DSSetShader(context, ds, NULL, 0);
    ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);
    if (!draw_pixel(context, rtv, color, staging, 4, BIAS_SIZE / 2, BIAS_SIZE / 2, &pixel))
        goto done;
    printf(PREFIX "pass-through: tessellation without a geometry shader: pixel %#x %s\n", pixel,
           IS_RED(pixel) ? "ok" : "FAILED");
    ok &= IS_RED(pixel);
    ID3D11DeviceContext_GSSetShader(context, tess_gs, NULL, 0);
    if (!draw_pixel(context, rtv, color, staging, 4, BIAS_SIZE / 2, BIAS_SIZE / 2, &pixel))
        goto done;
    printf(PREFIX "pass-through: tessellation through a geometry shader that passes its triangles through: "
                  "pixel %#x %s\n", pixel, IS_RED(pixel) ? "ok" : "FAILED");
    ok &= IS_RED(pixel);
    /* The same through layer_pass_gs, with the domain shader that writes a
       LAYER of 1, into a target of two slices: only slice 1 is drawn. */
    ID3D11DeviceContext_OMSetRenderTargets(context, 1, &slices_rtv, NULL);
    ID3D11DeviceContext_DSSetShader(context, layer_ds, NULL, 0);
    ID3D11DeviceContext_GSSetShader(context, layer_gs, NULL, 0);
    if (!draw_slices(context, slices_rtv, slices, slices_staging, 4, BIAS_SIZE / 2, BIAS_SIZE / 2, pixels))
        goto done;
    printf(PREFIX "pass-through: tessellation through layer_pass_gs, LAYER 1: slice 0 %#x, slice 1 %#x %s\n",
           pixels[0], pixels[1], !pixels[0] && IS_RED(pixels[1]) ? "ok" : "FAILED");
    ok &= !pixels[0] && IS_RED(pixels[1]);
    ID3D11DeviceContext_OMSetRenderTargets(context, 1, &rtv, NULL);
    ID3D11DeviceContext_HSSetShader(context, NULL, NULL, 0);
    ID3D11DeviceContext_DSSetShader(context, NULL, NULL, 0);
    ID3D11DeviceContext_RSSetState(context, NULL);

    /* The half quad through each geometry shader with the default rasterizer
       state, which culls the triangles turned away, read back at the centre
       of the left half's top half. */
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &quad_vb, &stride, &offset);
    ID3D11DeviceContext_PSSetShader(context, color_ps, NULL, 0);
    for (i = 0; i < ARRAYSIZE(variants); i++)
    {
        int right;

        ID3D11DeviceContext_VSSetShader(context, variants[i].clip ? clip_vs : color_vs, NULL, 0);
        ID3D11DeviceContext_GSSetShader(context, gs[i], NULL, 0);
        if (!draw_pixel(context, rtv, color, staging, 4, BIAS_SIZE / 4, BIAS_SIZE / 4, &pixel))
            goto done;
        if (variants[i].result == DRAWS_RED)
            right = IS_RED(pixel);
        else if (variants[i].result == DRAWS_POSITION)
            right = !(pixel & 0xff) && ((pixel >> 8) & 0xff) >= 0x40;
        else
            right = !(pixel & 0x00ffffff);
        printf(PREFIX "pass-through: a geometry shader that %s: pixel %#x %s\n", variants[i].what, pixel,
               right ? "ok" : "FAILED");
        ok &= right;
    }
    ID3D11DeviceContext_GSSetShader(context, NULL, NULL, 0);

    printf(PREFIX "pass-through check %s\n", ok ? "ok" : "FAILED");
    ret = ok ? 0 : 1;

done:
    if (ret == 3)
        printf(PREFIX "pass-through: setup or readback failed, %#lx\n", (unsigned long)hr);
    ID3D11DeviceContext_ClearState(context);
    if (slices_rtv)
        ID3D11RenderTargetView_Release(slices_rtv);
    if (slices_staging)
        ID3D11Texture2D_Release(slices_staging);
    if (slices)
        ID3D11Texture2D_Release(slices);
    if (rtv)
        ID3D11RenderTargetView_Release(rtv);
    if (staging)
        ID3D11Texture2D_Release(staging);
    if (color)
        ID3D11Texture2D_Release(color);
    if (no_cull)
        ID3D11RasterizerState_Release(no_cull);
    if (layout)
        ID3D11InputLayout_Release(layout);
    if (ps)
        ID3D11PixelShader_Release(ps);
    if (layer_ds)
        ID3D11DomainShader_Release(layer_ds);
    if (ds)
        ID3D11DomainShader_Release(ds);
    if (hs)
        ID3D11HullShader_Release(hs);
    if (vs)
        ID3D11VertexShader_Release(vs);
    if (layer_gs)
        ID3D11GeometryShader_Release(layer_gs);
    if (tess_gs)
        ID3D11GeometryShader_Release(tess_gs);
    for (i = 0; i < ARRAYSIZE(gs); i++)
        if (gs[i])
            ID3D11GeometryShader_Release(gs[i]);
    if (color_ps)
        ID3D11PixelShader_Release(color_ps);
    if (clip_vs)
        ID3D11VertexShader_Release(clip_vs);
    if (color_vs)
        ID3D11VertexShader_Release(color_vs);
    if (cb)
        ID3D11Buffer_Release(cb);
    if (patch_vb)
        ID3D11Buffer_Release(patch_vb);
    if (quad_vb)
        ID3D11Buffer_Release(quad_vb);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return ret;
}

/* The steps of the dispatch the shared-flush and flush-wait cases hide a write
   behind, for each of the texels: 13 ms on an M5 Max, longer on a GPU with
   fewer cores */
#define FLUSH_STEPS 1000000
/* How often a write is repeated whose reader may have come after it by
   chance, and a Flush whose thread may have been held up until the work had
   ended */
#define FLUSH_ATTEMPTS 10

/* One of the two devices: spun is what the long dispatch writes, copied a
   copy of it, and shared this device's side of the shared texture. */
struct flush_side
{
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    ID3D11Texture2D *spun, *copied, *shared, *staging;
    ID3D11UnorderedAccessView *spun_uav, *shared_uav;
    ID3D11ShaderResourceView *spun_srv, *copied_srv;
    ID3D11RenderTargetView *shared_rtv;
    ID3D11Buffer *constants;
    ID3D11ComputeShader *spin, *store;
    ID3D11VertexShader *cover;
    ID3D11PixelShader *load;
    ID3D11Query *query;
};

static HRESULT create_flush_side(struct flush_side *side)
{
    static const UINT binds = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    static const D3D11_QUERY_DESC query_desc = {D3D11_QUERY_EVENT, 0};
    D3D11_BUFFER_DESC buffer_desc = {0};
    ID3D11Device *device = side->device;
    HRESULT hr;

    buffer_desc.ByteWidth = 32;
    buffer_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(hr = ID3D11Device_CreateBuffer(device, &buffer_desc, NULL, &side->constants))
        || FAILED(hr = ID3D11Device_CreateQuery(device, &query_desc, &side->query))
        || FAILED(hr = ID3D11Device_CreateComputeShader(device, spin_cs_code, sizeof(spin_cs_code), NULL, &side->spin))
        || FAILED(hr = ID3D11Device_CreateComputeShader(device, store_cs_code, sizeof(store_cs_code), NULL,
                                                        &side->store))
        || FAILED(hr = ID3D11Device_CreateVertexShader(device, cover_vs_code, sizeof(cover_vs_code), NULL,
                                                       &side->cover))
        || FAILED(hr = ID3D11Device_CreatePixelShader(device, load_ps_code, sizeof(load_ps_code), NULL, &side->load))
        || FAILED(hr = create_bias_texture(device, DXGI_FORMAT_R8G8B8A8_UNORM, binds, FALSE, &side->spun))
        || FAILED(hr = create_bias_texture(device, DXGI_FORMAT_R8G8B8A8_UNORM, binds, FALSE, &side->copied))
        || FAILED(hr = create_bias_texture(device, DXGI_FORMAT_R8G8B8A8_UNORM, 0, TRUE, &side->staging))
        || FAILED(hr = ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)side->spun, NULL,
                                                              &side->spun_uav))
        || FAILED(hr = ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)side->spun, NULL,
                                                             &side->spun_srv))
        || FAILED(hr = ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)side->copied, NULL,
                                                             &side->copied_srv))
        || FAILED(hr = ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)side->shared, NULL,
                                                              &side->shared_uav)))
        return hr;
    return ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)side->shared, NULL, &side->shared_rtv);
}

static void release_flush_side(struct flush_side *side)
{
    IUnknown *const objects[] = {
        (IUnknown *)side->query, (IUnknown *)side->load, (IUnknown *)side->cover, (IUnknown *)side->store,
        (IUnknown *)side->spin, (IUnknown *)side->constants, (IUnknown *)side->shared_rtv,
        (IUnknown *)side->copied_srv, (IUnknown *)side->spun_srv, (IUnknown *)side->shared_uav,
        (IUnknown *)side->spun_uav, (IUnknown *)side->staging, (IUnknown *)side->shared, (IUnknown *)side->copied,
        (IUnknown *)side->spun, (IUnknown *)side->context, (IUnknown *)side->device,
    };
    UINT i;

    for (i = 0; i < ARRAYSIZE(objects); i++)
        if (objects[i])
            IUnknown_Release(objects[i]);
}

/* spin: fill the side's spun texture with an R8G8B8A8 pixel after steps for
   each texel */
static void spin(struct flush_side *side, UINT pixel, UINT steps)
{
    ID3D11DeviceContext *context = side->context;
    ID3D11UnorderedAccessView *no_uav = NULL;
    union
    {
        float color[4];
        UINT words[8];
    } constants = {{(pixel & 0xff) / 255.0f, ((pixel >> 8) & 0xff) / 255.0f, ((pixel >> 16) & 0xff) / 255.0f,
                    (pixel >> 24) / 255.0f}};

    constants.words[4] = steps;
    ID3D11DeviceContext_UpdateSubresource(context, (ID3D11Resource *)side->constants, 0, NULL, &constants, 0, 0);
    ID3D11DeviceContext_CSSetConstantBuffers(context, 0, 1, &side->constants);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &side->spun_uav, NULL);
    ID3D11DeviceContext_CSSetShader(context, side->spin, NULL, 0);
    ID3D11DeviceContext_Dispatch(context, BIAS_SIZE / 8, BIAS_SIZE / 8, 1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &no_uav, NULL);
}

enum flush_write
{
    WRITE_COPY,
    WRITE_DRAW,
    WRITE_DISPATCH,
    WRITE_LIST,
    WRITE_SUBMITTED,
    WRITE_COUNT,
};
static const char *const flush_writes[] = {
    "a copy", "a draw", "a dispatch", "a command list", "a copy submitted before the Flush",
};

/* write_shared: write what spun holds to the shared texture */
static HRESULT write_shared(struct flush_side *side, enum flush_write how)
{
    static const D3D11_VIEWPORT vp = {0.0f, 0.0f, BIAS_SIZE, BIAS_SIZE, 0.0f, 1.0f};
    ID3D11DeviceContext *context = side->context, *deferred;
    ID3D11CommandList *list;
    HRESULT hr;

    switch (how)
    {
    case WRITE_DRAW:
        ID3D11DeviceContext_RSSetViewports(context, 1, &vp);
        ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(context, side->cover, NULL, 0);
        ID3D11DeviceContext_PSSetShader(context, side->load, NULL, 0);
        ID3D11DeviceContext_PSSetShaderResources(context, 0, 1, &side->spun_srv);
        ID3D11DeviceContext_OMSetRenderTargets(context, 1, &side->shared_rtv, NULL);
        ID3D11DeviceContext_Draw(context, 3, 0);
        ID3D11DeviceContext_ClearState(context);
        return S_OK;
    case WRITE_DISPATCH:
        /* The copy puts the long dispatch and this one in passes of their
           own: behind a single one the reader mostly comes last by chance */
        ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)side->copied, (ID3D11Resource *)side->spun);
        ID3D11DeviceContext_CSSetShader(context, side->store, NULL, 0);
        ID3D11DeviceContext_CSSetShaderResources(context, 0, 1, &side->copied_srv);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &side->shared_uav, NULL);
        ID3D11DeviceContext_Dispatch(context, BIAS_SIZE / 8, BIAS_SIZE / 8, 1);
        ID3D11DeviceContext_ClearState(context);
        return S_OK;
    case WRITE_LIST:
        if (FAILED(hr = ID3D11Device_CreateDeferredContext(side->device, 0, &deferred)))
            return hr;
        ID3D11DeviceContext_CopyResource(deferred, (ID3D11Resource *)side->shared, (ID3D11Resource *)side->spun);
        hr = ID3D11DeviceContext_FinishCommandList(deferred, FALSE, &list);
        ID3D11DeviceContext_Release(deferred);
        if (FAILED(hr))
            return hr;
        ID3D11DeviceContext_ExecuteCommandList(context, list, FALSE);
        ID3D11CommandList_Release(list);
        return S_OK;
    default:
        ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)side->shared, (ID3D11Resource *)side->spun);
        return S_OK;
    }
}

/* count_shared: the texels of the shared texture that hold the pixel, in a
   copy the side makes now, or 0 when the Map fails */
static UINT count_shared(struct flush_side *side, UINT pixel)
{
    ID3D11Resource *staging = (ID3D11Resource *)side->staging;
    D3D11_MAPPED_SUBRESOURCE map;
    UINT x, y, count = 0;

    ID3D11DeviceContext_CopyResource(side->context, staging, (ID3D11Resource *)side->shared);
    if (FAILED(ID3D11DeviceContext_Map(side->context, staging, 0, D3D11_MAP_READ, 0, &map)))
        return 0;
    for (y = 0; y < BIAS_SIZE; y++)
        for (x = 0; x < BIAS_SIZE; x++)
            count += ((const UINT *)((const BYTE *)map.pData + y * map.RowPitch))[x] == pixel;
    ID3D11DeviceContext_Unmap(side->context, staging, 0);
    return count;
}

/* flush_running: end the side's query, Flush, set *ms to the time the Flush
   took and return whether the work before it was still running then */
static BOOL flush_running(struct flush_side *side, BOOL submit, double *ms)
{
    LARGE_INTEGER frequency, start, end;

    ID3D11DeviceContext_End(side->context, (ID3D11Asynchronous *)side->query);
    /* Asking for the query's data submits the work and leaves none to Flush */
    if (submit)
        ID3D11DeviceContext_GetData(side->context, (ID3D11Asynchronous *)side->query, NULL, 0, 0);
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    ID3D11DeviceContext_Flush(side->context);
    QueryPerformanceCounter(&end);
    *ms = (end.QuadPart - start.QuadPart) * 1000.0 / frequency.QuadPart;
    return ID3D11DeviceContext_GetData(side->context, (ID3D11Asynchronous *)side->query, NULL, 0,
                                       D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_FALSE;
}

/* wait_fence: make the side's context wait for a fence that it signals after
   the work so far */
static HRESULT wait_fence(struct flush_side *side)
{
    ID3D11DeviceContext4 *context = NULL;
    ID3D11Device5 *device = NULL;
    ID3D11Fence *fence = NULL;
    HRESULT hr;

    if (SUCCEEDED(hr = ID3D11Device_QueryInterface(side->device, &IID_ID3D11Device5, (void **)&device))
        && SUCCEEDED(hr = ID3D11DeviceContext_QueryInterface(side->context, &IID_ID3D11DeviceContext4,
                                                             (void **)&context))
        && SUCCEEDED(hr = ID3D11Device5_CreateFence(device, 0, D3D11_FENCE_FLAG_NONE, &IID_ID3D11Fence,
                                                    (void **)&fence))
        && SUCCEEDED(hr = ID3D11DeviceContext4_Signal(context, fence, 1)))
        hr = ID3D11DeviceContext4_Wait(context, fence, 1);
    if (fence)
        ID3D11Fence_Release(fence);
    if (context)
        ID3D11DeviceContext4_Release(context);
    if (device)
        ID3D11Device5_Release(device);
    return hr;
}

/* create_flush_sides: the creator, with the device and context of the run,
   shares a texture, and the opener, with a device of its own, opens it */
static HRESULT create_flush_sides(ID3D11Device *device, ID3D11DeviceContext *context, struct flush_side *creator,
                                  struct flush_side *opener)
{
    D3D11_TEXTURE2D_DESC desc = {0};
    IDXGIResource *resource = NULL;
    HANDLE handle;
    HRESULT hr;

    creator->device = device;
    creator->context = context;
    desc.Width = BIAS_SIZE;
    desc.Height = BIAS_SIZE;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
    if (SUCCEEDED(hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION,
                                         &opener->device, NULL, &opener->context))
        && SUCCEEDED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &creator->shared))
        && SUCCEEDED(hr = ID3D11Texture2D_QueryInterface(creator->shared, &IID_IDXGIResource, (void **)&resource))
        && SUCCEEDED(hr = IDXGIResource_GetSharedHandle(resource, &handle))
        && SUCCEEDED(hr = ID3D11Device_OpenSharedResource(opener->device, handle, &IID_ID3D11Texture2D,
                                                          (void **)&opener->shared))
        && SUCCEEDED(hr = create_flush_side(creator)))
        hr = create_flush_side(opener);
    if (resource)
        IDXGIResource_Release(resource);
    return hr;
}

/* write_and_read: write the shared texture on one side, Flush and read it on
   both, print the result with the label and clear *ok when a texel is old */
static HRESULT write_and_read(struct flush_side *writer, struct flush_side *reader, enum flush_write how, UINT *pixel,
                              const char *label, int *ok)
{
    UINT count = 0, own = 0, i;
    BOOL running;
    int right = 1;
    double ms = 0;
    HRESULT hr;

    /* The first round has no long dispatch: both devices have made what the
       write needs after it. A round whose Flush leaves no work running shows
       all there is to see, one that leaves some may have been in order by
       chance. */
    for (i = 0; i <= FLUSH_ATTEMPTS && right; i++)
    {
        ++*pixel;
        spin(writer, *pixel, i ? FLUSH_STEPS : 1);
        if (FAILED(hr = write_shared(writer, how)))
            return hr;
        running = flush_running(writer, how == WRITE_SUBMITTED, &ms);
        count = count_shared(reader, *pixel);
        own = count_shared(writer, *pixel);
        right = count == BIAS_SIZE * BIAS_SIZE && own == count;
        if (i && !running)
            break;
    }
    printf(PREFIX "%s: the other reads %u texels of %u, itself %u, Flush %.3f ms %s\n", label, count,
           BIAS_SIZE * BIAS_SIZE, own, ms, right ? "ok" : "FAILED");
    *ok &= right;
    return S_OK;
}

static int check_shared_flush(ID3D11Device *device, ID3D11DeviceContext *context)
{
    struct flush_side creator = {0}, opener = {0};
    UINT pixel = 0xff906010, direction, how, fence, i;
    BOOL running = FALSE;
    int ok = 1, ret = 3;
    char label[128];
    double ms;
    HRESULT hr;

    if (FAILED(hr = create_flush_sides(device, context, &creator, &opener)))
        goto done;

    for (direction = 0; direction < 2; direction++)
        for (how = 0; how < WRITE_COUNT; how++)
        {
            snprintf(label, sizeof(label), "shared-flush: %s by the device that %s the texture", flush_writes[how],
                     direction ? "opened" : "created");
            if (FAILED(hr = write_and_read(direction ? &opener : &creator, direction ? &creator : &opener, how, &pixel,
                                           label, &ok)))
                goto done;
        }

    /* Without a write of the shared texture the Flush has nothing to wait
       for, also when the work reads the texture, and after a wait for a fence
       that is not reached it must not wait for a write either. The long
       dispatch keeps the fence from being reached before the Flush, which
       may wait for that dispatch. A second one before the write runs on. */
    for (fence = 0; fence < 2; fence++)
    {
        for (i = 0, running = FALSE; i < FLUSH_ATTEMPTS && !running; i++)
        {
            spin(&creator, pixel, FLUSH_STEPS);
            if (fence)
            {
                if (FAILED(hr = wait_fence(&creator)))
                    goto done;
                spin(&creator, pixel, FLUSH_STEPS);
                write_shared(&creator, WRITE_COPY);
            }
            else
                ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)creator.staging,
                                                 (ID3D11Resource *)creator.shared);
            running = flush_running(&creator, FALSE, &ms);
            count_shared(&creator, pixel);
        }
        printf(PREFIX "shared-flush: %s the Flush took %.3f ms, its work was %s then %s\n",
               fence ? "with a write after a wait for a fence" : "without a write", ms, running ? "running" : "done",
               running ? "ok" : "FAILED");
        ok &= running;
    }

    printf(PREFIX "shared-flush check %s\n", ok ? "ok" : "FAILED");
    ret = ok ? 0 : 1;

done:
    if (ret == 3)
        printf(PREFIX "shared-flush: setup failed, %#lx\n", (unsigned long)hr);
    release_flush_side(&opener);
    release_flush_side(&creator);
    return ret;
}

/* A second thread that calls the context every millisecond until stop */
struct context_caller
{
    ID3D11DeviceContext *context;
    HANDLE called;
    volatile LONG stop;
    UINT calls;
    double longest;
};

static DWORD WINAPI call_context(void *arg)
{
    struct context_caller *caller = arg;
    LARGE_INTEGER frequency, start, end;
    D3D11_VIEWPORT viewport;
    double ms;

    QueryPerformanceFrequency(&frequency);
    while (!caller->stop)
    {
        UINT count = 1;

        QueryPerformanceCounter(&start);
        ID3D11DeviceContext_RSGetViewports(caller->context, &count, &viewport);
        QueryPerformanceCounter(&end);
        ms = (end.QuadPart - start.QuadPart) * 1000.0 / frequency.QuadPart;
        if (ms > caller->longest)
            caller->longest = ms;
        caller->calls++;
        SetEvent(caller->called);
        Sleep(1);
    }
    return 0;
}

static int check_flush_wait(ID3D11Device *device, ID3D11DeviceContext *context)
{
    struct flush_side creator = {0}, opener = {0};
    ID3D11Multithread *multithread = NULL;
    struct context_caller caller = {0};
    UINT pixel = 0xff906010, i;
    BOOL running = FALSE, waited;
    int callable = 0, ok = 1, ret = 3;
    HANDLE thread;
    double ms = 0;
    HRESULT hr;

    if (FAILED(hr = create_flush_sides(device, context, &creator, &opener)))
        goto done;

    /* The fence is reached once the texture could be read behind the Wait */
    if (FAILED(hr = wait_fence(&creator)))
        goto done;
    count_shared(&creator, pixel);
    if (FAILED(hr = write_and_read(&creator, &opener, WRITE_COPY, &pixel,
                                   "flush-wait: a copy after a wait for a fence that is signaled", &ok)))
        goto done;

    /* The write is behind a dispatch of its own, so that the Flush finds it
       running, and submitted before the longer one */
    for (i = 0; i < FLUSH_ATTEMPTS && !running; i++)
    {
        spin(&creator, ++pixel, FLUSH_STEPS / 4);
        write_shared(&creator, WRITE_COPY);
        ID3D11DeviceContext_End(context, (ID3D11Asynchronous *)creator.query);
        ID3D11DeviceContext_GetData(context, (ID3D11Asynchronous *)creator.query, NULL, 0, 0);
        spin(&creator, pixel, FLUSH_STEPS);
        running = flush_running(&creator, FALSE, &ms);
        count_shared(&creator, pixel);
    }
    printf(PREFIX "flush-wait: with work submitted after the write the Flush took %.3f ms, that work was %s then %s\n",
           ms, running ? "running" : "done", running ? "ok" : "FAILED");
    ok &= running;

    /* Repeated, since the machine can hold the thread up too */
    if (FAILED(hr = ID3D11DeviceContext_QueryInterface(context, &IID_ID3D11Multithread, (void **)&multithread)))
        goto done;
    ID3D11Multithread_SetMultithreadProtected(multithread, TRUE);
    caller.context = context;
    if (!(caller.called = CreateEventW(NULL, FALSE, FALSE, NULL)))
    {
        hr = E_FAIL;
        goto done;
    }
    for (i = 0; i < FLUSH_ATTEMPTS && !callable; i++)
    {
        spin(&creator, ++pixel, FLUSH_STEPS);
        write_shared(&creator, WRITE_COPY);
        caller.stop = 0;
        caller.calls = 0;
        caller.longest = 0;
        ResetEvent(caller.called);
        if (!(thread = CreateThread(NULL, 0, call_context, &caller, 0, NULL)))
        {
            hr = E_FAIL;
            goto done;
        }
        WaitForSingleObject(caller.called, INFINITE);
        waited = !flush_running(&creator, FALSE, &ms);
        caller.stop = 1;
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
        callable = waited && caller.calls > 2 && caller.longest < ms / 2;
    }
    printf(PREFIX "flush-wait: during a Flush of %.3f ms another thread called the context %u times, for %.3f ms at "
                  "most %s\n", ms, caller.calls, caller.longest, callable ? "ok" : "FAILED");
    ok &= callable;

    printf(PREFIX "flush-wait check %s\n", ok ? "ok" : "FAILED");
    ret = ok ? 0 : 1;

done:
    if (ret == 3)
        printf(PREFIX "flush-wait: setup failed, %#lx\n", (unsigned long)hr);
    if (caller.called)
        CloseHandle(caller.called);
    if (multithread)
        ID3D11Multithread_Release(multithread);
    release_flush_side(&opener);
    release_flush_side(&creator);
    return ret;
}

/* How long swap-chain-detach waits for the copy after its present, within
   the time limits of bundle-wine.sh's runs */
#define PRESENT_WAIT_MS 2000

static int check_swap_chain_detach(ID3D11Device *device, ID3D11DeviceContext *context)
{
    ID3D11Texture2D *texture = NULL, *staging = NULL;
    DXGI_SWAP_CHAIN_DESC desc = {0};
    IDXGISwapChain *swap_chain = NULL;
    D3D11_MAPPED_SUBRESOURCE map;
    DWORD start;
    IDXGIDevice *dxgi_device = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIFactory *factory = NULL;
    void (*hold)(IUnknown *) = NULL;
    HMODULE module;
    HWND window;
    HRESULT hr = E_FAIL;
    int ret = 3;

    if ((module = LoadLibraryA("dxmthold-" ARCH ".dll")))
        hold = (void (*)(IUnknown *))GetProcAddress(module, "hold");
    window = CreateWindowA("static", "dxmt swap-chain-detach", WS_POPUP, 0, 0, BIAS_SIZE, BIAS_SIZE, NULL, NULL,
                           NULL, NULL);
    if (!hold || !window)
    {
        printf(PREFIX "swap-chain-detach: dxmthold-" ARCH ".dll %s, window %p\n", hold ? "loaded" : "not loaded",
               (void *)window);
        goto done;
    }
    desc.BufferDesc.Width = BIAS_SIZE;
    desc.BufferDesc.Height = BIAS_SIZE;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 1;
    desc.OutputWindow = window;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    if (FAILED(hr = ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi_device))
        || FAILED(hr = IDXGIDevice_GetAdapter(dxgi_device, &adapter))
        || FAILED(hr = IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory, (void **)&factory))
        || FAILED(hr = IDXGIFactory_CreateSwapChain(factory, (IUnknown *)device, &desc, &swap_chain))
        || FAILED(hr = create_bias_texture(device, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE, FALSE,
                                           &texture))
        || FAILED(hr = create_bias_texture(device, DXGI_FORMAT_R8G8B8A8_UNORM, 0, TRUE, &staging))
        || FAILED(hr = IDXGISwapChain_Present(swap_chain, 0, 0)))
    {
        printf(PREFIX "swap-chain-detach: setup failed, %#lx\n", (unsigned long)hr);
        goto done;
    }
    /* A process that exits while one of its threads is inside a Metal or
       Objective-C call can be killed at exit (athei/mach9#234), before the
       DLL detach this case checks. So wait until DXMT's queue is done with
       the present: copy a texture into a staging texture after it and map
       that for reading. The map succeeds once DXMT's finish thread has
       finished the copy's command buffer, after its calls for that command
       buffer and for every one before it, the present's among them. */
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)texture);
    ID3D11DeviceContext_Flush(context);
    start = GetTickCount();
    while ((hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ,
                                         D3D11_MAP_FLAG_DO_NOT_WAIT, &map))
           == DXGI_ERROR_WAS_STILL_DRAWING)
    {
        if (GetTickCount() - start > PRESENT_WAIT_MS)
        {
            printf(PREFIX "swap-chain-detach: the copy after the present did not finish within %u ms\n",
                   PRESENT_WAIT_MS);
            ret = 1;
            goto done;
        }
        Sleep(1);
    }
    if (FAILED(hr))
    {
        printf(PREFIX "swap-chain-detach: Map of the staging texture failed, %#lx\n", (unsigned long)hr);
        goto done;
    }
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
    /* The DLL's reference is then the swap chain's only one, and the DLL
       releases it in its DLL_PROCESS_DETACH at process exit. */
    hold((IUnknown *)swap_chain);
    printf(PREFIX "swap-chain-detach: the swap chain is left to the DLL detach at process exit\n");
    fflush(stdout);
    ret = 0;

done:
    if (staging)
        ID3D11Texture2D_Release(staging);
    if (texture)
        ID3D11Texture2D_Release(texture);
    if (swap_chain)
        IDXGISwapChain_Release(swap_chain);
    if (factory)
        IDXGIFactory_Release(factory);
    if (adapter)
        IDXGIAdapter_Release(adapter);
    if (dxgi_device)
        IDXGIDevice_Release(dxgi_device);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return ret;
}

static int check_factory7(ID3D11Device *device, ID3D11DeviceContext *context)
{
    HRESULT hr, hr_register, hr_unregister;
    IDXGIFactory7 *factory7 = NULL;
    IDXGIFactory1 *factory;
    DWORD cookie = 0;
    HANDLE event;

    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    if (FAILED(hr = CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory)))
    {
        printf(PREFIX "factory7: CreateDXGIFactory1 failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    hr = IDXGIFactory1_QueryInterface(factory, &IID_IDXGIFactory7, (void **)&factory7);
    printf(PREFIX "factory7: QueryInterface %#lx\n", (unsigned long)hr);
    if (FAILED(hr))
    {
        printf(PREFIX "factory7 check FAILED\n");
        IDXGIFactory1_Release(factory);
        return 1;
    }
    /* Through the two methods IDXGIFactory7 adds to IDXGIFactory6. Their
       results are printed, not checked. */
    event = CreateEventA(NULL, FALSE, FALSE, NULL);
    hr_register = IDXGIFactory7_RegisterAdaptersChangedEvent(factory7, event, &cookie);
    hr_unregister = IDXGIFactory7_UnregisterAdaptersChangedEvent(factory7, cookie);
    printf(PREFIX "factory7: RegisterAdaptersChangedEvent %#lx, UnregisterAdaptersChangedEvent %#lx\n",
           (unsigned long)hr_register, (unsigned long)hr_unregister);
    printf(PREFIX "factory7 check ok\n");

    if (event)
        CloseHandle(event);
    IDXGIFactory7_Release(factory7);
    IDXGIFactory1_Release(factory);
    return 0;
}

/* Two cubes of a cube array view, two mips each, one texel per face. cs_5_0:

   TextureCubeArray<float4> cubes;
   SamplerState point_sampler;
   RWByteAddressBuffer seen;

   [numthreads(6, 2, 2)]
   void main(uint3 id : SV_DispatchThreadID)
   {
       float3 axis = id.x / 2 == uint3(0, 1, 2);
       float3 direction = id.x % 2 ? -axis : axis;
       seen.Store(4 * (12 * id.z + 6 * id.y + id.x),
                  uint(255 * cubes.SampleLevel(point_sampler, float4(direction, id.y), id.z).r + 0.5));
   }
*/
static const DWORD cube_cs_code[] = {
    0x43425844, 0x4c21f144, 0xd777f9a4, 0xa022140b, 0x5e95a1ff, 0x00000001, 0x0000043c, 0x00000005,
    0x00000034, 0x0000011c, 0x0000012c, 0x0000013c, 0x000003a0, 0x46454452, 0x000000e0, 0x00000000,
    0x00000000, 0x00000003, 0x0000003c, 0x43530500, 0x00000100, 0x000000b5, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x0000009c, 0x00000003,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000000, 0x000000aa, 0x00000002,
    0x00000005, 0x0000000a, 0xffffffff, 0x00000000, 0x00000001, 0x0000000c, 0x000000b0, 0x00000008,
    0x00000006, 0x00000001, 0x00000000, 0x00000000, 0x00000001, 0x00000000, 0x6e696f70, 0x61735f74,
    0x656c706d, 0x75630072, 0x00736562, 0x6e656573, 0x63694d00, 0x6f736f72, 0x28207466, 0x48202952,
    0x204c534c, 0x64616853, 0x43207265, 0x69706d6f, 0x2072656c, 0x312e3031, 0xababab00, 0x4e475349,
    0x00000008, 0x00000000, 0x00000008, 0x4e47534f, 0x00000008, 0x00000000, 0x00000008, 0x58454853,
    0x0000025c, 0x00050050, 0x00000097, 0x0100086a, 0x0300005a, 0x00106000, 0x00000000, 0x04005058,
    0x00107000, 0x00000000, 0x00005555, 0x0300009d, 0x0011e000, 0x00000000, 0x0200005f, 0x00020072,
    0x02000068, 0x00000002, 0x0400009b, 0x00000006, 0x00000002, 0x00000002, 0x06000055, 0x00100012,
    0x00000000, 0x0002000a, 0x00004001, 0x00000001, 0x0a000020, 0x00100072, 0x00000000, 0x00100006,
    0x00000000, 0x00004002, 0x00000000, 0x00000001, 0x00000002, 0x00000000, 0x0a000001, 0x00100072,
    0x00000001, 0x00100246, 0x00000000, 0x00004002, 0x3f800000, 0x3f800000, 0x3f800000, 0x00000000,
    0x0f000037, 0x00100072, 0x00000000, 0x00100246, 0x00000000, 0x00004002, 0xbf800000, 0xbf800000,
    0xbf800000, 0x00000000, 0x00004002, 0x80000000, 0x80000000, 0x80000000, 0x00000000, 0x06000001,
    0x00100082, 0x00000000, 0x0002000a, 0x00004001, 0x00000001, 0x09000037, 0x00100072, 0x00000000,
    0x00100ff6, 0x00000000, 0x00100246, 0x00000000, 0x00100246, 0x00000001, 0x04000056, 0x00100032,
    0x00000001, 0x00020596, 0x05000036, 0x00100082, 0x00000000, 0x0010000a, 0x00000001, 0x8d000048,
    0x80000282, 0x00155543, 0x00100012, 0x00000000, 0x00100e46, 0x00000000, 0x00107e46, 0x00000000,
    0x00106000, 0x00000000, 0x0010001a, 0x00000001, 0x09000032, 0x00100012, 0x00000000, 0x0010000a,
    0x00000000, 0x00004001, 0x437f0000, 0x00004001, 0x3f000000, 0x0500001c, 0x00100012, 0x00000000,
    0x0010000a, 0x00000000, 0x0a000026, 0x0000d000, 0x00100062, 0x00000000, 0x000209a6, 0x00004002,
    0x00000000, 0x0000000c, 0x00000006, 0x00000000, 0x0700001e, 0x00100022, 0x00000000, 0x0010002a,
    0x00000000, 0x0010001a, 0x00000000, 0x0600001e, 0x00100022, 0x00000000, 0x0010001a, 0x00000000,
    0x0002000a, 0x07000029, 0x00100022, 0x00000000, 0x0010001a, 0x00000000, 0x00004001, 0x00000002,
    0x070000a6, 0x0011e012, 0x00000000, 0x0010001a, 0x00000000, 0x0010000a, 0x00000000, 0x0100003e,
    0x54415453, 0x00000094, 0x00000011, 0x00000002, 0x00000000, 0x00000001, 0x00000001, 0x00000005,
    0x00000003, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000002, 0x00000002,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001,
};

#define CUBE_SIZE 512
#define CUBE_FACES 6
#define CUBE_SEEN (2 * 2 * CUBE_FACES)

/* cube_value: the byte that fills one subresource, another one for each. */
static UINT cube_value(UINT layer, UINT mip, UINT mips)
{
    return layer * mips + mip + 1;
}

/* check_cube_copy: copy every subresource of the texture to a staging
   texture and return how many do not hold their value, or -1 when a call
   fails. */
static int check_cube_copy(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11Texture2D *texture)
{
    UINT layer, mip, x, y, size, want, wrong;
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11Texture2D *staging;
    D3D11_TEXTURE2D_DESC desc;
    int bad = 0;

    ID3D11Texture2D_GetDesc(texture, &desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    if (FAILED(ID3D11Device_CreateTexture2D(device, &desc, NULL, &staging)))
        return -1;
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)texture);
    for (layer = 0; layer < desc.ArraySize && bad >= 0; layer++)
        for (mip = 0; mip < desc.MipLevels; mip++)
        {
            if (FAILED(ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, layer * desc.MipLevels + mip,
                                               D3D11_MAP_READ, 0, &map)))
            {
                bad = -1;
                break;
            }
            size = CUBE_SIZE >> mip;
            want = 0x01010101 * cube_value(layer, mip, desc.MipLevels);
            for (y = 0, wrong = 0; y < size; y++)
                for (x = 0; x < size; x++)
                    wrong += ((const UINT *)((const BYTE *)map.pData + y * map.RowPitch))[x] != want;
            ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, layer * desc.MipLevels + mip);
            if (wrong)
                printf(PREFIX "cube-layers: layer %u mip %u: %u texels wrong\n", layer, mip, wrong);
            bad += wrong != 0;
        }
    ID3D11Texture2D_Release(staging);
    return bad;
}

/* check_cube_view: sample the centre of every face of a cube array view
   that starts at the layer first and return how many do not have their
   layer's value, or -1 when a call fails. The compute shader and its output
   buffer are bound. */
static int check_cube_view(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11Texture2D *texture, UINT first,
                           ID3D11Buffer *seen, ID3D11Buffer *staging)
{
    D3D11_SHADER_RESOURCE_VIEW_DESC desc = {0};
    ID3D11ShaderResourceView *srv;
    D3D11_TEXTURE2D_DESC texture_desc;
    D3D11_MAPPED_SUBRESOURCE map;
    UINT layer, mip, got, want;
    int bad = 0;

    ID3D11Texture2D_GetDesc(texture, &texture_desc);
    desc.Format = texture_desc.Format;
    desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBEARRAY;
    desc.TextureCubeArray.MipLevels = texture_desc.MipLevels;
    desc.TextureCubeArray.First2DArrayFace = first;
    desc.TextureCubeArray.NumCubes = texture_desc.ArraySize / CUBE_FACES;
    if (FAILED(ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)texture, &desc, &srv)))
        return -1;
    ID3D11DeviceContext_CSSetShaderResources(context, 0, 1, &srv);
    ID3D11DeviceContext_Dispatch(context, 1, 1, 1);
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)seen);
    ID3D11ShaderResourceView_Release(srv);
    if (FAILED(ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map)))
        return -1;
    for (mip = 0; mip < texture_desc.MipLevels; mip++)
        for (layer = 0; layer < desc.TextureCubeArray.NumCubes * CUBE_FACES; layer++)
        {
            got = ((const UINT *)map.pData)[2 * CUBE_FACES * mip + layer];
            want = cube_value(first + layer, mip, texture_desc.MipLevels);
            if (got == want)
                continue;
            printf(PREFIX "cube-layers: view from layer %u: layer %u mip %u is %u, not %u\n", first, first + layer,
                   mip, got, want);
            bad++;
        }
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
    return bad;
}

/* create_cubes: a cube texture whose subresources each hold their value. */
static HRESULT create_cubes(ID3D11Device *device, UINT layers, UINT mips, ID3D11Texture2D **texture)
{
    D3D11_SUBRESOURCE_DATA initial[14 * 2];
    D3D11_TEXTURE2D_DESC desc = {0};
    UINT layer, mip, size;
    BYTE *texels, *next;
    HRESULT hr;

    if (!(texels = malloc(layers * mips * CUBE_SIZE * CUBE_SIZE * sizeof(UINT))))
        return E_OUTOFMEMORY;
    for (layer = 0, next = texels; layer < layers; layer++)
        for (mip = 0; mip < mips; mip++)
        {
            size = CUBE_SIZE >> mip;
            memset(next, cube_value(layer, mip, mips), size * size * sizeof(UINT));
            initial[layer * mips + mip].pSysMem = next;
            initial[layer * mips + mip].SysMemPitch = size * sizeof(UINT);
            initial[layer * mips + mip].SysMemSlicePitch = 0;
            next += size * size * sizeof(UINT);
        }
    desc.Width = CUBE_SIZE;
    desc.Height = CUBE_SIZE;
    desc.MipLevels = mips;
    desc.ArraySize = layers;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
    hr = ID3D11Device_CreateTexture2D(device, &desc, initial, texture);
    free(texels);
    return hr;
}

static int check_cube_layers(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const UINT counts[] = {8, 9, 11, 13, 14};
    ID3D11Buffer *seen = NULL, *seen_staging = NULL;
    D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = {0};
    D3D11_SAMPLER_DESC sampler_desc = {0};
    D3D11_TEXTURE2D_DESC oblong = {0};
    ID3D11UnorderedAccessView *uav = NULL;
    ID3D11SamplerState *sampler = NULL;
    ID3D11ComputeShader *cs = NULL;
    D3D11_BUFFER_DESC desc = {0};
    ID3D11Texture2D *texture;
    UINT i, mips, rest;
    int copy = 0, front = 0, back = 0, bad;
    HRESULT hr;

    desc.ByteWidth = CUBE_SEEN * sizeof(UINT);
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    hr = ID3D11Device_CreateBuffer(device, &desc, NULL, &seen);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateBuffer(device, &desc, NULL, &seen_staging);
    uav_desc.Format = DXGI_FORMAT_R32_TYPELESS;
    uav_desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    uav_desc.Buffer.NumElements = CUBE_SEEN;
    uav_desc.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)seen, &uav_desc, &uav);
    sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sampler_desc.AddressU = sampler_desc.AddressV = sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateSamplerState(device, &sampler_desc, &sampler);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateComputeShader(device, cube_cs_code, sizeof(cube_cs_code), NULL, &cs);
    if (FAILED(hr))
    {
        printf(PREFIX "cube-layers: setup failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    ID3D11DeviceContext_CSSetShader(context, cs, NULL, 0);
    ID3D11DeviceContext_CSSetSamplers(context, 0, 1, &sampler);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &uav, NULL);

    for (i = 0; i < 2 * ARRAYSIZE(counts) && !copy && !front && !back; i++)
    {
        mips = 1 + i % 2;
        rest = counts[i / 2] % CUBE_FACES;
        if (FAILED(hr = create_cubes(device, counts[i / 2], mips, &texture)))
        {
            printf(PREFIX "cube-layers: CreateTexture2D failed for %u layers, %#lx\n", counts[i / 2],
                   (unsigned long)hr);
            copy = -1;
            break;
        }
        copy = check_cube_copy(device, context, texture);
        /* Metal aborts on a view of layers the texture lacks, which would hide
           the values above. */
        if (!copy)
        {
            front = check_cube_view(device, context, texture, 0, seen, seen_staging);
            back = check_cube_view(device, context, texture, rest, seen, seen_staging);
        }
        printf(PREFIX "cube-layers: %u layers, mips %u: wrong subresources %d, wrong faces %d from layer 0, %d from "
                      "layer %u\n", counts[i / 2], mips, copy, front, back, rest);
        ID3D11Texture2D_Release(texture);
    }
    bad = copy || front || back;
    if (!bad)
    {
        oblong.Width = CUBE_SIZE;
        oblong.Height = CUBE_SIZE / 2;
        oblong.MipLevels = 1;
        oblong.ArraySize = counts[0];
        oblong.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        oblong.SampleDesc.Count = 1;
        oblong.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        oblong.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
        hr = ID3D11Device_CreateTexture2D(device, &oblong, NULL, &texture);
        printf(PREFIX "cube-layers: CreateTexture2D with faces that are not square %#lx\n", (unsigned long)hr);
        if (SUCCEEDED(hr))
            ID3D11Texture2D_Release(texture);
        bad = hr != E_INVALIDARG;
    }
    printf(PREFIX "cube-layers check %s\n", bad ? "FAILED" : "ok");

    ID3D11DeviceContext_ClearState(context);
    ID3D11ComputeShader_Release(cs);
    ID3D11SamplerState_Release(sampler);
    ID3D11UnorderedAccessView_Release(uav);
    ID3D11Buffer_Release(seen_staging);
    ID3D11Buffer_Release(seen);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad;
}

/* bind_query_draw: give a deferred context, which starts without state, the
   draw's state of the immediate one. */
static void bind_query_draw(ID3D11DeviceContext *to, ID3D11RenderTargetView *rtv, ID3D11DeviceContext *from)
{
    UINT stride, offset, count = 1;
    ID3D11InputLayout *layout;
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    ID3D11Buffer *vb;
    D3D11_VIEWPORT vp;

    ID3D11DeviceContext_IAGetInputLayout(from, &layout);
    ID3D11DeviceContext_IAGetVertexBuffers(from, 0, 1, &vb, &stride, &offset);
    ID3D11DeviceContext_VSGetShader(from, &vs, NULL, NULL);
    ID3D11DeviceContext_PSGetShader(from, &ps, NULL, NULL);
    ID3D11DeviceContext_RSGetViewports(from, &count, &vp);
    ID3D11DeviceContext_OMSetRenderTargets(to, 1, &rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(to, 1, &vp);
    ID3D11DeviceContext_IASetInputLayout(to, layout);
    ID3D11DeviceContext_IASetPrimitiveTopology(to, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetVertexBuffers(to, 0, 1, &vb, &stride, &offset);
    ID3D11DeviceContext_VSSetShader(to, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(to, ps, NULL, 0);
    ID3D11InputLayout_Release(layout);
    ID3D11VertexShader_Release(vs);
    ID3D11PixelShader_Release(ps);
    ID3D11Buffer_Release(vb);
}

/* How long query-end waits for one result, within the 5 s bundle-wine.sh gives
   the program. */
#define QUERY_WAIT_MS 2000

/* run_query: a query with the steps B Begin, E End, d a draw over the whole
   target, c a clear, F Flush, and between ( and ) on a deferred context whose
   command list ) executes. Print the result and return whether the query
   completed with what the draws give. */
static BOOL run_query(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11RenderTargetView *rtv,
                      const char *steps, UINT draws, D3D11_QUERY type)
{
    static const float black[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    const BOOL predicate = type == D3D11_QUERY_OCCLUSION_PREDICATE;
    const UINT64 want = predicate ? draws != 0 : draws * BIAS_SIZE * BIAS_SIZE;
    ID3D11DeviceContext *deferred = NULL, *to = context;
    D3D11_QUERY_DESC desc = {type, 0};
    ID3D11CommandList *list;
    ID3D11Query *query;
    ULONGLONG start;
    UINT64 got = 0;
    const char *step;
    HRESULT hr;

    if (FAILED(hr = ID3D11Device_CreateQuery(device, &desc, &query)))
        goto failed;
    for (step = steps; *step; step++)
        switch (*step)
        {
        case 'B': ID3D11DeviceContext_Begin(to, (ID3D11Asynchronous *)query); break;
        case 'E': ID3D11DeviceContext_End(to, (ID3D11Asynchronous *)query); break;
        case 'c': ID3D11DeviceContext_ClearRenderTargetView(to, rtv, black); break;
        case 'F': ID3D11DeviceContext_Flush(to); break;
        case 'd': ID3D11DeviceContext_Draw(to, 3, 0); break;
        case '(':
            if (FAILED(hr = ID3D11Device_CreateDeferredContext(device, 0, &deferred)))
                goto failed;
            to = deferred;
            bind_query_draw(to, rtv, context);
            break;
        case ')':
            if (FAILED(hr = ID3D11DeviceContext_FinishCommandList(deferred, FALSE, &list)))
                goto failed;
            ID3D11DeviceContext_ExecuteCommandList(context, list, TRUE);
            ID3D11CommandList_Release(list);
            ID3D11DeviceContext_Release(deferred);
            to = context;
            break;
        }
    start = GetTickCount64();
    while ((hr = ID3D11DeviceContext_GetData(context, (ID3D11Asynchronous *)query, &got,
                                             predicate ? sizeof(BOOL) : sizeof(got), 0)) == S_FALSE
           && GetTickCount64() - start < QUERY_WAIT_MS)
        Sleep(1);
    ID3D11Query_Release(query);
    printf(PREFIX "query-end: %s %s: %s, %llu, expected %llu\n", steps, predicate ? "predicate" : "count",
           hr == S_OK ? "done" : hr == S_FALSE ? "never done" : "failed", (unsigned long long)got,
           (unsigned long long)want);
    return hr == S_OK && got == want;

failed:
    printf(PREFIX "query-end: %s: setup failed, %#lx\n", steps, (unsigned long)hr);
    return FALSE;
}

#define OPEN_QUERIES 20

/* run_open_queries: two command lists of one deferred context, each with that many queries that begin with a draw
   between them and do not end. The first one counts all draws, the last one its own. */
static BOOL run_open_queries(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11RenderTargetView *rtv, UINT count)
{
    static const D3D11_QUERY_DESC desc = {D3D11_QUERY_OCCLUSION, 0};
    ID3D11Query *queries[OPEN_QUERIES] = {NULL};
    ID3D11DeviceContext *deferred = NULL;
    UINT i, round, wrong = 0;
    ID3D11CommandList *list;
    ULONGLONG start;
    UINT64 got;
    HRESULT hr;

    hr = ID3D11Device_CreateDeferredContext(device, 0, &deferred);
    for (i = 0; SUCCEEDED(hr) && i < count; i++)
        hr = ID3D11Device_CreateQuery(device, &desc, &queries[i]);
    for (round = 0; SUCCEEDED(hr) && round < 2; round++)
    {
        bind_query_draw(deferred, rtv, context);
        for (i = 0; i < count; i++)
        {
            ID3D11DeviceContext_Begin(deferred, (ID3D11Asynchronous *)queries[i]);
            ID3D11DeviceContext_Draw(deferred, 3, 0);
        }
        if (FAILED(hr = ID3D11DeviceContext_FinishCommandList(deferred, FALSE, &list)))
            break;
        ID3D11DeviceContext_ExecuteCommandList(context, list, TRUE);
        ID3D11CommandList_Release(list);
        start = GetTickCount64();
        for (i = 0; i < count; i++)
        {
            got = 0;
            while ((hr = ID3D11DeviceContext_GetData(context, (ID3D11Asynchronous *)queries[i], &got, sizeof(got), 0))
                       == S_FALSE
                   && GetTickCount64() - start < QUERY_WAIT_MS)
                Sleep(1);
            if ((hr != S_OK || got != (count - i) * BIAS_SIZE * BIAS_SIZE) && !wrong++)
                printf(PREFIX "query-end: open query %u of %u in list %u: %#lx, %llu, expected %u\n", i, count, round,
                       (unsigned long)hr, (unsigned long long)got, (count - i) * BIAS_SIZE * BIAS_SIZE);
        }
    }
    if (FAILED(hr))
        printf(PREFIX "query-end: a call with %u open queries failed, %#lx\n", count, (unsigned long)hr);
    printf(PREFIX "query-end: %u open queries in each of two lists: %u wrong\n", count, wrong);
    for (i = 0; i < count; i++)
        if (queries[i])
            ID3D11Query_Release(queries[i]);
    if (deferred)
        ID3D11DeviceContext_Release(deferred);
    return SUCCEEDED(hr) && !wrong;
}

static int check_query_end(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const struct
    {
        const char *steps;
        UINT draws;
    } queries[] = {
        {"BdE", 1}, {"BdFE", 1}, {"BcFE", 0}, {"BcFdFE", 1}, {"BdFdFE", 2}, {"BdFcFE", 1}, {"B(d)FE", 1}, {"BdF(c)E", 1},
        {"(Bd)", 1}, {"(Bdd)", 2},
    };
    static const UINT open[] = {1, 2, OPEN_QUERIES};
    /* A clockwise triangle over the whole target */
    static const float triangle[3][4] = {
        {-1.0f, 1.0f, 0.0f, 1.0f}, {3.0f, 1.0f, 0.0f, 1.0f}, {-1.0f, -3.0f, 0.0f, 1.0f},
    };
    D3D11_VIEWPORT vp = {0.0f, 0.0f, BIAS_SIZE, BIAS_SIZE, 0.0f, 1.0f};
    D3D11_BUFFER_DESC desc = {sizeof(triangle), D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA data = {triangle, 0, 0};
    UINT i, stride = sizeof(triangle[0]), offset = 0;
    ID3D11RenderTargetView *rtv = NULL;
    ID3D11InputLayout *layout = NULL;
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    ID3D11Texture2D *color = NULL;
    ID3D11Buffer *vb = NULL;
    BOOL ok = TRUE;
    HRESULT hr;

    if (FAILED(hr = ID3D11Device_CreateBuffer(device, &desc, &data, &vb))
        || FAILED(hr = ID3D11Device_CreateVertexShader(device, quad_vs_code, sizeof(quad_vs_code), NULL, &vs))
        || FAILED(hr = ID3D11Device_CreateInputLayout(device, quad_layout_desc, 1, quad_vs_code,
                                                      sizeof(quad_vs_code), &layout))
        || FAILED(hr = ID3D11Device_CreatePixelShader(device, red_ps_code, sizeof(red_ps_code), NULL, &ps))
        || FAILED(hr = create_bias_texture(device, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET, FALSE,
                                           &color))
        || FAILED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)color, NULL, &rtv)))
    {
        printf(PREFIX "query-end: setup failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    ID3D11DeviceContext_OMSetRenderTargets(context, 1, &rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(context, 1, &vp);
    ID3D11DeviceContext_IASetInputLayout(context, layout);
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &vb, &stride, &offset);
    ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);

    for (i = 0; i < 2 * ARRAYSIZE(queries) && ok; i++)
        ok = run_query(device, context, rtv, queries[i / 2].steps, queries[i / 2].draws,
                       i % 2 ? D3D11_QUERY_OCCLUSION_PREDICATE : D3D11_QUERY_OCCLUSION);
    for (i = 0; i < ARRAYSIZE(open) && ok; i++)
        ok = run_open_queries(device, context, rtv, open[i]);
    printf(PREFIX "query-end check %s\n", ok ? "ok" : "FAILED");

    ID3D11DeviceContext_ClearState(context);
    ID3D11RenderTargetView_Release(rtv);
    ID3D11Texture2D_Release(color);
    ID3D11PixelShader_Release(ps);
    ID3D11InputLayout_Release(layout);
    ID3D11VertexShader_Release(vs);
    ID3D11Buffer_Release(vb);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return !ok;
}

/* cs_5_0, in whose words at TYPED_*_TYPE create_typed_cs sets the type of
   the buffer's components:

   Buffer<float4> elements;
   RWByteAddressBuffer seen;

   [numthreads(5, 1, 1)]
   void main(uint id : SV_DispatchThreadID)
   {
       uint count;
       elements.GetDimensions(count);
       seen.Store4(32 * id, asuint(elements[id]));
       seen.Store2(32 * id + 16, uint2(asuint(elements[id].z), count));
   }
*/
#define TYPED_DCL_TYPE 8
#define TYPED_LOAD_TYPE 22
#define TYPED_LOAD_Z_TYPE 30
#define TYPED_COUNT_TYPE 38
static const DWORD typed_cs_shex[] = {
    0x58454853, 0, 0x00050050, 0, /* SHEX, cs_5_0 */
    0x0100086a,                   /* dcl_globalFlags refactoringAllowed */
    /* dcl_resource_buffer t0 */
    0x04000858, 0x00107000, 0x00000000, 0x00005555,
    0x0300009d, 0x0011e000, 0x00000000,             /* dcl_uav_raw u0 */
    0x0200005f, 0x00020012,                         /* dcl_input vThreadID.x */
    0x02000068, 0x00000002,                         /* dcl_temps 2 */
    0x0400009b, 0x00000005, 0x00000001, 0x00000001, /* dcl_thread_group 5, 1, 1 */
    /* ld_indexable(buffer) r0.xyzw, vThreadID.xxxx, t0.xyzw */
    0x8800002d, 0x80000042, 0x00155543, 0x001000f2, 0x00000000, 0x00020006, 0x00107e46, 0x00000000,
    /* ld_indexable(buffer) r1.x, vThreadID.xxxx, t0.zxyw */
    0x8800002d, 0x80000042, 0x00155543, 0x00100012, 0x00000001, 0x00020006, 0x00107d26, 0x00000000,
    /* bufinfo_indexable(buffer) r1.y, t0.yxzw */
    0x87000079, 0x80000042, 0x00155543, 0x00100022, 0x00000001, 0x00107e16, 0x00000000,
    /* ishl r1.w, vThreadID.x, l(5) */
    0x06000029, 0x00100082, 0x00000001, 0x0002000a, 0x00004001, 0x00000005,
    /* store_raw u0.xyzw, r1.w, r0.xyzw */
    0x070000a6, 0x0011e0f2, 0x00000000, 0x0010003a, 0x00000001, 0x00100e46, 0x00000000,
    /* iadd r1.w, r1.w, l(16) */
    0x0700001e, 0x00100082, 0x00000001, 0x0010003a, 0x00000001, 0x00004001, 0x00000010,
    /* store_raw u0.xy, r1.w, r1.xyxx */
    0x070000a6, 0x0011e032, 0x00000000, 0x0010003a, 0x00000001, 0x00100046, 0x00000001,
    0x0100003e, /* ret */
};

#define TYPED_ELEMENTS 4
#define TYPED_THREADS 5
#define TYPED_WORDS 40

/* The component types a shader declares: D3D10_SB_RESOURCE_RETURN_TYPE */
enum typed_type
{
    TYPED_SINT = 3,
    TYPED_UINT = 4,
    TYPED_FLOAT = 5,
};

/* What the elements read as: not checked, whole words, or a byte each with
   red in the third, whose alpha is the fourth byte or 1 */
enum typed_values
{
    TYPED_ANY,
    TYPED_RGB32,
    TYPED_RGBA32,
    TYPED_BGRA8,
    TYPED_BGRX8,
};

#define TYPED_FORMAT(name, type) {DXGI_FORMAT_##name, #name, type, TYPED_ANY}

static const struct typed_format
{
    DXGI_FORMAT format;
    const char *name;
    enum typed_type type;
    enum typed_values values;
} typed_formats[] = {
    {DXGI_FORMAT_R32G32B32A32_FLOAT, "R32G32B32A32_FLOAT", TYPED_FLOAT, TYPED_RGBA32},
    {DXGI_FORMAT_R32G32B32_FLOAT, "R32G32B32_FLOAT", TYPED_FLOAT, TYPED_RGB32},
    {DXGI_FORMAT_R32G32B32_UINT, "R32G32B32_UINT", TYPED_UINT, TYPED_RGB32},
    {DXGI_FORMAT_R32G32B32_SINT, "R32G32B32_SINT", TYPED_SINT, TYPED_RGB32},
    {DXGI_FORMAT_B8G8R8A8_UNORM, "B8G8R8A8_UNORM", TYPED_FLOAT, TYPED_BGRA8},
    {DXGI_FORMAT_B8G8R8X8_UNORM, "B8G8R8X8_UNORM", TYPED_FLOAT, TYPED_BGRX8},
    TYPED_FORMAT(R32G32B32A32_UINT, TYPED_UINT),
    TYPED_FORMAT(R32G32B32A32_SINT, TYPED_SINT),
    TYPED_FORMAT(R16G16B16A16_FLOAT, TYPED_FLOAT),
    TYPED_FORMAT(R16G16B16A16_UNORM, TYPED_FLOAT),
    TYPED_FORMAT(R16G16B16A16_UINT, TYPED_UINT),
    TYPED_FORMAT(R16G16B16A16_SNORM, TYPED_FLOAT),
    TYPED_FORMAT(R16G16B16A16_SINT, TYPED_SINT),
    TYPED_FORMAT(R32G32_FLOAT, TYPED_FLOAT),
    TYPED_FORMAT(R32G32_UINT, TYPED_UINT),
    TYPED_FORMAT(R32G32_SINT, TYPED_SINT),
    TYPED_FORMAT(R10G10B10A2_UNORM, TYPED_FLOAT),
    TYPED_FORMAT(R10G10B10A2_UINT, TYPED_UINT),
    TYPED_FORMAT(R11G11B10_FLOAT, TYPED_FLOAT),
    TYPED_FORMAT(R8G8B8A8_UNORM, TYPED_FLOAT),
    TYPED_FORMAT(R8G8B8A8_UNORM_SRGB, TYPED_FLOAT),
    TYPED_FORMAT(R8G8B8A8_UINT, TYPED_UINT),
    TYPED_FORMAT(R8G8B8A8_SNORM, TYPED_FLOAT),
    TYPED_FORMAT(R8G8B8A8_SINT, TYPED_SINT),
    TYPED_FORMAT(R16G16_FLOAT, TYPED_FLOAT),
    TYPED_FORMAT(R16G16_UNORM, TYPED_FLOAT),
    TYPED_FORMAT(R16G16_UINT, TYPED_UINT),
    TYPED_FORMAT(R16G16_SNORM, TYPED_FLOAT),
    TYPED_FORMAT(R16G16_SINT, TYPED_SINT),
    TYPED_FORMAT(R32_FLOAT, TYPED_FLOAT),
    TYPED_FORMAT(R32_UINT, TYPED_UINT),
    TYPED_FORMAT(R32_SINT, TYPED_SINT),
    TYPED_FORMAT(R8G8_UNORM, TYPED_FLOAT),
    TYPED_FORMAT(R8G8_UINT, TYPED_UINT),
    TYPED_FORMAT(R8G8_SNORM, TYPED_FLOAT),
    TYPED_FORMAT(R8G8_SINT, TYPED_SINT),
    TYPED_FORMAT(R16_FLOAT, TYPED_FLOAT),
    TYPED_FORMAT(R16_UNORM, TYPED_FLOAT),
    TYPED_FORMAT(R16_UINT, TYPED_UINT),
    TYPED_FORMAT(R16_SNORM, TYPED_FLOAT),
    TYPED_FORMAT(R16_SINT, TYPED_SINT),
    TYPED_FORMAT(R8_UNORM, TYPED_FLOAT),
    TYPED_FORMAT(R8_UINT, TYPED_UINT),
    TYPED_FORMAT(R8_SNORM, TYPED_FLOAT),
    TYPED_FORMAT(R8_SINT, TYPED_SINT),
    TYPED_FORMAT(A8_UNORM, TYPED_FLOAT),
    TYPED_FORMAT(R9G9B9E5_SHAREDEXP, TYPED_FLOAT),
    TYPED_FORMAT(R8G8_B8G8_UNORM, TYPED_FLOAT),
    TYPED_FORMAT(G8R8_G8B8_UNORM, TYPED_FLOAT),
    TYPED_FORMAT(B5G6R5_UNORM, TYPED_FLOAT),
    TYPED_FORMAT(B5G5R5A1_UNORM, TYPED_FLOAT),
    TYPED_FORMAT(B4G4R4A4_UNORM, TYPED_FLOAT),
    TYPED_FORMAT(B8G8R8A8_UNORM_SRGB, TYPED_FLOAT),
    TYPED_FORMAT(B8G8R8X8_UNORM_SRGB, TYPED_FLOAT),
};

/* typed_word: a word of the buffer the views are of, another one for each and
   a finite float */
static DWORD typed_word(UINT i)
{
    return 0x40008040 | (i + 1) << 16;
}

/* typed_value_ok: whether the shader stored component c of the element at
   index. Past the view it is 0. */
static BOOL typed_value_ok(enum typed_values values, UINT index, UINT c, DWORD got)
{
    static const UINT bytes[] = {2, 1, 0, 3};
    float want, value;

    if (index >= TYPED_ELEMENTS)
        return !got;
    index++; /* the view's first element */
    if (values == TYPED_RGB32)
        return got == typed_word(3 * index + c);
    if (values == TYPED_RGBA32)
        return got == typed_word(4 * index + c);
    want = c == 3 && values == TYPED_BGRX8 ? 1.0f : ((typed_word(index) >> 8 * bytes[c]) & 0xff) / 255.0f;
    memcpy(&value, &got, sizeof(value));
    return value > want - 0.0001f && value < want + 0.0001f;
}

static HRESULT create_typed_cs(ID3D11Device *device, enum typed_type type, ID3D11ComputeShader **cs)
{
    static const DWORD isgn[] = {0x4e475349, 8, 0, 8}, osgn[] = {0x4e47534f, 8, 0, 8};
    struct chunk in = CHUNK(isgn), out = CHUNK(osgn), code = CHUNK(typed_cs_shex);
    DWORD shex[ARRAYSIZE(typed_cs_shex)], container[SHADER_WORDS];
    UINT size;

    memcpy(shex, typed_cs_shex, sizeof(shex));
    shex[TYPED_DCL_TYPE] = type * 0x1111;
    shex[TYPED_LOAD_TYPE] = shex[TYPED_LOAD_Z_TYPE] = shex[TYPED_COUNT_TYPE] = type * 0x44440 | 3;
    code.words = shex;
    if (!(size = build_shader(container, in, out, code)))
        return E_INVALIDARG;
    return ID3D11Device_CreateComputeShader(device, container, size, NULL, cs);
}

/* check_typed_load: run the bound shader on the view and return whether it
   saw the element count and the values the format has, or -1 when the
   readback fails. */
static int check_typed_load(ID3D11DeviceContext *context, const struct typed_format *format,
                            ID3D11ShaderResourceView *srv, ID3D11Buffer *seen, ID3D11Buffer *staging)
{
    /* The alpha of an element past a view of three components is not checked. */
    UINT components = format->values == TYPED_RGB32 || format->values == TYPED_BGRX8 ? 3 : 4, i, c;
    D3D11_MAPPED_SUBRESOURCE map;
    const DWORD *got;
    int ok = 1;

    ID3D11DeviceContext_CSSetShaderResources(context, 0, 1, &srv);
    ID3D11DeviceContext_Dispatch(context, 1, 1, 1);
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)seen);
    if (FAILED(ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map)))
        return -1;
    for (i = 0; i < TYPED_THREADS; i++)
    {
        got = (const DWORD *)map.pData + 8 * i;
        if (got[5] != TYPED_ELEMENTS)
        {
            printf(PREFIX "typed-buffers: %s has %lu elements, not %u\n", format->name, (unsigned long)got[5],
                   TYPED_ELEMENTS);
            ok = 0;
            break;
        }
        if (format->values == TYPED_ANY)
            continue;
        for (c = 0; c < 5; c++)
        {
            /* the load of blue alone after the four components */
            UINT component = c < 4 ? c : 2;

            if (component >= components && !(format->values == TYPED_BGRX8 && i < TYPED_ELEMENTS))
                continue;
            if (typed_value_ok(format->values, i, component, got[c]))
                continue;
            printf(PREFIX "typed-buffers: %s element %u component %u%s is %#lx\n", format->name, i, component,
                   c < 4 ? "" : " alone", (unsigned long)got[c]);
            ok = 0;
        }
    }
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
    return ok;
}

static int check_typed_buffers(ID3D11Device *device, ID3D11DeviceContext *context)
{
    ID3D11Buffer *words = NULL, *seen = NULL, *staging = NULL;
    D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = {0};
    D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {0};
    ID3D11UnorderedAccessView *seen_uav = NULL, *uav;
    ID3D11ComputeShader *cs[TYPED_FLOAT + 1] = {0};
    D3D11_SUBRESOURCE_DATA data = {0};
    ID3D11ShaderResourceView *srv;
    D3D11_BUFFER_DESC desc = {0};
    HRESULT hr, hr_srv, hr_uav;
    DWORD initial[TYPED_WORDS];
    int ok = 1, loaded;
    UINT i, support;

    for (i = 0; i < TYPED_WORDS; i++)
        initial[i] = typed_word(i);
    data.pSysMem = initial;
    desc.ByteWidth = sizeof(initial);
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    hr = ID3D11Device_CreateBuffer(device, &desc, &data, &words);
    desc.ByteWidth = 8 * TYPED_THREADS * sizeof(DWORD);
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateBuffer(device, &desc, NULL, &seen);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateBuffer(device, &desc, NULL, &staging);
    uav_desc.Format = DXGI_FORMAT_R32_TYPELESS;
    uav_desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    uav_desc.Buffer.NumElements = 8 * TYPED_THREADS;
    uav_desc.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)seen, &uav_desc, &seen_uav);
    for (i = TYPED_SINT; i <= TYPED_FLOAT && SUCCEEDED(hr); i++)
        hr = create_typed_cs(device, i, &cs[i]);
    if (FAILED(hr))
    {
        printf(PREFIX "typed-buffers: setup failed, %#lx\n", (unsigned long)hr);
        return 3;
    }

    srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    srv_desc.Buffer.FirstElement = uav_desc.Buffer.FirstElement = 1;
    srv_desc.Buffer.NumElements = uav_desc.Buffer.NumElements = TYPED_ELEMENTS;
    uav_desc.Buffer.Flags = 0;
    for (i = 0; i < ARRAYSIZE(typed_formats); i++)
    {
        const struct typed_format *format = &typed_formats[i];
        BOOL buffer, stores, right;

        if (FAILED(ID3D11Device_CheckFormatSupport(device, format->format, &support)))
            support = 0;
        buffer = !!(support & D3D11_FORMAT_SUPPORT_BUFFER);
        stores = buffer && (support & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW)
                 && format->values != TYPED_BGRA8 && format->values != TYPED_BGRX8;
        srv = NULL;
        uav = NULL;
        srv_desc.Format = uav_desc.Format = format->format;
        hr_srv = ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)words, &srv_desc, &srv);
        hr_uav = ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)words, &uav_desc, &uav);
        right = SUCCEEDED(hr_srv) == buffer && SUCCEEDED(hr_uav) == stores;
        /* The checked formats are the ones Direct3D 11 requires BUFFER for,
           B8G8R8X8_UNORM aside, and it has no unordered access to
           R32G32B32. */
        if (format->values != TYPED_ANY && format->values != TYPED_BGRX8)
            right &= buffer;
        if (format->values == TYPED_RGB32)
            right &= !(support & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW);
        loaded = 1;
        if (srv && buffer)
        {
            ID3D11DeviceContext_CSSetShader(context, cs[format->type], NULL, 0);
            ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &seen_uav, NULL);
            loaded = check_typed_load(context, format, srv, seen, staging);
        }
        if (!right || loaded != 1)
            printf(PREFIX "typed-buffers: %s: support %#x, shader resource view %#lx, unordered access view %#lx, "
                          "load %d\n", format->name, support, (unsigned long)hr_srv, (unsigned long)hr_uav, loaded);
        ok &= right && loaded == 1;
        if (srv)
            ID3D11ShaderResourceView_Release(srv);
        if (uav)
            ID3D11UnorderedAccessView_Release(uav);
    }
    printf(PREFIX "typed-buffers check %s\n", ok ? "ok" : "FAILED");

    ID3D11DeviceContext_ClearState(context);
    for (i = TYPED_SINT; i <= TYPED_FLOAT; i++)
        ID3D11ComputeShader_Release(cs[i]);
    ID3D11UnorderedAccessView_Release(seen_uav);
    ID3D11Buffer_Release(staging);
    ID3D11Buffer_Release(seen);
    ID3D11Buffer_Release(words);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return !ok;
}

#define DEPTH_COPY_WIDTH 61
#define DEPTH_COPY_HEIGHT 35
#define DEPTH_COPY_MIPS 2
#define DEPTH_COPY_LAYERS 2

/* depth_copy_texel: the texel's depth, of 24 bits, and stencil. No two
   neighbours, rows or subresources have the same stencil. */
static void depth_copy_texel(UINT subresource, UINT x, UINT y, UINT *depth, UINT *stencil)
{
    *depth = (x * 131071 + y * 7919 + subresource * 1000003) & 0xffffff;
    *stencil = (x + 67 * y + 29 * subresource + 1) & 0xff;
}

/* check_depth_subresource: write the texels of one subresource of a staging
   texture, or count those that are not as written; -1 when Map fails. */
static int check_depth_subresource(ID3D11DeviceContext *context, ID3D11Texture2D *staging, DXGI_FORMAT format,
                                   UINT subresource, BOOL write)
{
    UINT mip = subresource % DEPTH_COPY_MIPS, x, y, depth, stencil, got_depth, got_stencil;
    D3D11_MAPPED_SUBRESOURCE map;
    int wrong = 0;
    float value;

    if (FAILED(ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, subresource,
                                       write ? D3D11_MAP_WRITE : D3D11_MAP_READ, 0, &map)))
        return -1;
    for (y = 0; y < DEPTH_COPY_HEIGHT >> mip; y++)
        for (x = 0; x < DEPTH_COPY_WIDTH >> mip; x++)
        {
            DWORD *row = (DWORD *)((BYTE *)map.pData + y * map.RowPitch);

            depth_copy_texel(subresource, x, y, &depth, &stencil);
            value = depth / (float)D24_MAX;
            if (format == DXGI_FORMAT_D24_UNORM_S8_UINT)
            {
                if (write)
                    row[x] = depth | stencil << 24;
                got_depth = row[x] & 0xffffff;
                got_stencil = row[x] >> 24;
                wrong += got_depth > depth + 1 || got_depth + 1 < depth || got_stencil != stencil;
            }
            else
            {
                if (write)
                {
                    memcpy(&row[2 * x], &value, sizeof(value));
                    row[2 * x + 1] = stencil;
                }
                wrong += memcmp(&row[2 * x], &value, sizeof(value)) || (row[2 * x + 1] & 0xff) != stencil;
            }
        }
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, subresource);
    return wrong;
}

static int check_depth_copy(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const struct
    {
        DXGI_FORMAT format;
        const char *name;
    } formats[] = {
        {DXGI_FORMAT_D24_UNORM_S8_UINT, "D24_UNORM_S8_UINT"},
        {DXGI_FORMAT_D32_FLOAT_S8X24_UINT, "D32_FLOAT_S8X24_UINT"},
    };
    ID3D11Texture2D *from, *depth, *to;
    D3D11_TEXTURE2D_DESC desc;
    int ok = 1, wrong;
    UINT i, sub;
    HRESULT hr;

    for (i = 0; i < ARRAYSIZE(formats); i++)
    {
        memset(&desc, 0, sizeof(desc));
        desc.Width = DEPTH_COPY_WIDTH;
        desc.Height = DEPTH_COPY_HEIGHT;
        desc.MipLevels = DEPTH_COPY_MIPS;
        desc.ArraySize = DEPTH_COPY_LAYERS;
        desc.Format = formats[i].format;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        from = depth = to = NULL;
        hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &depth);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
        if (SUCCEEDED(hr))
            hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &from);
        if (SUCCEEDED(hr))
            hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &to);
        if (FAILED(hr))
        {
            printf(PREFIX "depth-copy: CreateTexture2D failed for %s, %#lx\n", formats[i].name, (unsigned long)hr);
            return 3;
        }
        for (sub = 0; sub < DEPTH_COPY_MIPS * DEPTH_COPY_LAYERS; sub++)
            if (check_depth_subresource(context, from, formats[i].format, sub, TRUE))
                return 3;
        ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)depth, (ID3D11Resource *)from);
        ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)to, (ID3D11Resource *)depth);
        for (sub = 0; sub < DEPTH_COPY_MIPS * DEPTH_COPY_LAYERS; sub++)
        {
            wrong = check_depth_subresource(context, to, formats[i].format, sub, FALSE);
            printf(PREFIX "depth-copy: %s subresource %u: %d texels wrong\n", formats[i].name, sub, wrong);
            ok &= !wrong;
        }
        ID3D11Texture2D_Release(to);
        ID3D11Texture2D_Release(from);
        ID3D11Texture2D_Release(depth);
    }
    printf(PREFIX "depth-copy check %s\n", ok ? "ok" : "FAILED");
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return !ok;
}

/* create_buffer: a buffer of the size for the usage. */
static HRESULT create_buffer(ID3D11Device *device, UINT size, D3D11_USAGE usage, UINT bind, UINT cpu,
                             ID3D11Buffer **buffer)
{
    D3D11_BUFFER_DESC desc = {0};

    desc.ByteWidth = size;
    desc.Usage = usage;
    desc.BindFlags = bind;
    desc.CPUAccessFlags = cpu;
    return ID3D11Device_CreateBuffer(device, &desc, NULL, buffer);
}

#define DATA_SIZE 16
#define DATA_MIPS 5
#define DATA_LAYERS 64
#define DATA_TEXTURES 40
#define DATA_SUBRESOURCES (DATA_LAYERS * DATA_MIPS)

static int check_initial_data(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static UINT texels[DATA_SUBRESOURCES][DATA_SIZE * DATA_SIZE];
    ID3D11Texture2D *textures[DATA_TEXTURES] = {0}, *staging = NULL;
    D3D11_SUBRESOURCE_DATA initial[DATA_SUBRESOURCES];
    D3D11_TEXTURE2D_DESC desc = {0};
    D3D11_MAPPED_SUBRESOURCE map;
    UINT i, sub, x, y, size, want, wrong, bad = 0;
    HRESULT hr = S_OK;

    desc.Width = desc.Height = DATA_SIZE;
    desc.MipLevels = DATA_MIPS;
    desc.ArraySize = DATA_LAYERS;
    desc.Format = DXGI_FORMAT_R32_UINT;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    for (i = 0; i < DATA_TEXTURES && SUCCEEDED(hr); i++)
    {
        for (sub = 0; sub < DATA_SUBRESOURCES; sub++)
        {
            for (x = 0; x < DATA_SIZE * DATA_SIZE; x++)
                texels[sub][x] = i * DATA_SUBRESOURCES + sub + 1;
            initial[sub].pSysMem = texels[sub];
            initial[sub].SysMemPitch = (DATA_SIZE >> sub % DATA_MIPS) * sizeof(UINT);
            initial[sub].SysMemSlicePitch = 0;
        }
        hr = ID3D11Device_CreateTexture2D(device, &desc, initial, &textures[i]);
    }
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &staging);
    for (i = 0; i < DATA_TEXTURES && SUCCEEDED(hr); i++)
    {
        ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)textures[i]);
        for (sub = 0; sub < DATA_SUBRESOURCES; sub++)
        {
            if (FAILED(hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, sub, D3D11_MAP_READ, 0, &map)))
                break;
            size = DATA_SIZE >> sub % DATA_MIPS;
            want = i * DATA_SUBRESOURCES + sub + 1;
            for (y = 0, wrong = 0; y < size; y++)
                for (x = 0; x < size; x++)
                    wrong += ((const UINT *)((const BYTE *)map.pData + y * map.RowPitch))[x] != want;
            if (wrong && bad < 4)
                printf(PREFIX "initial-data: texture %u subresource %u: %u of %u texels wrong, the first is %#x\n", i,
                       sub, wrong, size * size, *(const UINT *)map.pData);
            bad += wrong != 0;
            ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, sub);
        }
    }
    printf(PREFIX "initial-data: %u of %u subresources without their data, %#lx\n", bad,
           DATA_TEXTURES * DATA_SUBRESOURCES, (unsigned long)hr);
    printf(PREFIX "initial-data check %s\n", bad || FAILED(hr) ? "FAILED" : "ok");

    for (i = 0; i < DATA_TEXTURES; i++)
        if (textures[i])
            ID3D11Texture2D_Release(textures[i]);
    if (staging)
        ID3D11Texture2D_Release(staging);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return FAILED(hr) ? 3 : bad != 0;
}

static int check_view_hazard(ID3D11Device *device, ID3D11DeviceContext *context)
{
    ID3D11ShaderResourceView *plain_srv = NULL, *srv = NULL, *ps_bound = NULL, *cs_bound = NULL;
    ID3D11Texture2D *plain = NULL, *texture = NULL;
    ID3D11UnorderedAccessView *uav = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    D3D11_TEXTURE2D_DESC desc = {0};
    int bad = 1;
    HRESULT hr;

    desc.Width = desc.Height = 16;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &plain);
    desc.BindFlags |= D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS;
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &texture);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)plain, NULL, &plain_srv);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)texture, NULL, &srv);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)texture, NULL, &rtv);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)texture, NULL, &uav);
    if (FAILED(hr))
    {
        printf(PREFIX "view-hazard: setup failed, %#lx\n", (unsigned long)hr);
        return 3;
    }

    ID3D11DeviceContext_PSSetShaderResources(context, 0, 1, &plain_srv);
    ID3D11DeviceContext_PSSetShaderResources(context, 0, 1, &srv);
    ID3D11DeviceContext_OMSetRenderTargets(context, 1, &rtv, NULL);
    ID3D11DeviceContext_PSGetShaderResources(context, 0, 1, &ps_bound);
    ID3D11DeviceContext_ClearState(context);
    ID3D11DeviceContext_CSSetShaderResources(context, 0, 1, &plain_srv);
    ID3D11DeviceContext_CSSetShaderResources(context, 0, 1, &srv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &uav, NULL);
    ID3D11DeviceContext_CSGetShaderResources(context, 0, 1, &cs_bound);
    bad = ps_bound || cs_bound;
    printf(PREFIX "view-hazard: the render target is %sbound to the pixel shader, the unordered access view %sto the "
                  "compute shader\n", ps_bound ? "still " : "not ", cs_bound ? "still " : "not ");
    printf(PREFIX "view-hazard check %s\n", bad ? "FAILED" : "ok");

    ID3D11DeviceContext_ClearState(context);
    if (ps_bound)
        ID3D11ShaderResourceView_Release(ps_bound);
    if (cs_bound)
        ID3D11ShaderResourceView_Release(cs_bound);
    ID3D11UnorderedAccessView_Release(uav);
    ID3D11RenderTargetView_Release(rtv);
    ID3D11ShaderResourceView_Release(srv);
    ID3D11ShaderResourceView_Release(plain_srv);
    ID3D11Texture2D_Release(texture);
    ID3D11Texture2D_Release(plain);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad;
}

#define LIST_ROUNDS 32
#define LIST_SIZE 256
#define LIST_VALUE 0x11111111

/* copy_discarded: fill the dynamic buffer with the value after a DISCARD and
   copy it to the slot of the other buffer. */
static HRESULT copy_discarded(ID3D11DeviceContext *context, ID3D11Buffer *dynamic, ID3D11Buffer *copies, UINT slot,
                              UINT value)
{
    D3D11_BOX box = {0, 0, 0, LIST_SIZE, 1, 1};
    D3D11_MAPPED_SUBRESOURCE map;
    HRESULT hr;
    UINT i;

    if (FAILED(hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)dynamic, 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
        return hr;
    for (i = 0; i < LIST_SIZE / sizeof(UINT); i++)
        ((UINT *)map.pData)[i] = value;
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)dynamic, 0);
    ID3D11DeviceContext_CopySubresourceRegion(context, (ID3D11Resource *)copies, 0, slot * LIST_SIZE, 0, 0,
                                              (ID3D11Resource *)dynamic, 0, &box);
    return S_OK;
}

static int check_list_discard(ID3D11Device *device, ID3D11DeviceContext *context)
{
    ID3D11Buffer *dynamic = NULL, *copies = NULL, *readback = NULL;
    ID3D11DeviceContext *deferred = NULL;
    ID3D11CommandList *list = NULL;
    D3D11_MAPPED_SUBRESOURCE map;
    UINT i, got, want, bad = 0;
    HRESULT hr;

    hr = create_buffer(device, LIST_SIZE, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE,
                       &dynamic);
    if (SUCCEEDED(hr))
        hr = create_buffer(device, (LIST_ROUNDS + 1) * LIST_SIZE, D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0,
                           &copies);
    if (SUCCEEDED(hr))
        hr = create_buffer(device, (LIST_ROUNDS + 1) * LIST_SIZE, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ,
                           &readback);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateDeferredContext(device, 0, &deferred);
    if (SUCCEEDED(hr))
        hr = copy_discarded(deferred, dynamic, copies, LIST_ROUNDS, LIST_VALUE);
    if (SUCCEEDED(hr))
        hr = ID3D11DeviceContext_FinishCommandList(deferred, FALSE, &list);
    for (i = 0; i < LIST_ROUNDS && SUCCEEDED(hr); i++)
    {
        ID3D11DeviceContext_ExecuteCommandList(context, list, FALSE);
        hr = copy_discarded(context, dynamic, copies, i, i + 1);
    }
    if (SUCCEEDED(hr))
    {
        ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)readback, (ID3D11Resource *)copies);
        hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)readback, 0, D3D11_MAP_READ, 0, &map);
    }
    if (FAILED(hr))
    {
        printf(PREFIX "list-discard: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    for (i = 0; i <= LIST_ROUNDS; i++)
    {
        got = ((const UINT *)map.pData)[i * LIST_SIZE / sizeof(UINT)];
        want = i < LIST_ROUNDS ? i + 1 : LIST_VALUE;
        if (got != want && bad < 4)
            printf(PREFIX "list-discard: copy %u has %#x, not %#x\n", i, got, want);
        bad += got != want;
    }
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)readback, 0);
    printf(PREFIX "list-discard: %u of %u copies wrong\n", bad, LIST_ROUNDS + 1);
    printf(PREFIX "list-discard check %s\n", bad ? "FAILED" : "ok");

    ID3D11CommandList_Release(list);
    ID3D11DeviceContext_Release(deferred);
    ID3D11Buffer_Release(readback);
    ID3D11Buffer_Release(copies);
    ID3D11Buffer_Release(dynamic);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

static int check_textures(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const struct
    {
        const char *what;
        UINT dimension, width, height, mips, layers, samples;
        DXGI_FORMAT format;
        D3D11_USAGE usage;
        UINT bind, got_mips; /* the mips of the texture, or 0 where the call has to fail */
    } textures[] = {
        {"4 samples, MipLevels 0", 2, 64, 64, 0, 1, 4, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_DEFAULT,
         D3D11_BIND_RENDER_TARGET, 1},
        {"4 samples, 2 mips", 2, 64, 64, 2, 1, 4, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_DEFAULT,
         D3D11_BIND_RENDER_TARGET, 0},
        {"4 samples of BC1", 2, 64, 64, 1, 1, 4, DXGI_FORMAT_BC1_UNORM, D3D11_USAGE_DEFAULT,
         D3D11_BIND_SHADER_RESOURCE, 0},
        {"1D BC1", 1, 64, 1, 1, 1, 1, DXGI_FORMAT_BC1_UNORM, D3D11_USAGE_DYNAMIC, D3D11_BIND_SHADER_RESOURCE, 0},
        {"dynamic D32_FLOAT", 2, 64, 64, 1, 1, 1, DXGI_FORMAT_D32_FLOAT, D3D11_USAGE_DYNAMIC,
         D3D11_BIND_SHADER_RESOURCE, 0},
        {"8 mips of 64 texels", 2, 64, 64, 8, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_DEFAULT,
         D3D11_BIND_SHADER_RESOURCE, 0},
        {"16385 wide", 2, 16385, 4, 1, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_DEFAULT,
         D3D11_BIND_SHADER_RESOURCE, 0},
        {"2049 layers", 2, 4, 4, 1, 2049, 1, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_USAGE_DEFAULT,
         D3D11_BIND_SHADER_RESOURCE, 0},
        {"dynamic R8G8_B8G8", 2, 64, 64, 1, 1, 1, DXGI_FORMAT_R8G8_B8G8_UNORM, D3D11_USAGE_DYNAMIC,
         D3D11_BIND_SHADER_RESOURCE, 1},
        {"R32G32B32_FLOAT", 2, 64, 64, 1, 1, 1, DXGI_FORMAT_R32G32B32_FLOAT, D3D11_USAGE_DEFAULT,
         D3D11_BIND_SHADER_RESOURCE, 0},
        {"1D R32G32B32_UINT", 1, 64, 1, 1, 1, 1, DXGI_FORMAT_R32G32B32_UINT, D3D11_USAGE_DEFAULT,
         D3D11_BIND_SHADER_RESOURCE, 0},
        {"dynamic R32G32B32_SINT", 2, 64, 64, 1, 1, 1, DXGI_FORMAT_R32G32B32_SINT, D3D11_USAGE_DYNAMIC,
         D3D11_BIND_SHADER_RESOURCE, 0},
        {"staging R32G32B32_FLOAT", 2, 64, 64, 1, 1, 1, DXGI_FORMAT_R32G32B32_FLOAT, D3D11_USAGE_STAGING, 0, 1},
        {"R32G32B32_TYPELESS", 2, 64, 64, 1, 1, 1, DXGI_FORMAT_R32G32B32_TYPELESS, D3D11_USAGE_DEFAULT,
         D3D11_BIND_SHADER_RESOURCE, 1},
    };
    int ok = 1;
    UINT i;

    for (i = 0; i < ARRAYSIZE(textures); i++)
    {
        UINT cpu = textures[i].usage == D3D11_USAGE_DYNAMIC   ? D3D11_CPU_ACCESS_WRITE
                   : textures[i].usage == D3D11_USAGE_STAGING ? D3D11_CPU_ACCESS_READ
                                                              : 0;
        UINT mips = 0;
        HRESULT hr;

        if (textures[i].dimension == 1)
        {
            D3D11_TEXTURE1D_DESC desc = {textures[i].width, textures[i].mips, textures[i].layers, textures[i].format,
                                         textures[i].usage, textures[i].bind, cpu, 0};
            ID3D11Texture1D *texture = NULL;

            hr = ID3D11Device_CreateTexture1D(device, &desc, NULL, &texture);
            if (texture)
            {
                ID3D11Texture1D_GetDesc(texture, &desc);
                mips = desc.MipLevels;
                ID3D11Texture1D_Release(texture);
            }
        }
        else
        {
            D3D11_TEXTURE2D_DESC desc = {textures[i].width, textures[i].height, textures[i].mips, textures[i].layers,
                                         textures[i].format, {textures[i].samples, 0}, textures[i].usage,
                                         textures[i].bind, cpu, 0};
            ID3D11Texture2D *texture = NULL;

            hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &texture);
            if (texture)
            {
                ID3D11Texture2D_GetDesc(texture, &desc);
                mips = desc.MipLevels;
                ID3D11Texture2D_Release(texture);
            }
        }
        printf(PREFIX "textures: %s: %#lx, %u mips, expected %u %s\n", textures[i].what, (unsigned long)hr, mips,
               textures[i].got_mips, mips == textures[i].got_mips ? "ok" : "FAILED");
        ok &= mips == textures[i].got_mips && SUCCEEDED(hr) == !!mips;
    }
    /* A view of the typeless one would read one of its three components. */
    {
        D3D11_TEXTURE2D_DESC desc = {64, 64, 1, 1, DXGI_FORMAT_R32G32B32_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT,
                                     D3D11_BIND_SHADER_RESOURCE, 0, 0};
        D3D11_SHADER_RESOURCE_VIEW_DESC view = {.Format = DXGI_FORMAT_R32G32B32_FLOAT,
                                                .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
                                                .Texture2D = {0, 1}};
        ID3D11ShaderResourceView *srv = NULL;
        ID3D11Texture2D *texture = NULL;
        HRESULT hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &texture);

        if (texture)
        {
            hr = ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)texture, &view, &srv);
            ID3D11Texture2D_Release(texture);
        }
        printf(PREFIX "textures: a view of R32G32B32_TYPELESS: %#lx %s\n", (unsigned long)hr,
               hr == E_INVALIDARG ? "ok" : "FAILED");
        ok &= hr == E_INVALIDARG;
        if (srv)
            ID3D11ShaderResourceView_Release(srv);
    }
    /* Metal has no texture of 96 bit texels, but buffers and vertices of these formats work. */
    for (i = DXGI_FORMAT_R32G32B32_TYPELESS; i <= DXGI_FORMAT_R32G32B32_SINT; i++)
    {
        const UINT of_textures = D3D11_FORMAT_SUPPORT_TEXTURE1D | D3D11_FORMAT_SUPPORT_TEXTURE2D
                                 | D3D11_FORMAT_SUPPORT_TEXTURE3D | D3D11_FORMAT_SUPPORT_TEXTURECUBE
                                 | D3D11_FORMAT_SUPPORT_MIP | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE
                                 | D3D11_FORMAT_SUPPORT_RENDER_TARGET | D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET;
        const UINT of_buffers = i == DXGI_FORMAT_R32G32B32_TYPELESS
                                    ? 0 : D3D11_FORMAT_SUPPORT_BUFFER | D3D11_FORMAT_SUPPORT_IA_VERTEX_BUFFER;
        UINT support = 0;
        BOOL right;

        ID3D11Device_CheckFormatSupport(device, i, &support);
        right = !(support & of_textures) && (support & of_buffers) == of_buffers;
        printf(PREFIX "textures: the support of format %u is %#x %s\n", i, support, right ? "ok" : "FAILED");
        ok &= right;
    }
    printf(PREFIX "textures check %s\n", ok ? "ok" : "FAILED");
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return !ok;
}

#define SCISSOR_DRAWS 4200
#define SCISSOR_SIZE 4

static int check_scissors(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const float triangle[3][3] = {{-1, -1, 0.5f}, {-1, 3, 0.5f}, {3, -1, 0.5f}}, zero[4];
    D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
    D3D11_RECT rects[ARRAYSIZE(viewports)];
    D3D11_BUFFER_DESC buffer_desc = {sizeof(triangle), D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    D3D11_TEXTURE2D_DESC desc = {SCISSOR_SIZE, SCISSOR_SIZE, 1, 1, DXGI_FORMAT_R32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT,
                                 D3D11_BIND_RENDER_TARGET, 0, 0};
    D3D11_RASTERIZER_DESC raster_desc = {.FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE,
                                         .DepthClipEnable = TRUE, .ScissorEnable = TRUE};
    D3D11_SUBRESOURCE_DATA data = {triangle, 0, 0};
    UINT stride = sizeof(triangle[0]), offset = 0, i, n, x, y, bad = 0;
    ID3D11Texture2D *target = NULL, *staging = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    ID3D11RasterizerState *raster = NULL;
    ID3D11InputLayout *layout = NULL;
    D3D11_BLEND_DESC blend_desc = {0};
    ID3D11BlendState *blend = NULL;
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    ID3D11Buffer *vb = NULL;
    HRESULT hr;

    blend_desc.RenderTarget[0].BlendEnable = TRUE;
    blend_desc.RenderTarget[0].SrcBlend = blend_desc.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
    blend_desc.RenderTarget[0].SrcBlendAlpha = blend_desc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    blend_desc.RenderTarget[0].BlendOp = blend_desc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blend_desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(hr = ID3D11Device_CreateBuffer(device, &buffer_desc, &data, &vb))
        || FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &target))
        || FAILED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target, NULL, &rtv))
        || FAILED(hr = ID3D11Device_CreateBlendState(device, &blend_desc, &blend))
        || FAILED(hr = ID3D11Device_CreateRasterizerState(device, &raster_desc, &raster))
        || FAILED(hr = ID3D11Device_CreateVertexShader(device, quad_vs_code, sizeof(quad_vs_code), NULL, &vs))
        || FAILED(hr = ID3D11Device_CreatePixelShader(device, red_ps_code, sizeof(red_ps_code), NULL, &ps))
        || FAILED(hr = ID3D11Device_CreateInputLayout(device, quad_layout_desc, 1, quad_vs_code,
                                                      sizeof(quad_vs_code), &layout)))
    {
        printf(PREFIX "scissors: setup failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &staging)))
        return 3;

    ID3D11DeviceContext_ClearRenderTargetView(context, rtv, zero);
    ID3D11DeviceContext_OMSetRenderTargets(context, 1, &rtv, NULL);
    ID3D11DeviceContext_OMSetBlendState(context, blend, NULL, ~0u);
    ID3D11DeviceContext_RSSetState(context, raster);
    ID3D11DeviceContext_IASetInputLayout(context, layout);
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &vb, &stride, &offset);
    ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);
    for (i = 0; i < ARRAYSIZE(viewports); i++)
    {
        viewports[i].TopLeftX = viewports[i].TopLeftY = viewports[i].MinDepth = 0;
        viewports[i].Width = viewports[i].Height = SCISSOR_SIZE;
        viewports[i].MaxDepth = 1;
    }
    ID3D11DeviceContext_RSSetViewports(context, ARRAYSIZE(viewports), viewports);
    /* The draws use the first rectangle, which always holds the target. The
       others only make each set of them a new one. */
    for (n = 0; n < SCISSOR_DRAWS; n++)
    {
        for (i = 0; i < ARRAYSIZE(rects); i++)
        {
            rects[i].left = rects[i].top = 0;
            rects[i].right = SCISSOR_SIZE;
            rects[i].bottom = i ? 1 + (n + i) % SCISSOR_SIZE : SCISSOR_SIZE;
        }
        ID3D11DeviceContext_RSSetScissorRects(context, ARRAYSIZE(rects), rects);
        ID3D11DeviceContext_Draw(context, 3, 0);
    }
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)target);
    if (FAILED(hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map)))
    {
        printf(PREFIX "scissors: Map failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    for (y = 0; y < SCISSOR_SIZE; y++)
        for (x = 0; x < SCISSOR_SIZE; x++)
            bad += ((const float *)((const BYTE *)map.pData + y * map.RowPitch))[x] != SCISSOR_DRAWS;
    printf(PREFIX "scissors: the first of %u pixels has %g of %u draws\n", SCISSOR_SIZE * SCISSOR_SIZE,
           *(const float *)map.pData, SCISSOR_DRAWS);
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
    printf(PREFIX "scissors check %s\n", bad ? "FAILED" : "ok");

    ID3D11DeviceContext_ClearState(context);
    ID3D11InputLayout_Release(layout);
    ID3D11PixelShader_Release(ps);
    ID3D11VertexShader_Release(vs);
    ID3D11RasterizerState_Release(raster);
    ID3D11BlendState_Release(blend);
    ID3D11RenderTargetView_Release(rtv);
    ID3D11Texture2D_Release(staging);
    ID3D11Texture2D_Release(target);
    ID3D11Buffer_Release(vb);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

static int check_fence_events(ID3D11Device *device, ID3D11DeviceContext *context)
{
    HANDLE reached, given, kept = NULL, unrelated;
    ID3D11DeviceContext4 *context4 = NULL;
    ID3D11Device5 *device5 = NULL;
    ID3D11Fence *fence = NULL;
    DWORD first, later, other;
    HRESULT hr;
    int ok;

    if (FAILED(hr = ID3D11Device_QueryInterface(device, &IID_ID3D11Device5, (void **)&device5))
        || FAILED(hr = ID3D11DeviceContext_QueryInterface(context, &IID_ID3D11DeviceContext4, (void **)&context4))
        || FAILED(hr = ID3D11Device5_CreateFence(device5, 1, D3D11_FENCE_FLAG_NONE, &IID_ID3D11Fence, (void **)&fence)))
    {
        printf(PREFIX "fence-events: setup failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    reached = CreateEventW(NULL, FALSE, FALSE, NULL);
    ID3D11Fence_SetEventOnCompletion(fence, 1, reached);
    first = WaitForSingleObject(reached, 0);

    /* The new event gets the value of the closed handle. */
    given = CreateEventW(NULL, TRUE, FALSE, NULL);
    DuplicateHandle(GetCurrentProcess(), given, GetCurrentProcess(), &kept, 0, FALSE, DUPLICATE_SAME_ACCESS);
    ID3D11Fence_SetEventOnCompletion(fence, 2, given);
    CloseHandle(given);
    unrelated = CreateEventW(NULL, TRUE, FALSE, NULL);
    ID3D11DeviceContext4_Signal(context4, fence, 2);
    ID3D11DeviceContext_Flush(context);
    later = WaitForSingleObject(kept, 2000);
    other = WaitForSingleObject(unrelated, 0);
    ok = first == WAIT_OBJECT_0 && later == WAIT_OBJECT_0 && other == WAIT_TIMEOUT;
    printf(PREFIX "fence-events: the event of a reached value is %s after the call, that of a closed handle %s, an "
                  "unrelated one %s\n", first == WAIT_OBJECT_0 ? "set" : "not set",
           later == WAIT_OBJECT_0 ? "came" : "did not come", other == WAIT_OBJECT_0 ? "is set" : "is not set");
    printf(PREFIX "fence-events check %s\n", ok ? "ok" : "FAILED");

    CloseHandle(unrelated);
    CloseHandle(kept);
    CloseHandle(reached);
    ID3D11Fence_Release(fence);
    ID3D11DeviceContext4_Release(context4);
    ID3D11Device5_Release(device5);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return !ok;
}

/* Two atomics in a raw and a structured buffer and one in a typed one, where the constants say
   RWByteAddressBuffer raw : register(u0);
   RWStructuredBuffer<uint4> four : register(u1);
   RWBuffer<uint> typed : register(u2);
   cbuffer Where : register(b0) { uint4 at; };
   [numthreads(1, 1, 1)] void main() {
     uint ignored;
     raw.InterlockedAdd(at.x, 1);
     raw.InterlockedCompareExchange(at.x + 4, 0, 1, ignored);
     InterlockedAdd(four[at.y].x, 1);
     InterlockedCompareExchange(four[at.y].y, 0, 1, ignored);
     InterlockedCompareExchange(typed[at.z], 0, 1, ignored);
   }
*/
static const DWORD atomics_cs_code[] = {
    0x43425844, 0x02bd5087, 0x0fe79a68, 0x38b1e844, 0x7154a8c9, 0x00000001, 0x00000444, 0x00000005,
    0x00000034, 0x00000218, 0x00000228, 0x00000238, 0x000003a8, 0x46454452, 0x000001dc, 0x00000002,
    0x000000d4, 0x00000004, 0x0000003c, 0x43530500, 0x00000100, 0x000001b4, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x000000bc, 0x00000008,
    0x00000006, 0x00000001, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x000000c0, 0x00000006,
    0x00000006, 0x00000001, 0x00000010, 0x00000001, 0x00000001, 0x00000001, 0x000000c5, 0x00000004,
    0x00000004, 0x00000001, 0xffffffff, 0x00000002, 0x00000001, 0x00000001, 0x000000cb, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x00776172, 0x72756f66,
    0x70797400, 0x57006465, 0x65726568, 0xababab00, 0x000000cb, 0x00000001, 0x00000104, 0x00000010,
    0x00000000, 0x00000000, 0x000000c0, 0x00000001, 0x0000015c, 0x00000010, 0x00000000, 0x00000003,
    0x0000012c, 0x00000000, 0x00000010, 0x00000002, 0x00000138, 0x00000000, 0xffffffff, 0x00000000,
    0xffffffff, 0x00000000, 0x75007461, 0x34746e69, 0xababab00, 0x00130001, 0x00040001, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x0000012f, 0x00000184, 0x00000000,
    0x00000010, 0x00000002, 0x00000190, 0x00000000, 0xffffffff, 0x00000000, 0xffffffff, 0x00000000,
    0x656c4524, 0x746e656d, 0xababab00, 0x00130001, 0x00040001, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x0000012f, 0x7263694d, 0x666f736f, 0x52282074, 0x4c482029,
    0x53204c53, 0x65646168, 0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30, 0x4e475349, 0x00000008,
    0x00000000, 0x00000008, 0x4e47534f, 0x00000008, 0x00000000, 0x00000008, 0x58454853, 0x00000168,
    0x00050050, 0x0000005a, 0x0100086a, 0x04000059, 0x00208e46, 0x00000000, 0x00000001, 0x0300009d,
    0x0011e000, 0x00000000, 0x0400009e, 0x0011e000, 0x00000001, 0x00000010, 0x0400089c, 0x0011e000,
    0x00000002, 0x00004444, 0x02000068, 0x00000001, 0x0400009b, 0x00000001, 0x00000001, 0x00000001,
    0x080000ad, 0x0011e000, 0x00000000, 0x0020800a, 0x00000000, 0x00000000, 0x00004001, 0x00000001,
    0x0800001e, 0x00100012, 0x00000000, 0x0020800a, 0x00000000, 0x00000000, 0x00004001, 0x00000004,
    0x090000ac, 0x0011e000, 0x00000000, 0x0010000a, 0x00000000, 0x00004001, 0x00000000, 0x00004001,
    0x00000001, 0x06000036, 0x00100052, 0x00000000, 0x00208556, 0x00000000, 0x00000000, 0x08000036,
    0x001000a2, 0x00000000, 0x00004002, 0x00000000, 0x00000000, 0x00000000, 0x00000004, 0x070000ad,
    0x0011e000, 0x00000001, 0x00100046, 0x00000000, 0x00004001, 0x00000001, 0x090000ac, 0x0011e000,
    0x00000001, 0x00100ae6, 0x00000000, 0x00004001, 0x00000000, 0x00004001, 0x00000001, 0x0a0000ac,
    0x0011e000, 0x00000002, 0x0020802a, 0x00000000, 0x00000000, 0x00004001, 0x00000000, 0x00004001,
    0x00000001, 0x0100003e, 0x54415453, 0x00000094, 0x00000009, 0x00000001, 0x00000000, 0x00000000,
    0x00000000, 0x00000001, 0x00000000, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000002,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000005,
    0x00000000,
};

/* A buffer of which only the counter is used and one of which only the size is
   RWStructuredBuffer<uint> counted : register(u0);
   RWStructuredBuffer<uint> sized : register(u1);
   RWStructuredBuffer<uint> shown : register(u2);
   [numthreads(1, 1, 1)] void main() {
     uint count, stride;
     counted.IncrementCounter();
     sized.GetDimensions(count, stride);
     shown[0] = count;
   }
*/
static const DWORD unused_cs_code[] = {
    0x43425844, 0xfcfdb14e, 0xda86e9a9, 0x563b8fc2, 0xda6ac01b, 0x00000001, 0x00000378, 0x00000005,
    0x00000034, 0x00000208, 0x00000218, 0x00000228, 0x000002dc, 0x46454452, 0x000001cc, 0x00000003,
    0x000000b0, 0x00000003, 0x0000003c, 0x43530500, 0x00000100, 0x000001a4, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x0000009c, 0x0000000b,
    0x00000006, 0x00000001, 0x00000004, 0x00000000, 0x00000001, 0x00000001, 0x000000a4, 0x00000006,
    0x00000006, 0x00000001, 0x00000004, 0x00000001, 0x00000001, 0x00000001, 0x000000aa, 0x00000006,
    0x00000006, 0x00000001, 0x00000004, 0x00000002, 0x00000001, 0x00000001, 0x6e756f63, 0x00646574,
    0x657a6973, 0x68730064, 0x006e776f, 0x0000009c, 0x00000001, 0x000000f8, 0x00000004, 0x00000000,
    0x00000003, 0x000000a4, 0x00000001, 0x00000154, 0x00000004, 0x00000000, 0x00000003, 0x000000aa,
    0x00000001, 0x0000017c, 0x00000004, 0x00000000, 0x00000003, 0x00000120, 0x00000000, 0x00000004,
    0x00000002, 0x00000130, 0x00000000, 0xffffffff, 0x00000000, 0xffffffff, 0x00000000, 0x656c4524,
    0x746e656d, 0x6f776400, 0xab006472, 0x00130000, 0x00010001, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000129, 0x00000120, 0x00000000, 0x00000004, 0x00000002,
    0x00000130, 0x00000000, 0xffffffff, 0x00000000, 0xffffffff, 0x00000000, 0x00000120, 0x00000000,
    0x00000004, 0x00000002, 0x00000130, 0x00000000, 0xffffffff, 0x00000000, 0xffffffff, 0x00000000,
    0x7263694d, 0x666f736f, 0x52282074, 0x4c482029, 0x53204c53, 0x65646168, 0x6f432072, 0x6c69706d,
    0x31207265, 0x00312e30, 0x4e475349, 0x00000008, 0x00000000, 0x00000008, 0x4e47534f, 0x00000008,
    0x00000000, 0x00000008, 0x58454853, 0x000000ac, 0x00050050, 0x0000002b, 0x0100086a, 0x0480009e,
    0x0011e000, 0x00000000, 0x00000004, 0x0400009e, 0x0011e000, 0x00000001, 0x00000004, 0x0400009e,
    0x0011e000, 0x00000002, 0x00000004, 0x02000068, 0x00000001, 0x0400009b, 0x00000001, 0x00000001,
    0x00000001, 0x050000b2, 0x00100012, 0x00000000, 0x0011e000, 0x00000000, 0x87000079, 0x80002302,
    0x00199983, 0x00100012, 0x00000000, 0x0011ee46, 0x00000001, 0x090000a8, 0x0011e012, 0x00000002,
    0x00004001, 0x00000000, 0x00004001, 0x00000000, 0x0010000a, 0x00000000, 0x0100003e, 0x54415453,
    0x00000094, 0x00000004, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001,
};

#define TOGGLE_SIZE 8

static int check_depth_toggle(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const float triangles[6][3] = {{-1, -1, 0.25f}, {-1, 3, 0.25f}, {3, -1, 0.25f},
                                          {-1, -1, 0.75f}, {-1, 3, 0.75f}, {3, -1, 0.75f}};
    D3D11_BUFFER_DESC buffer_desc = {sizeof(triangles), D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    D3D11_TEXTURE2D_DESC desc = {TOGGLE_SIZE, TOGGLE_SIZE, 1, 1, DXGI_FORMAT_D32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT,
                                 D3D11_BIND_DEPTH_STENCIL, 0, 0};
    D3D11_RASTERIZER_DESC raster_desc = {.FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE,
                                         .DepthClipEnable = TRUE};
    D3D11_DEPTH_STENCIL_DESC state_desc = {.DepthFunc = D3D11_COMPARISON_ALWAYS};
    D3D11_VIEWPORT viewport = {0, 0, TOGGLE_SIZE, TOGGLE_SIZE, 0, 1};
    D3D11_SUBRESOURCE_DATA data = {triangles, 0, 0};
    UINT stride = sizeof(triangles[0]), offset = 0, first, bad = 0;
    ID3D11Texture2D *target = NULL, *staging = NULL;
    ID3D11DepthStencilState *states[2] = {0};
    ID3D11RasterizerState *raster = NULL;
    ID3D11DepthStencilView *dsv = NULL;
    ID3D11InputLayout *layout = NULL;
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11VertexShader *vs = NULL;
    ID3D11Buffer *vb = NULL;
    float got, want;
    HRESULT hr;

    if (FAILED(hr = ID3D11Device_CreateBuffer(device, &buffer_desc, &data, &vb))
        || FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &target))
        || FAILED(hr = ID3D11Device_CreateDepthStencilView(device, (ID3D11Resource *)target, NULL, &dsv))
        || FAILED(hr = ID3D11Device_CreateRasterizerState(device, &raster_desc, &raster))
        || FAILED(hr = ID3D11Device_CreateDepthStencilState(device, &state_desc, &states[0]))
        || FAILED(hr = ID3D11Device_CreateVertexShader(device, quad_vs_code, sizeof(quad_vs_code), NULL, &vs))
        || FAILED(hr = ID3D11Device_CreateInputLayout(device, quad_layout_desc, 1, quad_vs_code,
                                                      sizeof(quad_vs_code), &layout)))
    {
        printf(PREFIX "depth-toggle: setup failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    state_desc.DepthEnable = TRUE;
    state_desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(hr = ID3D11Device_CreateDepthStencilState(device, &state_desc, &states[1]))
        || FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &staging)))
        return 3;

    ID3D11DeviceContext_RSSetState(context, raster);
    ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
    ID3D11DeviceContext_IASetInputLayout(context, layout);
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &vb, &stride, &offset);
    ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
    /* A draw at 0.25, then one at 0.75, with the depth test off for one of them */
    for (first = 0; first < 2; first++)
    {
        ID3D11DeviceContext_ClearDepthStencilView(context, dsv, D3D11_CLEAR_DEPTH, 1, 0);
        ID3D11DeviceContext_OMSetRenderTargets(context, 0, NULL, dsv);
        ID3D11DeviceContext_OMSetDepthStencilState(context, states[first], 0);
        ID3D11DeviceContext_Draw(context, 3, 0);
        ID3D11DeviceContext_OMSetDepthStencilState(context, states[!first], 0);
        ID3D11DeviceContext_Draw(context, 3, 3);
        ID3D11DeviceContext_OMSetRenderTargets(context, 0, NULL, NULL);
        ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)target);
        if (FAILED(hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map)))
            return 3;
        got = *(const float *)map.pData;
        want = first ? 0.25f : 0.75f;
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
        printf(PREFIX "depth-toggle: test %s, then %s: depth %g, want %g\n", first ? "on" : "off",
               first ? "off" : "on", got, want);
        bad += got != want;
    }
    printf(PREFIX "depth-toggle check %s\n", bad ? "FAILED" : "ok");

    ID3D11DeviceContext_ClearState(context);
    ID3D11InputLayout_Release(layout);
    ID3D11VertexShader_Release(vs);
    ID3D11DepthStencilState_Release(states[0]);
    ID3D11DepthStencilState_Release(states[1]);
    ID3D11RasterizerState_Release(raster);
    ID3D11DepthStencilView_Release(dsv);
    ID3D11Texture2D_Release(staging);
    ID3D11Texture2D_Release(target);
    ID3D11Buffer_Release(vb);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

/* Reads a word of a buffer back through a staging buffer. */
static HRESULT read_word(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11Buffer *buffer, UINT word, UINT *got)
{
    D3D11_BOX box = {word * 4, 0, 0, word * 4 + 4, 1, 1};
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11Buffer *staging;
    HRESULT hr;

    if (FAILED(hr = create_buffer(device, 4, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, &staging)))
        return hr;
    ID3D11DeviceContext_CopySubresourceRegion(context, (ID3D11Resource *)staging, 0, 0, 0, 0,
                                              (ID3D11Resource *)buffer, 0, &box);
    if (SUCCEEDED(hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map)))
    {
        *got = *(const UINT *)map.pData;
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
    }
    ID3D11Buffer_Release(staging);
    return hr;
}

/* Creates a zeroed buffer of the size and an unordered access view of its first elements: raw with a stride of 0,
 * structured with another one and typed with a format. */
static HRESULT create_uav(ID3D11Device *device, UINT size, UINT stride, DXGI_FORMAT format, UINT elements, UINT flags,
                          ID3D11Buffer **buffer, ID3D11UnorderedAccessView **uav)
{
    D3D11_BUFFER_DESC desc = {size, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, 0, stride};
    D3D11_UNORDERED_ACCESS_VIEW_DESC view = {.Format = format, .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
                                             .Buffer = {0, elements, flags}};
    D3D11_SUBRESOURCE_DATA data = {0};
    HRESULT hr = E_OUTOFMEMORY;
    void *zeros;

    if (stride)
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    else if (format == DXGI_FORMAT_R32_TYPELESS)
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    if ((data.pSysMem = zeros = calloc(1, size)))
        hr = ID3D11Device_CreateBuffer(device, &desc, &data, buffer);
    free(zeros);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)*buffer, &view, uav);
    return hr;
}

static int check_atomic_bounds(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const char *const kinds[3] = {"raw", "structured", "typed"};
    /* Where the shader's atomics land: at the end of views of 16 words, and 1000 words behind their start */
    static const struct
    {
        UINT constants[4], words[3];
    } places[2] = {{{56, 3, 15}, {14, 12, 15}}, {{4000, 250, 1000}, {1000, 1000, 1000}}};
    ID3D11UnorderedAccessView *views[3] = {0}, *none[3] = {0};
    ID3D11Buffer *buffers[3] = {0}, *constants = NULL;
    ID3D11ComputeShader *cs = NULL;
    UINT place, kind, word, got, bad = 0;
    HRESULT hr;

    if (FAILED(hr = create_uav(device, 4096, 0, DXGI_FORMAT_R32_TYPELESS, 16, D3D11_BUFFER_UAV_FLAG_RAW, &buffers[0],
                               &views[0]))
        || FAILED(hr = create_uav(device, 4096, 16, DXGI_FORMAT_UNKNOWN, 4, 0, &buffers[1], &views[1]))
        || FAILED(hr = create_uav(device, 4096, 0, DXGI_FORMAT_R32_UINT, 16, 0, &buffers[2], &views[2]))
        || FAILED(hr = create_buffer(device, 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, &constants))
        || FAILED(hr = ID3D11Device_CreateComputeShader(device, atomics_cs_code, sizeof(atomics_cs_code), NULL, &cs)))
    {
        printf(PREFIX "atomic-bounds: setup failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    ID3D11DeviceContext_CSSetShader(context, cs, NULL, 0);
    ID3D11DeviceContext_CSSetConstantBuffers(context, 0, 1, &constants);
    for (place = 0; place < 2; place++)
    {
        ID3D11DeviceContext_UpdateSubresource(context, (ID3D11Resource *)constants, 0, NULL, places[place].constants, 0, 0);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 3, views, NULL);
        ID3D11DeviceContext_Dispatch(context, 1, 1, 1);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 3, none, NULL);
        for (kind = 0; kind < 3; kind++)
        {
            /* An add, and a compare-exchange in the next word; a typed buffer has the compare-exchange alone */
            for (word = 0; word < (kind == 2 ? 1 : 2); word++)
            {
                if (FAILED(hr = read_word(device, context, buffers[kind], places[place].words[kind] + word, &got)))
                    return 3;
                if (got == !place)
                    continue;
                bad++;
                printf(PREFIX "atomic-bounds: %s, word %u %s the view holds %u, want %u\n", kinds[kind],
                       places[place].words[kind] + word, place ? "past" : "of", got, !place);
            }
        }
    }
    printf(PREFIX "atomic-bounds: %u of 10 words wrong\n", bad);
    printf(PREFIX "atomic-bounds check %s\n", bad ? "FAILED" : "ok");

    ID3D11DeviceContext_ClearState(context);
    for (kind = 0; kind < 3; kind++)
    {
        ID3D11UnorderedAccessView_Release(views[kind]);
        ID3D11Buffer_Release(buffers[kind]);
    }
    ID3D11Buffer_Release(constants);
    ID3D11ComputeShader_Release(cs);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

static int check_uav_usage(ID3D11Device *device, ID3D11DeviceContext *context)
{
    ID3D11UnorderedAccessView *views[3] = {0}, *none[3] = {0};
    ID3D11Buffer *buffers[3] = {0}, *copy = NULL;
    ID3D11ComputeShader *cs = NULL;
    UINT initial[3] = {5, ~0u, ~0u}, count = 0, size = 0, i;
    HRESULT hr;

    if (FAILED(hr = create_uav(device, 64, 4, DXGI_FORMAT_UNKNOWN, 16, D3D11_BUFFER_UAV_FLAG_COUNTER, &buffers[0],
                               &views[0]))
        || FAILED(hr = create_uav(device, 64, 4, DXGI_FORMAT_UNKNOWN, 7, 0, &buffers[1], &views[1]))
        || FAILED(hr = create_uav(device, 64, 4, DXGI_FORMAT_UNKNOWN, 16, 0, &buffers[2], &views[2]))
        || FAILED(hr = create_buffer(device, 16, D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, &copy))
        || FAILED(hr = ID3D11Device_CreateComputeShader(device, unused_cs_code, sizeof(unused_cs_code), NULL, &cs)))
    {
        printf(PREFIX "uav-usage: setup failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    ID3D11DeviceContext_CSSetShader(context, cs, NULL, 0);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 3, views, initial);
    ID3D11DeviceContext_Dispatch(context, 1, 1, 1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 3, none, NULL);
    ID3D11DeviceContext_CopyStructureCount(context, copy, 0, views[0]);
    if (FAILED(hr = read_word(device, context, copy, 0, &count))
        || FAILED(hr = read_word(device, context, buffers[2], 0, &size)))
        return 3;
    printf(PREFIX "uav-usage: counter %u, want 6, size %u, want 7\n", count, size);
    printf(PREFIX "uav-usage check %s\n", count == 6 && size == 7 ? "ok" : "FAILED");

    ID3D11DeviceContext_ClearState(context);
    for (i = 0; i < 3; i++)
    {
        ID3D11UnorderedAccessView_Release(views[i]);
        ID3D11Buffer_Release(buffers[i]);
    }
    ID3D11Buffer_Release(copy);
    ID3D11ComputeShader_Release(cs);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return count != 6 || size != 7;
}

#define PITCH_WIDTH 7
#define PITCH_HEIGHT 5

static int check_data_pitch(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const struct
    {
        const char *name;
        D3D11_USAGE usage;
        UINT bind, cpu;
    } usages[] = {{"default", D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0},
                  {"dynamic", D3D11_USAGE_DYNAMIC, D3D11_BIND_SHADER_RESOURCE, D3D11_CPU_ACCESS_WRITE},
                  {"staging", D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ}};
    static const UINT pitches[] = {0, PITCH_WIDTH * 4, PITCH_WIDTH * 4 + 12, 1 << 20};
    UINT usage, i, rows, x, y, wrong, bad = 0, cases = 0;
    D3D11_MAPPED_SUBRESOURCE map;
    SYSTEM_INFO info;
    HRESULT hr;

    GetSystemInfo(&info);
    for (usage = 0; usage < ARRAYSIZE(usages); usage++)
    {
        for (i = 0; i < 2 * ARRAYSIZE(pitches); i++)
        {
            UINT pitch = pitches[i / 2], length, whole;
            ID3D11Resource *resource, *staging;
            D3D11_SUBRESOURCE_DATA data = {0};
            BYTE *memory, *source;
            DWORD old;

            /* The source ends where a page begins that cannot be read. */
            rows = i % 2 ? PITCH_HEIGHT : 1;
            length = (rows - 1) * pitch + PITCH_WIDTH * 4;
            whole = (length + info.dwPageSize - 1) & ~(info.dwPageSize - 1);
            if (!(memory = VirtualAlloc(NULL, whole + info.dwPageSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE))
                || !VirtualProtect(memory + whole, info.dwPageSize, PAGE_NOACCESS, &old))
                return 3;
            source = memory + whole - length;
            for (y = 0; y < rows; y++)
                for (x = 0; x < PITCH_WIDTH; x++)
                    ((UINT *)(source + y * pitch))[x] = 1 + y * PITCH_WIDTH + x;
            data.pSysMem = source;
            data.SysMemPitch = pitch;
            if (rows == 1)
            {
                D3D11_TEXTURE1D_DESC desc = {PITCH_WIDTH, 1, 1, DXGI_FORMAT_R32_UINT, usages[usage].usage,
                                             usages[usage].bind, usages[usage].cpu, 0};

                hr = ID3D11Device_CreateTexture1D(device, &desc, &data, (ID3D11Texture1D **)&resource);
                desc.Usage = D3D11_USAGE_STAGING;
                desc.BindFlags = 0;
                desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (SUCCEEDED(hr))
                    hr = ID3D11Device_CreateTexture1D(device, &desc, NULL, (ID3D11Texture1D **)&staging);
            }
            else
            {
                D3D11_TEXTURE2D_DESC desc = {PITCH_WIDTH, PITCH_HEIGHT, 1, 1, DXGI_FORMAT_R32_UINT, {1, 0},
                                             usages[usage].usage, usages[usage].bind, usages[usage].cpu, 0};

                hr = ID3D11Device_CreateTexture2D(device, &desc, &data, (ID3D11Texture2D **)&resource);
                desc.Usage = D3D11_USAGE_STAGING;
                desc.BindFlags = 0;
                desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (SUCCEEDED(hr))
                    hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, (ID3D11Texture2D **)&staging);
            }
            if (FAILED(hr))
            {
                printf(PREFIX "data-pitch: a texture failed, %#lx\n", (unsigned long)hr);
                return 3;
            }
            VirtualFree(memory, 0, MEM_RELEASE);
            ID3D11DeviceContext_CopyResource(context, staging, resource);
            if (FAILED(hr = ID3D11DeviceContext_Map(context, staging, 0, D3D11_MAP_READ, 0, &map)))
                return 3;
            for (y = 0, wrong = 0; y < rows; y++)
                for (x = 0; x < PITCH_WIDTH; x++)
                    wrong += ((const UINT *)((const BYTE *)map.pData + y * map.RowPitch))[x]
                             != 1 + (pitch ? y : rows - 1) * PITCH_WIDTH + x;
            ID3D11DeviceContext_Unmap(context, staging, 0);
            if (wrong)
                printf(PREFIX "data-pitch: %s, %u rows, pitch %u: %u of %u texels wrong\n", usages[usage].name, rows,
                       pitch, wrong, rows * PITCH_WIDTH);
            bad += wrong != 0;
            cases++;
            IUnknown_Release(staging);
            IUnknown_Release(resource);
        }
    }
    printf(PREFIX "data-pitch: %u of %u textures wrong\n", bad, cases);
    printf(PREFIX "data-pitch check %s\n", bad ? "FAILED" : "ok");
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

/* Creates a texture for the staging copies, 8x8 texels of a compressed format or 2x2 of one with texels of 8 bytes. */
static HRESULT create_blocks(ID3D11Device *device, BOOL compressed, BOOL staging, ID3D11Resource **texture)
{
    D3D11_TEXTURE2D_DESC desc = {2, 2, 1, 1, DXGI_FORMAT_R16G16B16A16_UINT, {1, 0}, D3D11_USAGE_DEFAULT,
                                 D3D11_BIND_SHADER_RESOURCE, 0, 0};

    if (compressed)
    {
        desc.Width = desc.Height = 8;
        desc.Format = DXGI_FORMAT_BC1_UNORM;
    }
    if (staging)
    {
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
    }
    return ID3D11Device_CreateTexture2D(device, &desc, NULL, (ID3D11Texture2D **)texture);
}

static int check_staging_copies(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const UINT64 blocks[4] = {0x1111222233334444, 0x5555666677778888, 0x99990000aaaabbbb, 0xccccddddeeeeffff};
    static const UINT64 zeros[4];
    UINT copy, i, wrong, bad = 0;
    HRESULT hr;

    /* Every pair of a compressed and an uncompressed texture, default and staging. The last two bits say which of the
     * two textures is compressed, the first two which one is a staging texture. */
    for (copy = 0; copy < 16; copy++)
    {
        BOOL from_staging = copy >> 3 & 1, to_staging = copy >> 2 & 1, from_bc = copy >> 1 & 1, to_bc = copy & 1;
        ID3D11Resource *from, *to, *back;
        D3D11_MAPPED_SUBRESOURCE map;
        D3D11_BOX box = {0, 0, 0, from_bc ? 8 : 2, from_bc ? 4 : 1, 1};

        if (FAILED(hr = create_blocks(device, from_bc, from_staging, &from))
            || FAILED(hr = create_blocks(device, to_bc, to_staging, &to))
            || FAILED(hr = create_blocks(device, to_bc, TRUE, &back)))
        {
            printf(PREFIX "staging-copies: a texture failed, %#lx\n", (unsigned long)hr);
            return 3;
        }
        ID3D11DeviceContext_UpdateSubresource(context, from, 0, NULL, blocks, 16, 0);
        ID3D11DeviceContext_UpdateSubresource(context, to, 0, NULL, zeros, 16, 0);
        /* The first row of blocks goes to the second one. */
        ID3D11DeviceContext_CopySubresourceRegion(context, to, 0, 0, to_bc ? 4 : 1, 0, from, 0, &box);
        ID3D11DeviceContext_CopyResource(context, back, to);
        if (FAILED(hr = ID3D11DeviceContext_Map(context, back, 0, D3D11_MAP_READ, 0, &map)))
            return 3;
        for (i = 0, wrong = 0; i < 4; i++)
            wrong += ((const UINT64 *)((const BYTE *)map.pData + i / 2 * map.RowPitch))[i % 2]
                     != (i < 2 ? 0 : blocks[i - 2]);
        ID3D11DeviceContext_Unmap(context, back, 0);
        if (wrong)
            printf(PREFIX "staging-copies: %s %s to %s %s: %u of 4 blocks wrong\n", from_staging ? "staging" : "default",
                   from_bc ? "BC1" : "R16G16B16A16", to_staging ? "staging" : "default",
                   to_bc ? "BC1" : "R16G16B16A16", wrong);
        bad += wrong != 0;
        IUnknown_Release(back);
        IUnknown_Release(to);
        IUnknown_Release(from);
    }
    printf(PREFIX "staging-copies: %u of 16 copies wrong\n", bad);
    printf(PREFIX "staging-copies check %s\n", bad ? "FAILED" : "ok");
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

/* Texels of the copies between twins, two blocks of the compressed format */
#define TWIN_SIZE 8

static HRESULT create_twin(ID3D11Device *device, DXGI_FORMAT format, const D3D11_SUBRESOURCE_DATA *data, BOOL staging,
                           ID3D11Resource **texture)
{
    D3D11_TEXTURE2D_DESC desc = {TWIN_SIZE, TWIN_SIZE, 1, 1, format, {1, 0}, D3D11_USAGE_DEFAULT,
                                 D3D11_BIND_SHADER_RESOURCE, 0, 0};

    if (staging)
    {
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    }
    return ID3D11Device_CreateTexture2D(device, &desc, data, (ID3D11Texture2D **)texture);
}

/* Copies all of a cube texture or of a 3D texture, 8x8 with two mips, to its sRGB twin or back. Returns the number of
 * wrong bytes, or -1 if a texture failed. */
static int copy_twin_shape(ID3D11Device *device, ID3D11DeviceContext *context, BOOL volume, BOOL to_srgb)
{
    static BYTE texels[TWIN_SIZE * TWIN_SIZE * 4 * 4 + 12 * 8];
    ID3D11Resource *textures[3] = {NULL, NULL, NULL}; /* from, to and a staging one */
    UINT count = volume ? 2 : 12, i, sub, x, y, z;
    D3D11_SUBRESOURCE_DATA data[12];
    HRESULT hr = S_OK;
    int wrong = 0;

    /* The slices of a 3D texture have 256 bytes each and have to differ. */
    for (i = 0; i < sizeof(texels); i++)
        texels[i] = (BYTE)(i * 37 + i / 256 * 11 + 11);
    for (i = 0; i < count; i++)
    {
        UINT size = TWIN_SIZE >> (i & 1);

        data[i] = (D3D11_SUBRESOURCE_DATA){texels + i * 8, size * 4, size * size * 4};
    }
    for (i = 0; i < 3 && SUCCEEDED(hr); i++)
    {
        DXGI_FORMAT format = to_srgb == !!i ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
        D3D11_USAGE usage = i == 2 ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT;
        UINT bind = i == 2 ? 0 : D3D11_BIND_SHADER_RESOURCE, cpu = i == 2 ? D3D11_CPU_ACCESS_READ : 0;
        D3D11_TEXTURE3D_DESC desc_3d = {TWIN_SIZE, TWIN_SIZE, 4, 2, format, usage, bind, cpu, 0};
        D3D11_TEXTURE2D_DESC desc_cube = {TWIN_SIZE, TWIN_SIZE, 2, 6, format, {1, 0}, usage, bind, cpu,
                                          i == 2 ? 0 : D3D11_RESOURCE_MISC_TEXTURECUBE};

        if (volume)
            hr = ID3D11Device_CreateTexture3D(device, &desc_3d, i ? NULL : data, (ID3D11Texture3D **)&textures[i]);
        else
            hr = ID3D11Device_CreateTexture2D(device, &desc_cube, i ? NULL : data, (ID3D11Texture2D **)&textures[i]);
    }
    if (SUCCEEDED(hr))
    {
        ID3D11DeviceContext_CopyResource(context, textures[1], textures[0]);
        ID3D11DeviceContext_CopyResource(context, textures[2], textures[1]);
    }
    for (sub = 0; sub < count && SUCCEEDED(hr); sub++)
    {
        UINT size = TWIN_SIZE >> (sub & 1), depth = volume ? 4 >> sub : 1;
        D3D11_MAPPED_SUBRESOURCE map;

        if (FAILED(hr = ID3D11DeviceContext_Map(context, textures[2], sub, D3D11_MAP_READ, 0, &map)))
            break;
        for (z = 0; z < depth; z++)
            for (y = 0; y < size; y++)
                for (x = 0; x < size * 4; x++)
                    wrong += ((const BYTE *)map.pData)[z * map.DepthPitch + y * map.RowPitch + x]
                             != texels[sub * 8 + (z * size + y) * size * 4 + x];
        ID3D11DeviceContext_Unmap(context, textures[2], sub);
    }
    for (i = 0; i < 3; i++)
        if (textures[i])
            IUnknown_Release(textures[i]);
    return FAILED(hr) ? -1 : wrong;
}

static int check_srgb_copies(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const struct
    {
        const char *what;
        DXGI_FORMAT format, twin;
        UINT pitch, rows, box; /* in bytes, in rows of texels or blocks, in texels */
    } twins[] = {
        {"BC1", DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC1_UNORM_SRGB, 16, 2, 4},
        {"BC7", DXGI_FORMAT_BC7_UNORM, DXGI_FORMAT_BC7_UNORM_SRGB, 32, 2, 4},
        {"R8G8B8A8", DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 32, 8, 4},
        {"B8G8R8A8", DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, 32, 8, 4},
    };
    BYTE texels[2][TWIN_SIZE * TWIN_SIZE * 4];
    UINT i, to_srgb, part, y, x, bad = 0;
    HRESULT hr;

    for (i = 0; i < sizeof(texels[0]); i++)
    {
        texels[0][i] = (BYTE)(i * 37 + 11);
        texels[1][i] = (BYTE)(i * 53 + 5);
    }
    /* A whole texture and one block or 4x4 texels to the lower right, in both directions */
    for (i = 0; i < ARRAYSIZE(twins) * 4; i++)
    {
        UINT pitch = twins[i / 4].pitch, rows = twins[i / 4].rows, wrong = 0;
        D3D11_SUBRESOURCE_DATA data[2] = {{texels[0], pitch, 0}, {texels[1], pitch, 0}};
        DXGI_FORMAT format = twins[i / 4].format, twin = twins[i / 4].twin;
        ID3D11Resource *from, *to, *back;
        D3D11_MAPPED_SUBRESOURCE map;
        D3D11_BOX box = {0, 0, 0, twins[i / 4].box, twins[i / 4].box, 1};

        to_srgb = i & 1;
        part = i >> 1 & 1;
        if (FAILED(hr = create_twin(device, to_srgb ? format : twin, &data[0], FALSE, &from))
            || FAILED(hr = create_twin(device, to_srgb ? twin : format, &data[1], FALSE, &to))
            || FAILED(hr = create_twin(device, to_srgb ? twin : format, NULL, TRUE, &back)))
        {
            printf(PREFIX "srgb-copies: a texture failed, %#lx\n", (unsigned long)hr);
            return 3;
        }
        if (part)
            ID3D11DeviceContext_CopySubresourceRegion(context, to, 0, 4, 4, 0, from, 0, &box);
        else
            ID3D11DeviceContext_CopyResource(context, to, from);
        ID3D11DeviceContext_CopyResource(context, back, to);
        if (FAILED(hr = ID3D11DeviceContext_Map(context, back, 0, D3D11_MAP_READ, 0, &map)))
            return 3;
        for (y = 0; y < rows; y++)
            for (x = 0; x < pitch; x++)
            {
                BOOL copied = !part || (y >= rows / 2 && x >= pitch / 2);
                UINT at = part && copied ? (y - rows / 2) * pitch + x - pitch / 2 : y * pitch + x;

                wrong += ((const BYTE *)map.pData)[y * map.RowPitch + x] != texels[!copied][at];
            }
        ID3D11DeviceContext_Unmap(context, back, 0);
        if (wrong)
            printf(PREFIX "srgb-copies: %s, %s of it %s its sRGB twin: %u bytes wrong\n", twins[i / 4].what,
                   part ? "a part" : "all", to_srgb ? "to" : "from", wrong);
        bad += wrong != 0;
        IUnknown_Release(back);
        IUnknown_Release(to);
        IUnknown_Release(from);
    }
    for (part = 0; part < 4; part++)
    {
        int wrong = copy_twin_shape(device, context, part >> 1, part & 1);

        if (wrong)
            printf(PREFIX "srgb-copies: a %s texture %s its sRGB twin: %d bytes wrong\n", part >> 1 ? "3D" : "cube",
                   part & 1 ? "to" : "from", wrong);
        bad += wrong != 0;
    }
    printf(PREFIX "srgb-copies: %u of %u copies wrong\n", bad, i + part);
    printf(PREFIX "srgb-copies check %s\n", bad ? "FAILED" : "ok");
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

/* The output's modes for a format, or NULL. */
static DXGI_MODE_DESC *list_modes(IDXGIOutput *output, DXGI_FORMAT format, UINT *count)
{
    DXGI_MODE_DESC *modes;

    if (FAILED(IDXGIOutput_GetDisplayModeList(output, format, 0, count, NULL))
        || !(modes = calloc(*count + 1, sizeof(*modes))))
        return NULL;
    if (FAILED(IDXGIOutput_GetDisplayModeList(output, format, 0, count, modes)))
    {
        free(modes);
        return NULL;
    }
    return modes;
}

/* Whether the mode is the other one in R16G16B16A16_FLOAT. */
static BOOL is_float_mode(const DXGI_MODE_DESC *mode, const DXGI_MODE_DESC *other)
{
    return mode->Format == DXGI_FORMAT_R16G16B16A16_FLOAT && mode->Width == other->Width
           && mode->Height == other->Height && mode->RefreshRate.Numerator == other->RefreshRate.Numerator
           && mode->RefreshRate.Denominator == other->RefreshRate.Denominator
           && mode->ScanlineOrdering == other->ScanlineOrdering && mode->Scaling == other->Scaling;
}

static int check_display_modes(ID3D11Device *device, ID3D11DeviceContext *context)
{
    DXGI_MODE_DESC *want, *got, closest, wanted, closest_want;
    UINT want_count, got_count, i, wrong = 0, unmatched = 0;
    IDXGIAdapter *adapter;
    IDXGIOutput *output;
    IDXGIDevice *dxgi;
    HRESULT hr;
    int ok;

    if (FAILED(hr = ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi))
        || FAILED(hr = IDXGIDevice_GetAdapter(dxgi, &adapter))
        || FAILED(hr = IDXGIAdapter_EnumOutputs(adapter, 0, &output)))
    {
        printf(PREFIX "display-modes: no output, %#lx\n", (unsigned long)hr);
        return 3;
    }
    if (!(want = list_modes(output, DXGI_FORMAT_R10G10B10A2_UNORM, &want_count))
        || !(got = list_modes(output, DXGI_FORMAT_R16G16B16A16_FLOAT, &got_count)))
    {
        printf(PREFIX "display-modes: GetDisplayModeList failed\n");
        return 3;
    }
    for (i = 0; i < want_count && i < got_count; i++)
        wrong += !is_float_mode(&got[i], &want[i]);
    for (i = 0; i < want_count; i++)
    {
        wanted = want[i];
        if (FAILED(hr = IDXGIOutput_FindClosestMatchingMode(output, &wanted, &closest_want, NULL)))
        {
            printf(PREFIX "display-modes: FindClosestMatchingMode failed, %#lx\n", (unsigned long)hr);
            return 3;
        }
        wanted.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        unmatched += FAILED(IDXGIOutput_FindClosestMatchingMode(output, &wanted, &closest, NULL))
                     || !is_float_mode(&closest, &closest_want);
    }
    ok = want_count && got_count == want_count && !wrong && !unmatched;
    printf(PREFIX "display-modes: %u for R10G10B10A2_UNORM, %u for R16G16B16A16_FLOAT, %u of them other modes, "
           "%u without a closest one\n", want_count, got_count, wrong, unmatched);
    printf(PREFIX "display-modes check %s\n", ok ? "ok" : "FAILED");

    free(got);
    free(want);
    IDXGIOutput_Release(output);
    IDXGIAdapter_Release(adapter);
    IDXGIDevice_Release(dxgi);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return ok ? 0 : 1;
}

/* A triangle over the whole target, clockwise
   struct V { float4 uv : UV; float4 pos : SV_Position; float4 a : A; };
   V main(uint id : SV_VertexID) {
     V v;
     v.pos = float4(id == 2 ? 3 : -1, id == 1 ? 3 : -1, 0, 1);
     v.uv = v.pos * float4(160, 15, 1, 1);
     v.a = v.uv;
     return v;
   }
*/
static const DWORD corners_vs_code[] = {
    0x43425844, 0xdd6d047f, 0xc53b6949, 0x5c2922e7, 0x84e03003, 0x00000001, 0x00000330, 0x00000005,
    0x00000034, 0x000000a0, 0x000000d4, 0x00000140, 0x00000294, 0x46454452, 0x00000064, 0x00000000,
    0x00000000, 0x00000000, 0x0000003c, 0xfffe0500, 0x00000100, 0x0000003c, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x7263694d, 0x666f736f,
    0x52282074, 0x4c482029, 0x53204c53, 0x65646168, 0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30,
    0x4e475349, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000006, 0x00000001,
    0x00000000, 0x00000101, 0x565f5653, 0x65747265, 0x00444978, 0x4e47534f, 0x00000064, 0x00000003,
    0x00000008, 0x00000050, 0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x0000000f, 0x00000053,
    0x00000000, 0x00000001, 0x00000003, 0x00000001, 0x0000000f, 0x0000005f, 0x00000000, 0x00000000,
    0x00000003, 0x00000002, 0x0000000f, 0x53005655, 0x6f505f56, 0x69746973, 0x41006e6f, 0xababab00,
    0x58454853, 0x0000014c, 0x00010050, 0x00000053, 0x0100086a, 0x04000060, 0x00101012, 0x00000000,
    0x00000006, 0x03000065, 0x001020f2, 0x00000000, 0x04000067, 0x001020f2, 0x00000001, 0x00000001,
    0x03000065, 0x001020f2, 0x00000002, 0x02000068, 0x00000002, 0x0a000020, 0x00100032, 0x00000000,
    0x00101006, 0x00000000, 0x00004002, 0x00000002, 0x00000001, 0x00000000, 0x00000000, 0x0f000037,
    0x00100032, 0x00000000, 0x00100046, 0x00000000, 0x00004002, 0x00000003, 0x00000003, 0x00000000,
    0x00000000, 0x00004002, 0xffffffff, 0xffffffff, 0x00000000, 0x00000000, 0x0500002b, 0x00100032,
    0x00000000, 0x00100046, 0x00000000, 0x08000036, 0x001000c2, 0x00000000, 0x00004002, 0x00000000,
    0x00000000, 0x00000000, 0x3f800000, 0x0a000038, 0x001000f2, 0x00000001, 0x00100e46, 0x00000000,
    0x00004002, 0x43200000, 0x41700000, 0x3f800000, 0x3f800000, 0x05000036, 0x001020f2, 0x00000001,
    0x00100e46, 0x00000000, 0x05000036, 0x001020f2, 0x00000000, 0x00100e46, 0x00000001, 0x05000036,
    0x001020f2, 0x00000002, 0x00100e46, 0x00000001, 0x0100003e, 0x54415453, 0x00000094, 0x00000009,
    0x00000002, 0x00000000, 0x00000004, 0x00000001, 0x00000001, 0x00000000, 0x00000001, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000004, 0x00000001, 0x00000001, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000,
};

/* The pixels of an odd column write the first target, those of an odd row the second one
   struct V { float4 uv : UV; float4 pos : SV_Position; };
   void main(V v, out float4 first : SV_Target0, out float4 second : SV_Target1) {
     const uint2 at = uint2(v.pos.xy);
     [branch] if (at.x & 1)
       first = float4(1, 2, 3, 4);
     [branch] if (at.y & 1)
       second = float4(5, 6, 7, 8);
   }
*/
static const DWORD unset_ps_code[] = {
    0x43425844, 0xd3642f90, 0x76d954c4, 0x7a6b8fea, 0x3f6bd997, 0x00000001, 0x000002bc, 0x00000005,
    0x00000034, 0x000000a0, 0x000000f0, 0x0000013c, 0x00000220, 0x46454452, 0x00000064, 0x00000000,
    0x00000000, 0x00000000, 0x0000003c, 0xffff0500, 0x00000100, 0x0000003c, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x7263694d, 0x666f736f,
    0x52282074, 0x4c482029, 0x53204c53, 0x65646168, 0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30,
    0x4e475349, 0x00000048, 0x00000002, 0x00000008, 0x00000038, 0x00000000, 0x00000000, 0x00000003,
    0x00000000, 0x0000000f, 0x0000003b, 0x00000000, 0x00000001, 0x00000003, 0x00000001, 0x0000030f,
    0x53005655, 0x6f505f56, 0x69746973, 0xab006e6f, 0x4e47534f, 0x00000044, 0x00000002, 0x00000008,
    0x00000038, 0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x0000000f, 0x00000038, 0x00000001,
    0x00000000, 0x00000003, 0x00000001, 0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x58454853,
    0x000000dc, 0x00000050, 0x00000037, 0x0100086a, 0x04002064, 0x00101032, 0x00000001, 0x00000001,
    0x03000065, 0x001020f2, 0x00000000, 0x03000065, 0x001020f2, 0x00000001, 0x02000068, 0x00000001,
    0x0500001c, 0x00100032, 0x00000000, 0x00101046, 0x00000001, 0x0a000001, 0x00100032, 0x00000000,
    0x00100046, 0x00000000, 0x00004002, 0x00000001, 0x00000001, 0x00000000, 0x00000000, 0x0304001f,
    0x0010000a, 0x00000000, 0x08000036, 0x001020f2, 0x00000000, 0x00004002, 0x3f800000, 0x40000000,
    0x40400000, 0x40800000, 0x01000015, 0x0304001f, 0x0010001a, 0x00000000, 0x08000036, 0x001020f2,
    0x00000001, 0x00004002, 0x40a00000, 0x40c00000, 0x40e00000, 0x41000000, 0x01000015, 0x0100003e,
    0x54415453, 0x00000094, 0x00000009, 0x00000001, 0x00000000, 0x00000003, 0x00000000, 0x00000000,
    0x00000001, 0x00000001, 0x00000002, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000002, 0x00000000, 0x00000001,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
};

/* The pixels of a quad whose bits its number has return early
   struct V { float4 uv : UV; float4 pos : SV_Position; };
   RWStructuredBuffer<float2> shown : register(u1);
   float4 main(V v) : SV_Target {
     const uint2 at = uint2(v.pos.xy);
     [branch] if (at.x >> 1 >> ((at.x & 1) + 2 * at.y) & 1)
       return 0;
     shown[at.y * 32 + at.x] = float2(ddx_fine(v.uv.x), ddy_fine(v.uv.y));
     return 1;
   }
*/
static const DWORD leave_ps_code[] = {
    0x43425844, 0x6fe647ef, 0xff37d9a6, 0x8f8e9d41, 0xa9975830, 0x00000001, 0x00000420, 0x00000005,
    0x00000034, 0x0000013c, 0x0000018c, 0x000001c0, 0x00000384, 0x46454452, 0x00000100, 0x00000001,
    0x00000064, 0x00000001, 0x0000003c, 0xffff0500, 0x00000100, 0x000000d8, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x0000005c, 0x00000006,
    0x00000006, 0x00000001, 0x00000008, 0x00000001, 0x00000001, 0x00000001, 0x776f6873, 0xabab006e,
    0x0000005c, 0x00000001, 0x0000007c, 0x00000008, 0x00000000, 0x00000003, 0x000000a4, 0x00000000,
    0x00000008, 0x00000002, 0x000000b4, 0x00000000, 0xffffffff, 0x00000000, 0xffffffff, 0x00000000,
    0x656c4524, 0x746e656d, 0x6f6c6600, 0x00327461, 0x00030001, 0x00020001, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x000000ad, 0x7263694d, 0x666f736f, 0x52282074,
    0x4c482029, 0x53204c53, 0x65646168, 0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30, 0x4e475349,
    0x00000048, 0x00000002, 0x00000008, 0x00000038, 0x00000000, 0x00000000, 0x00000003, 0x00000000,
    0x0000030f, 0x0000003b, 0x00000000, 0x00000001, 0x00000003, 0x00000001, 0x0000030f, 0x53005655,
    0x6f505f56, 0x69746973, 0xab006e6f, 0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020,
    0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x0000000f, 0x545f5653, 0x65677261, 0xabab0074,
    0x58454853, 0x000001bc, 0x00000050, 0x0000006f, 0x0100086a, 0x0400009e, 0x0011e000, 0x00000001,
    0x00000008, 0x03001062, 0x00101032, 0x00000000, 0x04002064, 0x00101032, 0x00000001, 0x00000001,
    0x03000065, 0x001020f2, 0x00000000, 0x02000068, 0x00000002, 0x0500001c, 0x00100032, 0x00000000,
    0x00101046, 0x00000001, 0x07000055, 0x00100042, 0x00000000, 0x0010000a, 0x00000000, 0x00004001,
    0x00000001, 0x0b00008c, 0x00100082, 0x00000000, 0x00004001, 0x0000001f, 0x00004001, 0x00000001,
    0x0010001a, 0x00000000, 0x0010000a, 0x00000000, 0x07000055, 0x00100042, 0x00000000, 0x0010002a,
    0x00000000, 0x0010003a, 0x00000000, 0x07000001, 0x00100042, 0x00000000, 0x0010002a, 0x00000000,
    0x00004001, 0x00000001, 0x0304001f, 0x0010002a, 0x00000000, 0x08000036, 0x001020f2, 0x00000000,
    0x00004002, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x0100003e, 0x01000015, 0x07000029,
    0x00100022, 0x00000000, 0x0010001a, 0x00000000, 0x00004001, 0x00000005, 0x0700001e, 0x00100012,
    0x00000000, 0x0010000a, 0x00000000, 0x0010001a, 0x00000000, 0x0500007b, 0x00100012, 0x00000001,
    0x0010100a, 0x00000000, 0x0500007d, 0x00100022, 0x00000001, 0x0010101a, 0x00000000, 0x090000a8,
    0x0011e032, 0x00000001, 0x0010000a, 0x00000000, 0x00004001, 0x00000000, 0x00100046, 0x00000001,
    0x08000036, 0x001020f2, 0x00000000, 0x00004002, 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000,
    0x0100003e, 0x54415453, 0x00000094, 0x00000010, 0x00000002, 0x00000000, 0x00000003, 0x00000002,
    0x00000002, 0x00000003, 0x00000002, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000002, 0x00000000,
    0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001,
};

/* Two samplers with a nearest mip filter, at LODs in steps of 1/64
   Texture2D<float> image : register(t0);
   SamplerState plain : register(s0);
   SamplerState clamped : register(s1);
   RWStructuredBuffer<float2> mips : register(u0);
   [numthreads(64, 1, 1)] void main(uint i : SV_DispatchThreadID) {
     mips[i] = float2(image.SampleLevel(plain, 0.5, i / 64.0), image.SampleLevel(clamped, 0.5, i / 64.0));
   }
*/
static const DWORD mips_cs_code[] = {
    0x43425844, 0x90610925, 0x1ce18674, 0xaab2f04d, 0x733a7053, 0x00000001, 0x000003a8, 0x00000005,
    0x00000034, 0x000001b0, 0x000001c0, 0x000001d0, 0x0000030c, 0x46454452, 0x00000174, 0x00000001,
    0x000000d8, 0x00000004, 0x0000003c, 0x43530500, 0x00000100, 0x0000014c, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x000000bc, 0x00000003,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x000000c2, 0x00000003,
    0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x00000001, 0x000000ca, 0x00000002,
    0x00000005, 0x00000004, 0xffffffff, 0x00000000, 0x00000001, 0x00000001, 0x000000d0, 0x00000006,
    0x00000006, 0x00000001, 0x00000008, 0x00000000, 0x00000001, 0x00000001, 0x69616c70, 0x6c63006e,
    0x65706d61, 0x6d690064, 0x00656761, 0x7370696d, 0xababab00, 0x000000d0, 0x00000001, 0x000000f0,
    0x00000008, 0x00000000, 0x00000003, 0x00000118, 0x00000000, 0x00000008, 0x00000002, 0x00000128,
    0x00000000, 0xffffffff, 0x00000000, 0xffffffff, 0x00000000, 0x656c4524, 0x746e656d, 0x6f6c6600,
    0x00327461, 0x00030001, 0x00020001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000121, 0x7263694d, 0x666f736f, 0x52282074, 0x4c482029, 0x53204c53, 0x65646168,
    0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30, 0x4e475349, 0x00000008, 0x00000000, 0x00000008,
    0x4e47534f, 0x00000008, 0x00000000, 0x00000008, 0x58454853, 0x00000134, 0x00050050, 0x0000004d,
    0x0100086a, 0x0300005a, 0x00106000, 0x00000000, 0x0300005a, 0x00106000, 0x00000001, 0x04001858,
    0x00107000, 0x00000000, 0x00005555, 0x0400009e, 0x0011e000, 0x00000000, 0x00000008, 0x0200005f,
    0x00020012, 0x02000068, 0x00000001, 0x0400009b, 0x00000040, 0x00000001, 0x00000001, 0x04000056,
    0x00100012, 0x00000000, 0x0002000a, 0x07000038, 0x00100012, 0x00000000, 0x0010000a, 0x00000000,
    0x00004001, 0x3c800000, 0x90000048, 0x800000c2, 0x00155543, 0x00100022, 0x00000000, 0x00004002,
    0x3f000000, 0x3f000000, 0x00000000, 0x00000000, 0x00107d26, 0x00000000, 0x00106000, 0x00000000,
    0x0010000a, 0x00000000, 0x90000048, 0x800000c2, 0x00155543, 0x00100042, 0x00000000, 0x00004002,
    0x3f000000, 0x3f000000, 0x00000000, 0x00000000, 0x00107c66, 0x00000000, 0x00106000, 0x00000001,
    0x0010000a, 0x00000000, 0x080000a8, 0x0011e032, 0x00000000, 0x0002000a, 0x00004001, 0x00000000,
    0x00100596, 0x00000000, 0x0100003e, 0x54415453, 0x00000094, 0x00000006, 0x00000001, 0x00000000,
    0x00000001, 0x00000001, 0x00000000, 0x00000000, 0x00000001, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000002, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000001,
};

#define CHAIN_SIZE 64
#define TEXTURE_LIMIT D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION

/* The device's factory and a window that is not shown, for the cases that make swap chains. */
static HRESULT get_factory(ID3D11Device *device, IDXGIFactory2 **factory, HWND *window)
{
    IDXGIAdapter *adapter = NULL;
    IDXGIDevice *dxgi = NULL;
    HRESULT hr;

    if (SUCCEEDED(hr = ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi))
        && SUCCEEDED(hr = IDXGIDevice_GetAdapter(dxgi, &adapter)))
        hr = IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory2, (void **)factory);
    if (adapter)
        IDXGIAdapter_Release(adapter);
    if (dxgi)
        IDXGIDevice_Release(dxgi);
    if (SUCCEEDED(hr) && !(*window = CreateWindowA("static", "dxmt swap chain", WS_POPUP, 0, 0, CHAIN_SIZE, CHAIN_SIZE,
                                                   NULL, NULL, NULL, NULL)))
        hr = HRESULT_FROM_WIN32(GetLastError());
    return hr;
}

/* Whether the swap chain has the size, format and buffers, and presents a buffer that carries the stamp. */
static BOOL chain_works(IDXGISwapChain1 *chain, UINT width, DXGI_FORMAT format, UINT buffers, UINT stamp)
{
    UINT stored = 0, size = sizeof(stored);
    ID3D11Texture2D *buffer = NULL;
    DXGI_SWAP_CHAIN_DESC1 desc;

    /* A swap chain that lost its buffer can crash in GetBuffer, so its description comes first. */
    if (FAILED(IDXGISwapChain1_GetDesc1(chain, &desc)) || desc.Width != width || desc.Height != CHAIN_SIZE
        || desc.Format != format || desc.BufferCount != buffers
        || FAILED(IDXGISwapChain1_GetBuffer(chain, 0, &IID_ID3D11Texture2D, (void **)&buffer)))
        return FALSE;
    ID3D11Texture2D_GetPrivateData(buffer, &tracker_key, &size, &stored);
    ID3D11Texture2D_Release(buffer);
    return stored == stamp && SUCCEEDED(IDXGISwapChain1_Present(chain, 0, 0));
}

static int check_failed_resize(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const DXGI_SWAP_EFFECT effects[] = {DXGI_SWAP_EFFECT_DISCARD, DXGI_SWAP_EFFECT_FLIP_DISCARD};
    static const struct
    {
        const char *what;
        UINT width, height;
        DXGI_FORMAT format;
    } refused[] = {
        {"to 16385 wide", TEXTURE_LIMIT + 1, CHAIN_SIZE, DXGI_FORMAT_UNKNOWN},
        {"to 16385 high in another format", CHAIN_SIZE, TEXTURE_LIMIT + 1, DXGI_FORMAT_R10G10B10A2_UNORM},
        {"to BC1", CHAIN_SIZE, CHAIN_SIZE, DXGI_FORMAT_BC1_UNORM},
    };
    IDXGIFactory2 *factory = NULL;
    UINT e, i, bad = 0;
    HWND window = NULL;
    HRESULT hr;

    if (FAILED(hr = get_factory(device, &factory, &window)))
    {
        printf(PREFIX "failed-resize: setup failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    for (e = 0; e < ARRAYSIZE(effects); e++)
    {
        DXGI_SWAP_CHAIN_DESC1 desc = {.Width = TEXTURE_LIMIT + 1, .Height = CHAIN_SIZE,
                                      .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
                                      .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2,
                                      .SwapEffect = effects[e]};
        IDXGISwapChain1 *chain = NULL;
        ID3D11Texture2D *buffer = NULL;
        UINT stamp = e + 1;
        BOOL works = TRUE;

        hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)device, window, &desc, NULL, NULL, &chain);
        printf(PREFIX "failed-resize: effect %u, a swap chain 16385 wide: %#lx\n", effects[e], (unsigned long)hr);
        bad += SUCCEEDED(hr);
        if (chain)
            IDXGISwapChain1_Release(chain);
        chain = NULL;
        desc.Width = CHAIN_SIZE;
        if (FAILED(hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)device, window, &desc, NULL, NULL,
                                                             &chain))
            || FAILED(hr = IDXGISwapChain1_GetBuffer(chain, 0, &IID_ID3D11Texture2D, (void **)&buffer))
            || FAILED(hr = ID3D11Texture2D_SetPrivateData(buffer, &tracker_key, sizeof(stamp), &stamp)))
        {
            printf(PREFIX "failed-resize: no swap chain, %#lx\n", (unsigned long)hr);
            return 3;
        }
        ID3D11Texture2D_Release(buffer);
        for (i = 0; i < ARRAYSIZE(refused) && works; i++)
        {
            hr = IDXGISwapChain1_ResizeBuffers(chain, 3, refused[i].width, refused[i].height, refused[i].format, 0);
            works = chain_works(chain, CHAIN_SIZE, DXGI_FORMAT_R8G8B8A8_UNORM, 2, stamp);
            printf(PREFIX "failed-resize: effect %u, a resize %s: %#lx, the swap chain is %s\n", effects[e],
                   refused[i].what, (unsigned long)hr, works ? "as before" : "broken");
            bad += SUCCEEDED(hr) || !works;
        }
        if (works)
        {
            hr = IDXGISwapChain1_ResizeBuffers(chain, 3, 2 * CHAIN_SIZE, CHAIN_SIZE, DXGI_FORMAT_R10G10B10A2_UNORM, 0);
            works = chain_works(chain, 2 * CHAIN_SIZE, DXGI_FORMAT_R10G10B10A2_UNORM, 3, 0);
            printf(PREFIX "failed-resize: effect %u, an allowed resize: %#lx, the swap chain %s\n", effects[e],
                   (unsigned long)hr, works ? "has it" : "does not have it");
            bad += FAILED(hr) || !works;
        }
        /* A flip swap chain keeps the window until the context has let go of the buffer. */
        IDXGISwapChain1_Release(chain);
        ID3D11DeviceContext_ClearState(context);
        ID3D11DeviceContext_Flush(context);
    }
    printf(PREFIX "failed-resize check %s\n", bad ? "FAILED" : "ok");

    DestroyWindow(window);
    IDXGIFactory2_Release(factory);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

#define BUSY_RESIZES 60

static int check_held_buffer(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const DXGI_SWAP_EFFECT effects[] = {DXGI_SWAP_EFFECT_DISCARD, DXGI_SWAP_EFFECT_FLIP_DISCARD,
                                               DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL};
    static const char *const holders[] = {"the buffer", "a render target view", "a shader resource view",
                                          "the last buffer"};
    IDXGIFactory2 *factory = NULL;
    UINT e, i, bad = 0;
    HWND window = NULL;
    HRESULT hr;

    if (FAILED(hr = get_factory(device, &factory, &window)))
    {
        printf(PREFIX "held-buffer: setup failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    for (e = 0; e < ARRAYSIZE(effects); e++)
    {
        DXGI_SWAP_CHAIN_DESC1 desc = {.Width = CHAIN_SIZE, .Height = CHAIN_SIZE, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
                                      .SampleDesc = {1, 0},
                                      .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_SHADER_INPUT,
                                      .BufferCount = 2, .SwapEffect = effects[e]};
        /* Only the sequential effects give out another buffer than the first. */
        UINT count = effects[e] == DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL ? 4 : 3, stamp = e + 1;
        ID3D11RenderTargetView *rtv = NULL;
        ID3D11Texture2D *buffer = NULL;
        IDXGISwapChain1 *chain = NULL;
        BOOL works = TRUE;

        if (FAILED(hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)device, window, &desc, NULL, NULL,
                                                             &chain)))
        {
            printf(PREFIX "held-buffer: no swap chain, %#lx\n", (unsigned long)hr);
            return 3;
        }
        /* Each holder is the only one while it is there. */
        for (i = 0; i < count && works; i++)
        {
            IUnknown *held = NULL;

            hr = IDXGISwapChain1_GetBuffer(chain, i == 3, &IID_ID3D11Texture2D, (void **)&buffer);
            if (SUCCEEDED(hr) && i < 3)
                hr = ID3D11Texture2D_SetPrivateData(buffer, &tracker_key, sizeof(stamp), &stamp);
            if (SUCCEEDED(hr) && i == 1)
                hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)buffer, NULL,
                                                         (ID3D11RenderTargetView **)&held);
            else if (SUCCEEDED(hr) && i == 2)
                hr = ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)buffer, NULL,
                                                           (ID3D11ShaderResourceView **)&held);
            if (FAILED(hr))
            {
                printf(PREFIX "held-buffer: %s failed, %#lx\n", holders[i], (unsigned long)hr);
                return 3;
            }
            if (held)
                ID3D11Texture2D_Release(buffer);
            else
                held = (IUnknown *)buffer;
            /* It stays bound after its release, which must not stop the resizes further down. */
            if (i == 1)
                ID3D11DeviceContext_OMSetRenderTargets(context, 1, (ID3D11RenderTargetView **)&held, NULL);
            hr = IDXGISwapChain1_ResizeBuffers(chain, 3, 2 * CHAIN_SIZE, CHAIN_SIZE, DXGI_FORMAT_UNKNOWN, 0);
            works = chain_works(chain, CHAIN_SIZE, DXGI_FORMAT_R8G8B8A8_UNORM, 2, stamp);
            if (hr != DXGI_ERROR_INVALID_CALL || !works)
            {
                printf(PREFIX "held-buffer: effect %u, a resize while %s is held: %#lx, the swap chain is %s\n",
                       effects[e], holders[i], (unsigned long)hr, works ? "as before" : "changed");
                bad++;
            }
            IUnknown_Release(held);
        }
        if (works)
        {
            hr = IDXGISwapChain1_ResizeBuffers(chain, 3, 2 * CHAIN_SIZE, CHAIN_SIZE, DXGI_FORMAT_UNKNOWN, 0);
            works = chain_works(chain, 2 * CHAIN_SIZE, DXGI_FORMAT_R8G8B8A8_UNORM, 3, 0);
            printf(PREFIX "held-buffer: effect %u, a resize after all are released: %#lx, the swap chain %s\n",
                   effects[e], (unsigned long)hr, works ? "has it" : "does not have it");
            bad += FAILED(hr) || !works;
        }
        /* DXMT's own references to a buffer that its queue still writes and presents do not count. */
        for (i = 0; i < BUSY_RESIZES && works; i++)
        {
            const float color[4] = {i % 2, 0, 1, 1};

            if (FAILED(hr = IDXGISwapChain1_GetBuffer(chain, 0, &IID_ID3D11Texture2D, (void **)&buffer)))
                break;
            hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)buffer, NULL, &rtv);
            ID3D11Texture2D_Release(buffer);
            if (FAILED(hr))
                break;
            ID3D11DeviceContext_OMSetRenderTargets(context, 1, &rtv, NULL);
            ID3D11DeviceContext_ClearRenderTargetView(context, rtv, color);
            ID3D11RenderTargetView_Release(rtv);
            /* Behind a present, behind work that was submitted, and behind work that was not */
            if (i % 3 == 0)
                hr = IDXGISwapChain1_Present(chain, 0, 0);
            else if (i % 3 == 1)
                ID3D11DeviceContext_Flush(context);
            if (FAILED(hr) || FAILED(hr = IDXGISwapChain1_ResizeBuffers(chain, 0, CHAIN_SIZE + i % 5, CHAIN_SIZE,
                                                                        DXGI_FORMAT_UNKNOWN, 0)))
                break;
        }
        if (works)
        {
            printf(PREFIX "held-buffer: effect %u, %u of %u resizes behind work on the buffer: %#lx\n", effects[e], i,
                   BUSY_RESIZES, (unsigned long)hr);
            bad += i != BUSY_RESIZES;
        }
        IDXGISwapChain1_Release(chain);
        ID3D11DeviceContext_ClearState(context);
        ID3D11DeviceContext_Flush(context);
    }
    printf(PREFIX "held-buffer check %s\n", bad ? "FAILED" : "ok");

    DestroyWindow(window);
    IDXGIFactory2_Release(factory);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

static int check_frame_latency(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const UINT latencies[] = {0, 17, 1, 16};
    DXGI_SWAP_CHAIN_DESC1 desc = {.Width = CHAIN_SIZE, .Height = CHAIN_SIZE, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
                                  .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
                                  .BufferCount = 2, .SwapEffect = DXGI_SWAP_EFFECT_DISCARD,
                                  .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
    IDXGIFactory2 *factory = NULL;
    IDXGISwapChain1 *chain = NULL;
    UINT waitable, i, bad = 0;
    HWND window = NULL;
    HRESULT hr, want;

    if (FAILED(hr = get_factory(device, &factory, &window)))
    {
        printf(PREFIX "frame-latency: setup failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)device, window, &desc, NULL, NULL, &chain);
    printf(PREFIX "frame-latency: a waitable swap chain without a flip effect: %#lx\n", (unsigned long)hr);
    bad += hr != DXGI_ERROR_INVALID_CALL;
    if (chain)
        IDXGISwapChain1_Release(chain);

    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    for (waitable = 0; waitable < 2; waitable++)
    {
        IDXGISwapChain2 *chain2 = NULL;
        UINT latency = 77;
        HANDLE event;

        desc.Flags = waitable ? DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT : 0;
        chain = NULL;
        if (FAILED(hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)device, window, &desc, NULL, NULL,
                                                             &chain))
            || FAILED(hr = IDXGISwapChain1_QueryInterface(chain, &IID_IDXGISwapChain2, (void **)&chain2)))
        {
            printf(PREFIX "frame-latency: no swap chain, %#lx\n", (unsigned long)hr);
            return 3;
        }
        hr = IDXGISwapChain2_GetMaximumFrameLatency(chain2, &latency);
        printf(PREFIX "frame-latency: %s, GetMaximumFrameLatency: %#lx, %u\n", waitable ? "waitable" : "not waitable",
               (unsigned long)hr, latency);
        bad += waitable ? hr != S_OK || latency != 1 : hr != DXGI_ERROR_INVALID_CALL || latency != 77;
        for (i = 0; i < ARRAYSIZE(latencies); i++)
        {
            want = waitable && latencies[i] >= 1 && latencies[i] <= 16 ? S_OK : DXGI_ERROR_INVALID_CALL;
            hr = IDXGISwapChain2_SetMaximumFrameLatency(chain2, latencies[i]);
            if (hr == want)
                continue;
            printf(PREFIX "frame-latency: %s, SetMaximumFrameLatency(%u): %#lx, want %#lx\n",
                   waitable ? "waitable" : "not waitable", latencies[i], (unsigned long)hr, (unsigned long)want);
            bad++;
        }
        if ((event = IDXGISwapChain2_GetFrameLatencyWaitableObject(chain2)))
            CloseHandle(event);
        IDXGISwapChain2_Release(chain2);
        IDXGISwapChain1_Release(chain);
        ID3D11DeviceContext_ClearState(context);
        ID3D11DeviceContext_Flush(context);
    }
    printf(PREFIX "frame-latency check %s\n", bad ? "FAILED" : "ok");

    DestroyWindow(window);
    IDXGIFactory2_Release(factory);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

#define BLANK_WAITS 10

static int check_vertical_blank(ID3D11Device *device, ID3D11DeviceContext *context)
{
    LARGE_INTEGER frequency, before, after;
    DEVMODEW mode = {.dmSize = sizeof(mode)};
    IDXGIAdapter *adapter = NULL;
    IDXGIOutput *output = NULL;
    IDXGIDevice *dxgi = NULL;
    DXGI_OUTPUT_DESC desc;
    double periods;
    HRESULT hr;
    int i, ok;

    if (FAILED(hr = ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi))
        || FAILED(hr = IDXGIDevice_GetAdapter(dxgi, &adapter)))
        return 3;
    if (FAILED(hr = IDXGIAdapter_EnumOutputs(adapter, 0, &output)) || FAILED(hr = IDXGIOutput_GetDesc(output, &desc))
        || !EnumDisplaySettingsW(desc.DeviceName, ENUM_CURRENT_SETTINGS, &mode) || mode.dmDisplayFrequency <= 1)
    {
        printf(PREFIX "vertical-blank check ok, skipped: no display with a refresh rate, %#lx\n", (unsigned long)hr);
        return 0;
    }
    /* The first wait ends anywhere in a refresh, and the ones behind it take a whole one each. */
    hr = IDXGIOutput_WaitForVBlank(output);
    QueryPerformanceCounter(&before);
    for (i = 0; i < BLANK_WAITS && SUCCEEDED(hr); i++)
        hr = IDXGIOutput_WaitForVBlank(output);
    QueryPerformanceCounter(&after);
    QueryPerformanceFrequency(&frequency);
    periods = (double)(after.QuadPart - before.QuadPart) / frequency.QuadPart * mode.dmDisplayFrequency;
    /* The mode has a rate cut off to whole Hz, so up to 1 Hz too low. */
    ok = SUCCEEDED(hr)
         && periods > (double)(BLANK_WAITS - 1) * mode.dmDisplayFrequency / (mode.dmDisplayFrequency + 1);
    printf(PREFIX "vertical-blank: %u waits returned %#lx after %.1f refreshes at %lu Hz\n", BLANK_WAITS,
           (unsigned long)hr, periods, mode.dmDisplayFrequency);
    printf(PREFIX "vertical-blank check %s\n", ok ? "ok" : "FAILED");

    IDXGIOutput_Release(output);
    IDXGIAdapter_Release(adapter);
    IDXGIDevice_Release(dxgi);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return !ok;
}

/* Maps a copy of the buffer. */
static HRESULT map_buffer(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11Buffer *buffer, UINT size,
                          ID3D11Buffer **staging, D3D11_MAPPED_SUBRESOURCE *map)
{
    HRESULT hr;

    if (FAILED(hr = create_buffer(device, size, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, staging)))
        return hr;
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)*staging, (ID3D11Resource *)buffer);
    return ID3D11DeviceContext_Map(context, (ID3D11Resource *)*staging, 0, D3D11_MAP_READ, 0, map);
}

/* Draws a triangle over two new targets with corners_vs_code, the pixel shader and, unless it is NULL, the view behind
   the first target, and maps a copy of each target. */
static HRESULT draw_triangle(ID3D11Device *device, ID3D11DeviceContext *context, const DWORD *vs_code, SIZE_T vs_size,
                             const DWORD *code, SIZE_T size, UINT width, UINT height, ID3D11UnorderedAccessView *uav,
                             ID3D11Texture2D **copies, D3D11_MAPPED_SUBRESOURCE *maps)
{
    D3D11_TEXTURE2D_DESC desc = {width, height, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT,
                                 D3D11_BIND_RENDER_TARGET, 0, 0};
    static const float before[4] = {9, 9, 9, 9};
    D3D11_VIEWPORT viewport = {0, 0, width, height, 0, 1};
    ID3D11RenderTargetView *rtvs[2] = {0};
    ID3D11Texture2D *targets[2] = {0};
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    HRESULT hr;
    UINT i;

    if (FAILED(hr = ID3D11Device_CreateVertexShader(device, vs_code, vs_size, NULL, &vs))
        || FAILED(hr = ID3D11Device_CreatePixelShader(device, code, size, NULL, &ps)))
        return hr;
    for (i = 0; i < 2; i++)
    {
        if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &targets[i]))
            || FAILED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)targets[i], NULL, &rtvs[i])))
            return hr;
        ID3D11DeviceContext_ClearRenderTargetView(context, rtvs[i], before);
    }
    ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);
    if (uav)
        ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(context, 1, rtvs, NULL, 1, 1, &uav, NULL);
    else
        ID3D11DeviceContext_OMSetRenderTargets(context, 2, rtvs, NULL);
    ID3D11DeviceContext_Draw(context, 3, 0);
    ID3D11DeviceContext_ClearState(context);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    for (i = 0; i < 2; i++)
    {
        if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &copies[i])))
            return hr;
        ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)copies[i], (ID3D11Resource *)targets[i]);
        if (FAILED(hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)copies[i], 0, D3D11_MAP_READ, 0, &maps[i])))
            return hr;
        ID3D11RenderTargetView_Release(rtvs[i]);
        ID3D11Texture2D_Release(targets[i]);
    }
    ID3D11PixelShader_Release(ps);
    ID3D11VertexShader_Release(vs);
    return S_OK;
}

static HRESULT draw_corners(ID3D11Device *device, ID3D11DeviceContext *context, const DWORD *code, SIZE_T size,
                            UINT width, UINT height, ID3D11UnorderedAccessView *uav, ID3D11Texture2D **copies,
                            D3D11_MAPPED_SUBRESOURCE *maps)
{
    return draw_triangle(device, context, corners_vs_code, sizeof(corners_vs_code), code, size, width, height, uav, copies,
                         maps);
}

#define UNSET_SIZE 4

static int check_unset_outputs(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const float written[2][4] = {{1, 2, 3, 4}, {5, 6, 7, 8}}, zeros[4];
    D3D11_MAPPED_SUBRESOURCE maps[2];
    ID3D11Texture2D *copies[2];
    UINT i, x, y, bad = 0;
    const float *got;
    HRESULT hr;

    if (FAILED(hr = draw_corners(device, context, unset_ps_code, sizeof(unset_ps_code), UNSET_SIZE, UNSET_SIZE, NULL,
                                 copies, maps)))
    {
        printf(PREFIX "unset-outputs: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    for (i = 0; i < 2; i++)
    {
        for (y = 0; y < UNSET_SIZE; y++)
        {
            for (x = 0; x < UNSET_SIZE; x++)
            {
                got = (const float *)((const char *)maps[i].pData + y * maps[i].RowPitch) + 4 * x;
                if (!memcmp(got, (i ? y : x) & 1 ? written[i] : zeros, sizeof(zeros)))
                    continue;
                if (!bad++)
                    printf(PREFIX "unset-outputs: target %u, pixel %u, %u, which is %s: %g %g %g %g\n", i, x, y,
                           (i ? y : x) & 1 ? "written" : "not written", got[0], got[1], got[2], got[3]);
            }
        }
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)copies[i], 0);
        ID3D11Texture2D_Release(copies[i]);
    }
    printf(PREFIX "unset-outputs: %u of %u values wrong\n", bad, 2 * UNSET_SIZE * UNSET_SIZE);
    printf(PREFIX "unset-outputs check %s\n", bad ? "FAILED" : "ok");
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

static BOOL is_near(float got, float want)
{
    return got > want - 0.0625f && got < want + 0.0625f;
}

#define QUAD_PIXELS 64

static int check_quad_derivatives(ID3D11Device *device, ID3D11DeviceContext *context)
{
    ID3D11Buffer *buffer = NULL, *staging = NULL;
    ID3D11UnorderedAccessView *uav = NULL;
    D3D11_MAPPED_SUBRESOURCE map, maps[2];
    ID3D11Texture2D *copies[2];
    UINT x, y, left, bad = 0;
    const float *got;
    HRESULT hr;

    if (FAILED(hr = create_uav(device, QUAD_PIXELS * 8, 8, DXGI_FORMAT_UNKNOWN, QUAD_PIXELS, 0, &buffer, &uav))
        || FAILED(hr = draw_corners(device, context, leave_ps_code, sizeof(leave_ps_code), QUAD_PIXELS / 2, 2, uav,
                                    copies, maps))
        || FAILED(hr = map_buffer(device, context, buffer, QUAD_PIXELS * 8, &staging, &map)))
    {
        printf(PREFIX "quad-derivatives: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    for (y = 0; y < 2; y++)
    {
        for (x = 0; x < QUAD_PIXELS / 2; x++)
        {
            got = (const float *)map.pData + 2 * (y * QUAD_PIXELS / 2 + x);
            left = (x / 2) >> ((x & 1) + 2 * y) & 1;
            if (left ? !got[0] && !got[1] : is_near(got[0], 10) && is_near(got[1], -15))
                continue;
            if (!bad++)
                printf(PREFIX "quad-derivatives: pixel %u of quad %#x: %g %g, want %s\n", (x & 1) + 2 * y, x / 2, got[0],
                       got[1], left ? "0 0" : "10 -15");
        }
    }
    printf(PREFIX "quad-derivatives: %u of %u pixels wrong\n", bad, QUAD_PIXELS);
    printf(PREFIX "quad-derivatives check %s\n", bad ? "FAILED" : "ok");
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
    for (x = 0; x < 2; x++)
    {
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)copies[x], 0);
        ID3D11Texture2D_Release(copies[x]);
    }
    ID3D11Buffer_Release(staging);
    ID3D11UnorderedAccessView_Release(uav);
    ID3D11Buffer_Release(buffer);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

#define ROUND_SIZE 16
#define ROUND_MIPS 5
#define ROUND_LODS (64 * ROUND_MIPS)

static int check_mip_rounding(ID3D11Device *device, ID3D11DeviceContext *context)
{
    D3D11_TEXTURE2D_DESC desc = {ROUND_SIZE, ROUND_SIZE, ROUND_MIPS, 1, DXGI_FORMAT_R32_FLOAT, {1, 0},
                                 D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_SAMPLER_DESC sampler = {.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT, .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
                                  .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
                                  .MaxAnisotropy = 1, .ComparisonFunc = D3D11_COMPARISON_NEVER,
                                  .MaxLOD = D3D11_FLOAT32_MAX};
    static float texels[ROUND_MIPS][ROUND_SIZE * ROUND_SIZE];
    ID3D11Buffer *buffer = NULL, *staging = NULL;
    D3D11_SUBRESOURCE_DATA data[ROUND_MIPS];
    ID3D11ShaderResourceView *srv = NULL;
    ID3D11UnorderedAccessView *uav = NULL;
    ID3D11SamplerState *samplers[2] = {0};
    ID3D11ComputeShader *cs = NULL;
    ID3D11Texture2D *image = NULL;
    D3D11_MAPPED_SUBRESOURCE map;
    UINT i, lod, bad = 0;
    HRESULT hr;

    for (i = 0; i < ROUND_MIPS; i++)
    {
        for (lod = 0; lod < ROUND_SIZE * ROUND_SIZE; lod++)
            texels[i][lod] = i;
        data[i] = (D3D11_SUBRESOURCE_DATA){texels[i], ROUND_SIZE * sizeof(float), 0};
    }
    if (SUCCEEDED(hr = ID3D11Device_CreateSamplerState(device, &sampler, &samplers[0])))
    {
        sampler.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sampler.MipLODBias = 0.5f;
        sampler.MinLOD = 1.5f;
        sampler.MaxLOD = 3.5f;
        hr = ID3D11Device_CreateSamplerState(device, &sampler, &samplers[1]);
    }
    if (FAILED(hr) || FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, data, &image))
        || FAILED(hr = ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)image, NULL, &srv))
        || FAILED(hr = ID3D11Device_CreateComputeShader(device, mips_cs_code, sizeof(mips_cs_code), NULL, &cs))
        || FAILED(hr = create_uav(device, ROUND_LODS * 8, 8, DXGI_FORMAT_UNKNOWN, ROUND_LODS, 0, &buffer, &uav)))
    {
        printf(PREFIX "mip-rounding: setup failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    ID3D11DeviceContext_CSSetShader(context, cs, NULL, 0);
    ID3D11DeviceContext_CSSetShaderResources(context, 0, 1, &srv);
    ID3D11DeviceContext_CSSetSamplers(context, 0, 2, samplers);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &uav, NULL);
    ID3D11DeviceContext_Dispatch(context, ROUND_LODS / 64, 1, 1);
    ID3D11DeviceContext_ClearState(context);
    if (FAILED(hr = map_buffer(device, context, buffer, ROUND_LODS * 8, &staging, &map)))
        return 3;
    for (i = 0; i < 2 * ROUND_LODS; i++)
    {
        /* In 64ths of a mip */
        UINT at = i / 2, clamped = i & 1, want;
        float got = ((const float *)map.pData)[i];

        lod = clamped ? max(min(at + 32, 224), 96) : min(at, 64 * (ROUND_MIPS - 1));
        want = (lod + 32) / 64;
        if (got == want)
            continue;
        if (!bad++)
            printf(PREFIX "mip-rounding: the %s sampler reads mip %g at LOD %g, want %u\n", clamped ? "clamped" : "plain",
                   got, at / 64.0, want);
    }
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
    printf(PREFIX "mip-rounding: %u of %u samples wrong\n", bad, 2 * ROUND_LODS);
    printf(PREFIX "mip-rounding check %s\n", bad ? "FAILED" : "ok");

    ID3D11Buffer_Release(staging);
    ID3D11UnorderedAccessView_Release(uav);
    ID3D11Buffer_Release(buffer);
    ID3D11ComputeShader_Release(cs);
    ID3D11ShaderResourceView_Release(srv);
    ID3D11Texture2D_Release(image);
    ID3D11SamplerState_Release(samplers[0]);
    ID3D11SamplerState_Release(samplers[1]);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

/* One footprint of four texels in each direction, through two samplers
   struct V { float4 uv : UV; float4 pos : SV_Position; };
   Texture2D<float> image : register(t0);
   SamplerState samplers[2] : register(s0);
   float4 read(SamplerState s, float2 at) {
     return float4(image.SampleGrad(s, at, float2(0.25, 0), float2(0, 0.25)), image.Sample(s, at),
                   image.CalculateLevelOfDetail(s, at), image.CalculateLevelOfDetailUnclamped(s, at));
   }
   void main(V v, out float4 first : SV_Target0, out float4 second : SV_Target1) {
     const float2 at = v.uv.xy / float2(40, 60);
     first = read(samplers[0], at);
     second = read(samplers[1], at);
   }
*/
static const DWORD bias_ps_code[] = {
    0x43425844, 0x5ca95401, 0x0f19c650, 0x4ae4f0f9, 0x76129329, 0x00000001, 0x000004cc, 0x00000005,
    0x00000034, 0x00000120, 0x00000170, 0x000001bc, 0x00000430, 0x46454452, 0x000000e4, 0x00000000,
    0x00000000, 0x00000003, 0x0000003c, 0xffff0500, 0x00000100, 0x000000ba, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x0000009c, 0x00000003,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x000000a8, 0x00000003,
    0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x00000001, 0x000000b4, 0x00000002,
    0x00000005, 0x00000004, 0xffffffff, 0x00000000, 0x00000001, 0x00000001, 0x706d6173, 0x7372656c,
    0x005d305b, 0x706d6173, 0x7372656c, 0x005d315b, 0x67616d69, 0x694d0065, 0x736f7263, 0x2074666f,
    0x20295228, 0x4c534c48, 0x61685320, 0x20726564, 0x706d6f43, 0x72656c69, 0x2e303120, 0xabab0031,
    0x4e475349, 0x00000048, 0x00000002, 0x00000008, 0x00000038, 0x00000000, 0x00000000, 0x00000003,
    0x00000000, 0x0000030f, 0x0000003b, 0x00000000, 0x00000001, 0x00000003, 0x00000001, 0x0000000f,
    0x53005655, 0x6f505f56, 0x69746973, 0xab006e6f, 0x4e47534f, 0x00000044, 0x00000002, 0x00000008,
    0x00000038, 0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x0000000f, 0x00000038, 0x00000001,
    0x00000000, 0x00000003, 0x00000001, 0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x58454853,
    0x0000026c, 0x00000050, 0x0000009b, 0x0100086a, 0x0300005a, 0x00106000, 0x00000000, 0x0300005a,
    0x00106000, 0x00000001, 0x04001858, 0x00107000, 0x00000000, 0x00005555, 0x03001062, 0x00101032,
    0x00000000, 0x03000065, 0x001020f2, 0x00000000, 0x03000065, 0x001020f2, 0x00000001, 0x02000068,
    0x00000001, 0x0a000038, 0x00100032, 0x00000000, 0x00101046, 0x00000000, 0x00004002, 0x3ccccccd,
    0x3c888889, 0x00000000, 0x00000000, 0x95000049, 0x800000c2, 0x00155543, 0x00100042, 0x00000000,
    0x00100046, 0x00000000, 0x00107c96, 0x00000000, 0x00106000, 0x00000000, 0x00004002, 0x3e800000,
    0x00000000, 0x00000000, 0x00000000, 0x00004002, 0x00000000, 0x3e800000, 0x00000000, 0x00000000,
    0x05000036, 0x00102012, 0x00000000, 0x0010002a, 0x00000000, 0x8b000045, 0x800000c2, 0x00155543,
    0x00100042, 0x00000000, 0x00100046, 0x00000000, 0x00107c96, 0x00000000, 0x00106000, 0x00000000,
    0x05000036, 0x00102022, 0x00000000, 0x0010002a, 0x00000000, 0x0900006c, 0x00102042, 0x00000000,
    0x00100046, 0x00000000, 0x0010700a, 0x00000000, 0x00106000, 0x00000000, 0x0900006c, 0x00102082,
    0x00000000, 0x00100046, 0x00000000, 0x0010701a, 0x00000000, 0x00106000, 0x00000000, 0x95000049,
    0x800000c2, 0x00155543, 0x00100042, 0x00000000, 0x00100046, 0x00000000, 0x00107c96, 0x00000000,
    0x00106000, 0x00000001, 0x00004002, 0x3e800000, 0x00000000, 0x00000000, 0x00000000, 0x00004002,
    0x00000000, 0x3e800000, 0x00000000, 0x00000000, 0x05000036, 0x00102012, 0x00000001, 0x0010002a,
    0x00000000, 0x8b000045, 0x800000c2, 0x00155543, 0x00100042, 0x00000000, 0x00100046, 0x00000000,
    0x00107c96, 0x00000000, 0x00106000, 0x00000001, 0x05000036, 0x00102022, 0x00000001, 0x0010002a,
    0x00000000, 0x0900006c, 0x00102042, 0x00000001, 0x00100046, 0x00000000, 0x0010700a, 0x00000000,
    0x00106000, 0x00000001, 0x0900006c, 0x00102082, 0x00000001, 0x00100046, 0x00000000, 0x0010701a,
    0x00000000, 0x00106000, 0x00000001, 0x0100003e, 0x54415453, 0x00000094, 0x0000000e, 0x00000001,
    0x00000000, 0x00000003, 0x00000001, 0x00000000, 0x00000000, 0x00000001, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000002, 0x00000000, 0x00000000, 0x00000000,
    0x00000002, 0x00000004, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000004, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000,
};

/* The triangle with two outputs that fxc puts into one register
   struct V { float4 uv : UV; float4 pos : SV_Position; float2 a : A; float2 b : B; };
   V main(uint id : SV_VertexID) {
     V v;
     v.pos = float4(id == 2 ? 3 : -1, id == 1 ? 3 : -1, 0, 1);
     v.uv = v.pos * float4(160, 15, 1, 1);
     v.a = v.pos.xy * float2(160, 15);
     v.b = v.pos.xy * float2(-320, 30);
     return v;
   }
*/
static const DWORD packed_vs_code[] = {
    0x43425844, 0x96867926, 0xe8746285, 0x273d287c, 0xff064b78, 0x00000001, 0x00000354, 0x00000005,
    0x00000034, 0x000000a0, 0x000000d4, 0x00000158, 0x000002b8, 0x46454452, 0x00000064, 0x00000000,
    0x00000000, 0x00000000, 0x0000003c, 0xfffe0500, 0x00000100, 0x0000003c, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x7263694d, 0x666f736f,
    0x52282074, 0x4c482029, 0x53204c53, 0x65646168, 0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30,
    0x4e475349, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000006, 0x00000001,
    0x00000000, 0x00000101, 0x565f5653, 0x65747265, 0x00444978, 0x4e47534f, 0x0000007c, 0x00000004,
    0x00000008, 0x00000068, 0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x0000000f, 0x0000006b,
    0x00000000, 0x00000001, 0x00000003, 0x00000001, 0x0000000f, 0x00000077, 0x00000000, 0x00000000,
    0x00000003, 0x00000002, 0x00000c03, 0x00000079, 0x00000000, 0x00000000, 0x00000003, 0x00000002,
    0x0000030c, 0x53005655, 0x6f505f56, 0x69746973, 0x41006e6f, 0xab004200, 0x58454853, 0x00000158,
    0x00010050, 0x00000056, 0x0100086a, 0x04000060, 0x00101012, 0x00000000, 0x00000006, 0x03000065,
    0x001020f2, 0x00000000, 0x04000067, 0x001020f2, 0x00000001, 0x00000001, 0x03000065, 0x00102032,
    0x00000002, 0x03000065, 0x001020c2, 0x00000002, 0x02000068, 0x00000001, 0x0a000020, 0x00100032,
    0x00000000, 0x00101006, 0x00000000, 0x00004002, 0x00000002, 0x00000001, 0x00000000, 0x00000000,
    0x0f000037, 0x00100032, 0x00000000, 0x00100046, 0x00000000, 0x00004002, 0x00000003, 0x00000003,
    0x00000000, 0x00000000, 0x00004002, 0xffffffff, 0xffffffff, 0x00000000, 0x00000000, 0x0500002b,
    0x00100032, 0x00000000, 0x00100046, 0x00000000, 0x08000036, 0x001000c2, 0x00000000, 0x00004002,
    0x00000000, 0x00000000, 0x00000000, 0x3f800000, 0x0a000038, 0x001020f2, 0x00000000, 0x00100e46,
    0x00000000, 0x00004002, 0x43200000, 0x41700000, 0x3f800000, 0x3f800000, 0x05000036, 0x001020f2,
    0x00000001, 0x00100e46, 0x00000000, 0x0a000038, 0x001020f2, 0x00000002, 0x00100446, 0x00000000,
    0x00004002, 0x43200000, 0x41700000, 0xc3a00000, 0x41f00000, 0x0100003e, 0x54415453, 0x00000094,
    0x00000008, 0x00000001, 0x00000000, 0x00000005, 0x00000002, 0x00000001, 0x00000000, 0x00000001,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000002, 0x00000001, 0x00000001, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
};

/* Two inputs of one register
   struct V { float4 uv : UV; float4 pos : SV_Position; float2 a : A; float2 b : B; };
   void main(V v, out float4 first : SV_Target0, out float4 second : SV_Target1) {
     first = float4(EvaluateAttributeSnapped(v.a, int2(4, -4)) - v.a, EvaluateAttributeSnapped(v.b, int2(4, -4)) - v.b);
     second = float4(EvaluateAttributeCentroid(v.a) - v.a, EvaluateAttributeAtSample(v.b, 0) - v.b);
   }
*/
static const DWORD packed_ps_code[] = {
    0x43425844, 0xe1b52ef3, 0x03e24d34, 0x1138071c, 0xa804f532, 0x00000001, 0x0000035c, 0x00000005,
    0x00000034, 0x000000a0, 0x00000124, 0x00000170, 0x000002c0, 0x46454452, 0x00000064, 0x00000000,
    0x00000000, 0x00000000, 0x0000003c, 0xffff0500, 0x00000100, 0x0000003c, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x7263694d, 0x666f736f,
    0x52282074, 0x4c482029, 0x53204c53, 0x65646168, 0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30,
    0x4e475349, 0x0000007c, 0x00000004, 0x00000008, 0x00000068, 0x00000000, 0x00000000, 0x00000003,
    0x00000000, 0x0000000f, 0x0000006b, 0x00000000, 0x00000001, 0x00000003, 0x00000001, 0x0000000f,
    0x00000077, 0x00000000, 0x00000000, 0x00000003, 0x00000002, 0x00000303, 0x00000079, 0x00000000,
    0x00000000, 0x00000003, 0x00000002, 0x00000c0c, 0x53005655, 0x6f505f56, 0x69746973, 0x41006e6f,
    0xab004200, 0x4e47534f, 0x00000044, 0x00000002, 0x00000008, 0x00000038, 0x00000000, 0x00000000,
    0x00000003, 0x00000000, 0x0000000f, 0x00000038, 0x00000001, 0x00000000, 0x00000003, 0x00000001,
    0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x58454853, 0x00000148, 0x00000050, 0x00000052,
    0x0100086a, 0x03001062, 0x00101032, 0x00000002, 0x03001062, 0x001010c2, 0x00000002, 0x03000065,
    0x001020f2, 0x00000000, 0x03000065, 0x001020f2, 0x00000001, 0x02000068, 0x00000001, 0x0a0000cb,
    0x00100032, 0x00000000, 0x00101046, 0x00000002, 0x00004002, 0x00000004, 0xfffffffc, 0x00000000,
    0x00000000, 0x08000000, 0x00102032, 0x00000000, 0x00100046, 0x00000000, 0x80101046, 0x00000041,
    0x00000002, 0x0a0000cb, 0x00100032, 0x00000000, 0x00101ae6, 0x00000002, 0x00004002, 0x00000004,
    0xfffffffc, 0x00000000, 0x00000000, 0x08000000, 0x001020c2, 0x00000000, 0x00100406, 0x00000000,
    0x80101ea6, 0x00000041, 0x00000002, 0x050000cd, 0x00100032, 0x00000000, 0x00101046, 0x00000002,
    0x08000000, 0x00102032, 0x00000001, 0x00100046, 0x00000000, 0x80101046, 0x00000041, 0x00000002,
    0x070000cc, 0x00100032, 0x00000000, 0x00101ae6, 0x00000002, 0x00004001, 0x00000000, 0x08000000,
    0x001020c2, 0x00000001, 0x00100406, 0x00000000, 0x80101ea6, 0x00000041, 0x00000002, 0x0100003e,
    0x54415453, 0x00000094, 0x00000009, 0x00000001, 0x00000000, 0x00000004, 0x00000004, 0x00000000,
    0x00000000, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
};

/* A centroid input and an evaluated centroid
   struct V { centroid float4 uv : UV; float4 pos : SV_Position; float4 a : A; };
   RWStructuredBuffer<float4> shown : register(u1);
   float4 main(V v) : SV_Target {
     shown[uint(v.pos.y) * 4 + uint(v.pos.x)] = float4(v.uv.xy, EvaluateAttributeCentroid(v.a).xy);
     return 1;
   }
*/
static const DWORD masked_ps_code[] = {
    0x43425844, 0xe1b39038, 0x6dc3fc48, 0x8fefab81, 0x4c5af7cd, 0x00000001, 0x00000394, 0x00000005,
    0x00000034, 0x0000013c, 0x000001a8, 0x000001dc, 0x000002f8, 0x46454452, 0x00000100, 0x00000001,
    0x00000064, 0x00000001, 0x0000003c, 0xffff0500, 0x00000100, 0x000000d8, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x0000005c, 0x00000006,
    0x00000006, 0x00000001, 0x00000010, 0x00000001, 0x00000001, 0x00000001, 0x776f6873, 0xabab006e,
    0x0000005c, 0x00000001, 0x0000007c, 0x00000010, 0x00000000, 0x00000003, 0x000000a4, 0x00000000,
    0x00000010, 0x00000002, 0x000000b4, 0x00000000, 0xffffffff, 0x00000000, 0xffffffff, 0x00000000,
    0x656c4524, 0x746e656d, 0x6f6c6600, 0x00347461, 0x00030001, 0x00040001, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x000000ad, 0x7263694d, 0x666f736f, 0x52282074,
    0x4c482029, 0x53204c53, 0x65646168, 0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30, 0x4e475349,
    0x00000064, 0x00000003, 0x00000008, 0x00000050, 0x00000000, 0x00000000, 0x00000003, 0x00000000,
    0x0000030f, 0x00000053, 0x00000000, 0x00000001, 0x00000003, 0x00000001, 0x0000030f, 0x0000005f,
    0x00000000, 0x00000000, 0x00000003, 0x00000002, 0x0000030f, 0x53005655, 0x6f505f56, 0x69746973,
    0x41006e6f, 0xababab00, 0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000,
    0x00000000, 0x00000003, 0x00000000, 0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x58454853,
    0x00000114, 0x00000050, 0x00000045, 0x0100086a, 0x0400009e, 0x0011e000, 0x00000001, 0x00000010,
    0x03001862, 0x00101032, 0x00000000, 0x04002064, 0x00101032, 0x00000001, 0x00000001, 0x03001062,
    0x00101032, 0x00000002, 0x03000065, 0x001020f2, 0x00000000, 0x02000068, 0x00000002, 0x0500001c,
    0x00100032, 0x00000000, 0x00101516, 0x00000001, 0x07000029, 0x00100012, 0x00000000, 0x0010000a,
    0x00000000, 0x00004001, 0x00000002, 0x0700001e, 0x00100012, 0x00000000, 0x0010001a, 0x00000000,
    0x0010000a, 0x00000000, 0x050000cd, 0x00100032, 0x00000001, 0x00101046, 0x00000002, 0x05000036,
    0x001000c2, 0x00000001, 0x00101406, 0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x0010000a,
    0x00000000, 0x00004001, 0x00000000, 0x001004e6, 0x00000001, 0x08000036, 0x001020f2, 0x00000000,
    0x00004002, 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000, 0x0100003e, 0x54415453, 0x00000094,
    0x00000008, 0x00000002, 0x00000000, 0x00000004, 0x00000000, 0x00000002, 0x00000000, 0x00000001,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000002, 0x00000000, 0x00000001, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001,
};

/* One footprint of four texels in each direction, and explicit mips, of three views of a texture
   struct V { float4 uv : UV; float4 pos : SV_Position; };
   Texture2D<float> image : register(t0);
   Texture2D<float> later : register(t1);
   Texture2D<float> early : register(t2);
   SamplerState trilinear : register(s0);
   void main(V v, out float4 first : SV_Target0, out float4 second : SV_Target1) {
     const float2 at = v.uv.xy / float2(40, 60);
     first = float4(image.Sample(trilinear, at), image.SampleLevel(trilinear, at, 0), image.Load(int3(0, 0, 1)),
                    image.Gather(trilinear, at).x);
     second = float4(later.SampleLevel(trilinear, at, 0), later.Load(int3(0, 0, 0)), early.SampleLevel(trilinear, at, 0),
                     image.Load(int3(0, 0, 3)));
   }
*/
static const DWORD clamp_ps_code[] = {
    0x43425844, 0x4a8a377c, 0x3ab8b726, 0x7cd52e2a, 0x9f2bc57b, 0x00000001, 0x0000052c, 0x00000005,
    0x00000034, 0x0000013c, 0x0000018c, 0x000001d8, 0x00000490, 0x46454452, 0x00000100, 0x00000000,
    0x00000000, 0x00000004, 0x0000003c, 0xffff0500, 0x00000100, 0x000000d8, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x000000bc, 0x00000003,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x000000c6, 0x00000002,
    0x00000005, 0x00000004, 0xffffffff, 0x00000000, 0x00000001, 0x00000001, 0x000000cc, 0x00000002,
    0x00000005, 0x00000004, 0xffffffff, 0x00000001, 0x00000001, 0x00000001, 0x000000d2, 0x00000002,
    0x00000005, 0x00000004, 0xffffffff, 0x00000002, 0x00000001, 0x00000001, 0x6c697274, 0x61656e69,
    0x6d690072, 0x00656761, 0x6574616c, 0x61650072, 0x00796c72, 0x7263694d, 0x666f736f, 0x52282074,
    0x4c482029, 0x53204c53, 0x65646168, 0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30, 0x4e475349,
    0x00000048, 0x00000002, 0x00000008, 0x00000038, 0x00000000, 0x00000000, 0x00000003, 0x00000000,
    0x0000030f, 0x0000003b, 0x00000000, 0x00000001, 0x00000003, 0x00000001, 0x0000000f, 0x53005655,
    0x6f505f56, 0x69746973, 0xab006e6f, 0x4e47534f, 0x00000044, 0x00000002, 0x00000008, 0x00000038,
    0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x0000000f, 0x00000038, 0x00000001, 0x00000000,
    0x00000003, 0x00000001, 0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x58454853, 0x000002b0,
    0x00000050, 0x000000ac, 0x0100086a, 0x0300005a, 0x00106000, 0x00000000, 0x04001858, 0x00107000,
    0x00000000, 0x00005555, 0x04001858, 0x00107000, 0x00000001, 0x00005555, 0x04001858, 0x00107000,
    0x00000002, 0x00005555, 0x03001062, 0x00101032, 0x00000000, 0x03000065, 0x001020f2, 0x00000000,
    0x03000065, 0x001020f2, 0x00000001, 0x02000068, 0x00000001, 0x8c00002d, 0x800000c2, 0x00155543,
    0x00100012, 0x00000000, 0x00004002, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x00107e46,
    0x00000000, 0x05000036, 0x00102042, 0x00000000, 0x0010000a, 0x00000000, 0x0a000038, 0x00100032,
    0x00000000, 0x00101046, 0x00000000, 0x00004002, 0x3ccccccd, 0x3c888889, 0x00000000, 0x00000000,
    0x8b000045, 0x800000c2, 0x00155543, 0x00100042, 0x00000000, 0x00100046, 0x00000000, 0x00107c96,
    0x00000000, 0x00106000, 0x00000000, 0x05000036, 0x00102012, 0x00000000, 0x0010002a, 0x00000000,
    0x8d000048, 0x800000c2, 0x00155543, 0x00100042, 0x00000000, 0x00100046, 0x00000000, 0x00107c96,
    0x00000000, 0x00106000, 0x00000000, 0x00004001, 0x00000000, 0x05000036, 0x00102022, 0x00000000,
    0x0010002a, 0x00000000, 0x8b00006d, 0x800000c2, 0x00155543, 0x00100042, 0x00000000, 0x00100046,
    0x00000000, 0x00107c96, 0x00000000, 0x0010600a, 0x00000000, 0x05000036, 0x00102082, 0x00000000,
    0x0010002a, 0x00000000, 0x8d000048, 0x800000c2, 0x00155543, 0x00100042, 0x00000000, 0x00100046,
    0x00000000, 0x00107c96, 0x00000001, 0x00106000, 0x00000000, 0x00004001, 0x00000000, 0x8d000048,
    0x800000c2, 0x00155543, 0x00100012, 0x00000000, 0x00100046, 0x00000000, 0x00107e46, 0x00000002,
    0x00106000, 0x00000000, 0x00004001, 0x00000000, 0x05000036, 0x00102052, 0x00000001, 0x001008a6,
    0x00000000, 0x8c00002d, 0x800000c2, 0x00155543, 0x00100012, 0x00000000, 0x00004002, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x05000036, 0x00102022, 0x00000001,
    0x0010000a, 0x00000000, 0x8c00002d, 0x800000c2, 0x00155543, 0x00100012, 0x00000000, 0x00004002,
    0x00000000, 0x00000000, 0x00000003, 0x00000003, 0x00107e46, 0x00000000, 0x05000036, 0x00102082,
    0x00000001, 0x0010000a, 0x00000000, 0x0100003e, 0x54415453, 0x00000094, 0x00000011, 0x00000001,
    0x00000000, 0x00000003, 0x00000001, 0x00000000, 0x00000000, 0x00000001, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000006, 0x00000000, 0x00000000,
    0x00000000, 0x00000007, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000,
};

/* Stores each pixel's number to a texture and to a typed buffer
   struct V { float4 uv : UV; float4 pos : SV_Position; };
   RWTexture2D<uint> image : register(u1);
   RWBuffer<uint> words : register(u2);
   [earlydepthstencil]
   float4 main(V v) : SV_Target {
     const uint2 at = v.pos.xy;
     image[at] = at.y * 16 + at.x + 1;
     words[at.y * 16 + at.x] = at.y * 16 + at.x + 1;
     return 1;
   }
*/
static const DWORD early_ps_code[] = {
    0x43425844, 0x47ec0e47, 0x49459bed, 0xf8ac753c, 0x73931766, 0x00000001, 0x00000328, 0x00000005,
    0x00000034, 0x000000ec, 0x0000013c, 0x00000170, 0x0000028c, 0x46454452, 0x000000b0, 0x00000000,
    0x00000000, 0x00000002, 0x0000003c, 0xffff0500, 0x00000100, 0x00000088, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x0000007c, 0x00000004,
    0x00000004, 0x00000004, 0xffffffff, 0x00000001, 0x00000001, 0x00000001, 0x00000082, 0x00000004,
    0x00000004, 0x00000001, 0xffffffff, 0x00000002, 0x00000001, 0x00000001, 0x67616d69, 0x6f770065,
    0x00736472, 0x7263694d, 0x666f736f, 0x52282074, 0x4c482029, 0x53204c53, 0x65646168, 0x6f432072,
    0x6c69706d, 0x31207265, 0x00312e30, 0x4e475349, 0x00000048, 0x00000002, 0x00000008, 0x00000038,
    0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x0000000f, 0x0000003b, 0x00000000, 0x00000001,
    0x00000003, 0x00000001, 0x0000030f, 0x53005655, 0x6f505f56, 0x69746973, 0xab006e6f, 0x4e47534f,
    0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000000, 0x00000003, 0x00000000,
    0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x58454853, 0x00000114, 0x00000050, 0x00000045,
    0x0100286a, 0x0400189c, 0x0011e000, 0x00000001, 0x00004444, 0x0400089c, 0x0011e000, 0x00000002,
    0x00004444, 0x04002064, 0x00101032, 0x00000001, 0x00000001, 0x03000065, 0x001020f2, 0x00000000,
    0x02000068, 0x00000002, 0x0500001c, 0x001000f2, 0x00000000, 0x00101546, 0x00000001, 0x07000029,
    0x00100012, 0x00000001, 0x0010003a, 0x00000000, 0x00004001, 0x00000004, 0x0700001e, 0x00100012,
    0x00000001, 0x0010000a, 0x00000000, 0x0010000a, 0x00000001, 0x0700001e, 0x00100022, 0x00000001,
    0x0010000a, 0x00000001, 0x00004001, 0x00000001, 0x070000a4, 0x0011e0f2, 0x00000002, 0x00100006,
    0x00000001, 0x00100556, 0x00000001, 0x070000a4, 0x0011e0f2, 0x00000001, 0x00100e46, 0x00000000,
    0x00100556, 0x00000001, 0x08000036, 0x001020f2, 0x00000000, 0x00004002, 0x3f800000, 0x3f800000,
    0x3f800000, 0x3f800000, 0x0100003e, 0x54415453, 0x00000094, 0x00000008, 0x00000002, 0x00000000,
    0x00000002, 0x00000000, 0x00000003, 0x00000000, 0x00000001, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000001, 0x00000000, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000002,
};

/* SV_Position at the centroid
   struct V { float4 uv : UV; centroid float4 pos : SV_Position; float4 a : A; };
   RWStructuredBuffer<float4> shown : register(u1);
   float4 main(V v) : SV_Target {
     shown[uint(v.pos.y) * 4 + uint(v.pos.x)] = v.pos;
     return 1;
   }
*/
static const DWORD place_ps_code[] = {
    0x43425844, 0x3fae09fb, 0x1e679964, 0x84f92932, 0x87325bc4, 0x00000001, 0x00000354, 0x00000005,
    0x00000034, 0x0000013c, 0x000001a8, 0x000001dc, 0x000002b8, 0x46454452, 0x00000100, 0x00000001,
    0x00000064, 0x00000001, 0x0000003c, 0xffff0500, 0x00000100, 0x000000d8, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x0000005c, 0x00000006,
    0x00000006, 0x00000001, 0x00000010, 0x00000001, 0x00000001, 0x00000001, 0x776f6873, 0xabab006e,
    0x0000005c, 0x00000001, 0x0000007c, 0x00000010, 0x00000000, 0x00000003, 0x000000a4, 0x00000000,
    0x00000010, 0x00000002, 0x000000b4, 0x00000000, 0xffffffff, 0x00000000, 0xffffffff, 0x00000000,
    0x656c4524, 0x746e656d, 0x6f6c6600, 0x00347461, 0x00030001, 0x00040001, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x000000ad, 0x7263694d, 0x666f736f, 0x52282074,
    0x4c482029, 0x53204c53, 0x65646168, 0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30, 0x4e475349,
    0x00000064, 0x00000003, 0x00000008, 0x00000050, 0x00000000, 0x00000000, 0x00000003, 0x00000000,
    0x0000000f, 0x00000053, 0x00000000, 0x00000001, 0x00000003, 0x00000001, 0x00000f0f, 0x0000005f,
    0x00000000, 0x00000000, 0x00000003, 0x00000002, 0x0000000f, 0x53005655, 0x6f505f56, 0x69746973,
    0x41006e6f, 0xababab00, 0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000,
    0x00000000, 0x00000003, 0x00000000, 0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x58454853,
    0x000000d4, 0x00000050, 0x00000035, 0x0100086a, 0x0400009e, 0x0011e000, 0x00000001, 0x00000010,
    0x04002864, 0x001010f2, 0x00000001, 0x00000001, 0x03000065, 0x001020f2, 0x00000000, 0x02000068,
    0x00000001, 0x0500001c, 0x00100032, 0x00000000, 0x00101516, 0x00000001, 0x07000029, 0x00100012,
    0x00000000, 0x0010000a, 0x00000000, 0x00004001, 0x00000002, 0x0700001e, 0x00100012, 0x00000000,
    0x0010001a, 0x00000000, 0x0010000a, 0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x0010000a,
    0x00000000, 0x00004001, 0x00000000, 0x00101e46, 0x00000001, 0x08000036, 0x001020f2, 0x00000000,
    0x00004002, 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000, 0x0100003e, 0x54415453, 0x00000094,
    0x00000006, 0x00000001, 0x00000000, 0x00000002, 0x00000000, 0x00000002, 0x00000000, 0x00000001,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000000, 0x00000001, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001,
};

/* Stores a number to a typed buffer, at the pixel or as many columns and rows on
   cbuffer Draw : register(b0) { uint shift; uint value; };
   struct V { float4 uv : UV; float4 pos : SV_Position; };
   RWBuffer<uint> words : register(u1);
   float4 main(V v) : SV_Target {
     const uint2 at = (uint2(v.pos.xy) + shift) % 256;
     words[at.y * 256 + at.x] = value;
     return 1;
   }
*/
static const DWORD order_ps_code[] = {
    0x43425844, 0x30a41aa9, 0xab234c60, 0x4ddc3898, 0x89f84f32, 0x00000001, 0x000003d4, 0x00000005,
    0x00000034, 0x0000018c, 0x000001dc, 0x00000210, 0x00000338, 0x46454452, 0x00000150, 0x00000001,
    0x00000088, 0x00000002, 0x0000003c, 0xffff0500, 0x00000100, 0x00000126, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x0000007c, 0x00000004,
    0x00000004, 0x00000001, 0xffffffff, 0x00000001, 0x00000001, 0x00000001, 0x00000082, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x64726f77, 0x72440073,
    0xab007761, 0x00000082, 0x00000002, 0x000000a0, 0x00000010, 0x00000000, 0x00000000, 0x000000f0,
    0x00000000, 0x00000004, 0x00000002, 0x000000fc, 0x00000000, 0xffffffff, 0x00000000, 0xffffffff,
    0x00000000, 0x00000120, 0x00000004, 0x00000004, 0x00000002, 0x000000fc, 0x00000000, 0xffffffff,
    0x00000000, 0xffffffff, 0x00000000, 0x66696873, 0x77640074, 0x0064726f, 0x00130000, 0x00010001,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x000000f6, 0x756c6176,
    0x694d0065, 0x736f7263, 0x2074666f, 0x20295228, 0x4c534c48, 0x61685320, 0x20726564, 0x706d6f43,
    0x72656c69, 0x2e303120, 0xabab0031, 0x4e475349, 0x00000048, 0x00000002, 0x00000008, 0x00000038,
    0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x0000000f, 0x0000003b, 0x00000000, 0x00000001,
    0x00000003, 0x00000001, 0x0000030f, 0x53005655, 0x6f505f56, 0x69746973, 0xab006e6f, 0x4e47534f,
    0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000000, 0x00000003, 0x00000000,
    0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x58454853, 0x00000120, 0x00000050, 0x00000048,
    0x0100086a, 0x04000059, 0x00208e46, 0x00000000, 0x00000001, 0x0400089c, 0x0011e000, 0x00000001,
    0x00004444, 0x04002064, 0x00101032, 0x00000001, 0x00000001, 0x03000065, 0x001020f2, 0x00000000,
    0x02000068, 0x00000001, 0x0500001c, 0x00100032, 0x00000000, 0x00101046, 0x00000001, 0x0800001e,
    0x00100032, 0x00000000, 0x00100046, 0x00000000, 0x00208006, 0x00000000, 0x00000000, 0x0b00008c,
    0x00100022, 0x00000000, 0x00004001, 0x00000008, 0x00004001, 0x00000008, 0x0010001a, 0x00000000,
    0x00004001, 0x00000000, 0x0b00008c, 0x00100012, 0x00000000, 0x00004001, 0x00000008, 0x00004001,
    0x00000000, 0x0010000a, 0x00000000, 0x0010001a, 0x00000000, 0x080000a4, 0x0011e0f2, 0x00000001,
    0x00100006, 0x00000000, 0x00208556, 0x00000000, 0x00000000, 0x08000036, 0x001020f2, 0x00000000,
    0x00004002, 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000, 0x0100003e, 0x54415453, 0x00000094,
    0x00000007, 0x00000001, 0x00000000, 0x00000002, 0x00000000, 0x00000001, 0x00000000, 0x00000001,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000000, 0x00000001, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001,
};

/* Puts a node before the list of its pixel
   cbuffer Frame : register(b0) { uint width; };
   cbuffer Draw : register(b1) { uint number; };
   struct V { float4 uv : UV; float4 pos : SV_Position; };
   struct Node { uint number, next; };
   RWByteAddressBuffer heads : register(u1);
   RWStructuredBuffer<Node> nodes : register(u2);
   [earlydepthstencil] float4 main(V v) : SV_Target {
     const uint2 at = v.pos.xy;
     Node node = {number, 0};
     const uint slot = nodes.IncrementCounter();
     heads.InterlockedExchange(4 * (width * at.y + at.x), slot, node.next);
     nodes[slot] = node;
     return 1;
   }
*/
static const DWORD lists_ps_code[] = {
    0x43425844, 0xc38fd2da, 0x92f83b1f, 0x18d6d5a1, 0x1715bb7f, 0x00000001, 0x0000052c, 0x00000005,
    0x00000034, 0x000002a8, 0x000002f8, 0x0000032c, 0x00000490, 0x46454452, 0x0000026c, 0x00000003,
    0x000000d4, 0x00000004, 0x0000003c, 0xffff0500, 0x00000100, 0x00000244, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x000000bc, 0x00000008,
    0x00000006, 0x00000001, 0x00000000, 0x00000001, 0x00000001, 0x00000001, 0x000000c2, 0x0000000b,
    0x00000006, 0x00000001, 0x00000008, 0x00000002, 0x00000001, 0x00000001, 0x000000c8, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x000000ce, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x00000001, 0x64616568, 0x6f6e0073,
    0x00736564, 0x6d617246, 0x72440065, 0xab007761, 0x000000c8, 0x00000001, 0x0000011c, 0x00000010,
    0x00000000, 0x00000000, 0x000000ce, 0x00000001, 0x00000174, 0x00000010, 0x00000000, 0x00000000,
    0x000000c2, 0x00000001, 0x000001a4, 0x00000008, 0x00000000, 0x00000003, 0x00000144, 0x00000000,
    0x00000004, 0x00000002, 0x00000150, 0x00000000, 0xffffffff, 0x00000000, 0xffffffff, 0x00000000,
    0x74646977, 0x77640068, 0x0064726f, 0x00130000, 0x00010001, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x0000014a, 0x0000019c, 0x00000000, 0x00000004, 0x00000002,
    0x00000150, 0x00000000, 0xffffffff, 0x00000000, 0xffffffff, 0x00000000, 0x626d756e, 0xab007265,
    0x000001cc, 0x00000000, 0x00000008, 0x00000002, 0x00000220, 0x00000000, 0xffffffff, 0x00000000,
    0xffffffff, 0x00000000, 0x656c4524, 0x746e656d, 0x646f4e00, 0xabab0065, 0x00130000, 0x00010001,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x0000014a, 0x7478656e,
    0xababab00, 0x0000019c, 0x000001dc, 0x00000000, 0x00000200, 0x000001dc, 0x00000004, 0x00000005,
    0x00020001, 0x00020000, 0x00000208, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x000001d5,
    0x7263694d, 0x666f736f, 0x52282074, 0x4c482029, 0x53204c53, 0x65646168, 0x6f432072, 0x6c69706d,
    0x31207265, 0x00312e30, 0x4e475349, 0x00000048, 0x00000002, 0x00000008, 0x00000038, 0x00000000,
    0x00000000, 0x00000003, 0x00000000, 0x0000000f, 0x0000003b, 0x00000000, 0x00000001, 0x00000003,
    0x00000001, 0x0000030f, 0x53005655, 0x6f505f56, 0x69746973, 0xab006e6f, 0x4e47534f, 0x0000002c,
    0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x0000000f,
    0x545f5653, 0x65677261, 0xabab0074, 0x58454853, 0x0000015c, 0x00000050, 0x00000057, 0x0100286a,
    0x04000059, 0x00208e46, 0x00000000, 0x00000001, 0x04000059, 0x00208e46, 0x00000001, 0x00000001,
    0x0300009d, 0x0011e000, 0x00000001, 0x0480009e, 0x0011e000, 0x00000002, 0x00000008, 0x04002064,
    0x00101032, 0x00000001, 0x00000001, 0x03000065, 0x001020f2, 0x00000000, 0x02000068, 0x00000002,
    0x050000b2, 0x00100012, 0x00000000, 0x0011e000, 0x00000002, 0x0500001c, 0x00100062, 0x00000000,
    0x00101106, 0x00000001, 0x0a000023, 0x00100022, 0x00000000, 0x0020800a, 0x00000000, 0x00000000,
    0x0010002a, 0x00000000, 0x0010001a, 0x00000000, 0x07000029, 0x00100022, 0x00000000, 0x0010001a,
    0x00000000, 0x00004001, 0x00000002, 0x090000b8, 0x00100012, 0x00000001, 0x0011e000, 0x00000001,
    0x0010001a, 0x00000000, 0x0010000a, 0x00000000, 0x06000036, 0x00100022, 0x00000001, 0x0020800a,
    0x00000001, 0x00000000, 0x090000a8, 0x0011e032, 0x00000002, 0x0010000a, 0x00000000, 0x00004001,
    0x00000000, 0x00100516, 0x00000001, 0x08000036, 0x001020f2, 0x00000000, 0x00004002, 0x3f800000,
    0x3f800000, 0x3f800000, 0x3f800000, 0x0100003e, 0x54415453, 0x00000094, 0x00000009, 0x00000002,
    0x00000000, 0x00000002, 0x00000000, 0x00000002, 0x00000000, 0x00000001, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000002, 0x00000000, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000002, 0x00000001,
};

/* Counts its runs, discards every other column, tries 64 times to get a lock of four rows and counts again. That is not
   enough for each pixel to get the lock
   struct V { float4 uv : UV; float4 pos : SV_Position; };
   RWStructuredBuffer<uint> words : register(u1);
   float4 main(V v) : SV_Target {
     const uint2 at = v.pos.xy;
     const uint pixel = at.y * 16 + at.x;
     uint old;
     InterlockedAdd(words[pixel], 1);
     if (at.x & 1)
       discard;
     [loop] for (uint turn = 0; turn < 64; turn++) {
       InterlockedCompareExchange(words[512 + at.y / 4], 0, 1, old);
       if (old == 0) {
         InterlockedExchange(words[512 + at.y / 4], 0, old);
         break;
       }
     }
     InterlockedAdd(words[256 + pixel], 1);
     return 1;
   }
*/
static const DWORD lock_ps_code[] = {
    0x43425844, 0x1d212235, 0x699f7e5c, 0x7cd09ce2, 0x668b818a, 0x00000001, 0x000004c0, 0x00000005,
    0x00000034, 0x0000013c, 0x0000018c, 0x000001c0, 0x00000424, 0x46454452, 0x00000100, 0x00000001,
    0x00000064, 0x00000001, 0x0000003c, 0xffff0500, 0x00000100, 0x000000d8, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x0000005c, 0x00000006,
    0x00000006, 0x00000001, 0x00000004, 0x00000001, 0x00000001, 0x00000001, 0x64726f77, 0xabab0073,
    0x0000005c, 0x00000001, 0x0000007c, 0x00000004, 0x00000000, 0x00000003, 0x000000a4, 0x00000000,
    0x00000004, 0x00000002, 0x000000b4, 0x00000000, 0xffffffff, 0x00000000, 0xffffffff, 0x00000000,
    0x656c4524, 0x746e656d, 0x6f776400, 0xab006472, 0x00130000, 0x00010001, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x000000ad, 0x7263694d, 0x666f736f, 0x52282074,
    0x4c482029, 0x53204c53, 0x65646168, 0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30, 0x4e475349,
    0x00000048, 0x00000002, 0x00000008, 0x00000038, 0x00000000, 0x00000000, 0x00000003, 0x00000000,
    0x0000000f, 0x0000003b, 0x00000000, 0x00000001, 0x00000003, 0x00000001, 0x0000030f, 0x53005655,
    0x6f505f56, 0x69746973, 0xab006e6f, 0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020,
    0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x0000000f, 0x545f5653, 0x65677261, 0xabab0074,
    0x58454853, 0x0000025c, 0x00000050, 0x00000097, 0x0100086a, 0x0400009e, 0x0011e000, 0x00000001,
    0x00000004, 0x04002064, 0x00101032, 0x00000001, 0x00000001, 0x03000065, 0x001020f2, 0x00000000,
    0x02000068, 0x00000003, 0x0500001c, 0x00100032, 0x00000000, 0x00101046, 0x00000001, 0x07000029,
    0x00100042, 0x00000000, 0x0010001a, 0x00000000, 0x00004001, 0x00000004, 0x0700001e, 0x00100012,
    0x00000001, 0x0010000a, 0x00000000, 0x0010002a, 0x00000000, 0x05000036, 0x00100022, 0x00000001,
    0x00004001, 0x00000000, 0x070000ad, 0x0011e000, 0x00000001, 0x00100046, 0x00000001, 0x00004001,
    0x00000001, 0x07000001, 0x00100012, 0x00000000, 0x0010000a, 0x00000000, 0x00004001, 0x00000001,
    0x0304000d, 0x0010000a, 0x00000000, 0x07000055, 0x00100012, 0x00000000, 0x0010001a, 0x00000000,
    0x00004001, 0x00000002, 0x0700001e, 0x00100012, 0x00000000, 0x0010000a, 0x00000000, 0x00004001,
    0x00000200, 0x08000036, 0x001000a2, 0x00000000, 0x00004002, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x05000036, 0x00100022, 0x00000001, 0x00004001, 0x00000000, 0x01000030, 0x07000050,
    0x00100042, 0x00000001, 0x0010001a, 0x00000001, 0x00004001, 0x00000040, 0x03040003, 0x0010002a,
    0x00000001, 0x0b0000b9, 0x00100012, 0x00000002, 0x0011e000, 0x00000001, 0x00100046, 0x00000000,
    0x00004001, 0x00000000, 0x00004001, 0x00000001, 0x0300001f, 0x0010000a, 0x00000002, 0x090000b8,
    0x00100012, 0x00000002, 0x0011e000, 0x00000001, 0x00100046, 0x00000000, 0x00004001, 0x00000000,
    0x01000002, 0x01000015, 0x0700001e, 0x00100022, 0x00000001, 0x0010001a, 0x00000001, 0x00004001,
    0x00000001, 0x01000016, 0x0700001e, 0x00100042, 0x00000000, 0x0010000a, 0x00000001, 0x00004001,
    0x00000100, 0x070000ad, 0x0011e000, 0x00000001, 0x00100ae6, 0x00000000, 0x00004001, 0x00000001,
    0x08000036, 0x001020f2, 0x00000000, 0x00004002, 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000,
    0x0100003e, 0x54415453, 0x00000094, 0x00000019, 0x00000003, 0x00000000, 0x00000002, 0x00000000,
    0x00000005, 0x00000003, 0x00000002, 0x00000002, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000004, 0x00000000,
    0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000004, 0x00000000,
};

/* The wrong pixels of the two targets of draw_corners, each of which has to have the target's values. Prints the first
   one and releases the copies. */
static UINT check_targets(ID3D11DeviceContext *context, const char *name, UINT width, UINT height,
                          const float want[2][4], ID3D11Texture2D **copies, const D3D11_MAPPED_SUBRESOURCE *maps)
{
    UINT i, c, x, y, bad = 0;

    for (i = 0; i < 2; i++)
    {
        for (y = 0; y < height; y++)
        {
            for (x = 0; x < width; x++)
            {
                const float *got = (const float *)((const char *)maps[i].pData + y * maps[i].RowPitch) + 4 * x;

                for (c = 0; c < 4 && is_near(got[c], want[i][c]); c++)
                    ;
                if (c < 4 && !bad++)
                    printf(PREFIX "%s: target %u, pixel %u, %u: %g %g %g %g, want %g %g %g %g\n", name, i, x, y, got[0],
                           got[1], got[2], got[3], want[i][0], want[i][1], want[i][2], want[i][3]);
            }
        }
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)copies[i], 0);
        ID3D11Texture2D_Release(copies[i]);
    }
    return bad;
}

#define BIAS_WIDTH 32
#define BIAS_ROWS 4

static int check_sampler_bias(ID3D11Device *device, ID3D11DeviceContext *context)
{
    /* SampleGrad, Sample, CalculateLevelOfDetail and CalculateLevelOfDetailUnclamped at a LOD of 2 */
    static const struct
    {
        D3D11_FILTER filter;
        float bias, min_lod, max_lod, want[4];
    } rows[BIAS_ROWS] = {
        {D3D11_FILTER_MIN_MAG_MIP_LINEAR, 1, 0, 2.5f, {2.5f, 2.5f, 2.5f, 3}},
        {D3D11_FILTER_MIN_MAG_MIP_LINEAR, -3, 0.5f, D3D11_FLOAT32_MAX, {0.5f, 0.5f, 0.5f, -1}},
        /* A MinLOD above MaxLOD wins */
        {D3D11_FILTER_MIN_MAG_MIP_LINEAR, 0, 3, 1, {3, 3, 3, 2}},
        /* The specification leaves the LOD query open for a point mip filter, WARP rounds it as a sample */
        {D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT, 0, 2.5f, 0.5f, {3, 3, 3, 2}},
    };
    D3D11_TEXTURE2D_DESC desc = {ROUND_SIZE, ROUND_SIZE, ROUND_MIPS, 1, DXGI_FORMAT_R32_FLOAT, {1, 0},
                                 D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_SAMPLER_DESC sampler = {.AddressU = D3D11_TEXTURE_ADDRESS_WRAP, .AddressV = D3D11_TEXTURE_ADDRESS_WRAP,
                                  .AddressW = D3D11_TEXTURE_ADDRESS_WRAP, .MaxAnisotropy = 1,
                                  .ComparisonFunc = D3D11_COMPARISON_NEVER};
    static float texels[ROUND_MIPS][ROUND_SIZE * ROUND_SIZE];
    D3D11_SUBRESOURCE_DATA data[ROUND_MIPS];
    ID3D11ShaderResourceView *srv = NULL;
    ID3D11SamplerState *samplers[2];
    D3D11_MAPPED_SUBRESOURCE maps[2];
    ID3D11Texture2D *copies[2], *image = NULL;
    UINT i, k, bad = 0;
    float want[2][4];
    HRESULT hr;

    for (i = 0; i < ROUND_MIPS; i++)
    {
        for (k = 0; k < ROUND_SIZE * ROUND_SIZE; k++)
            texels[i][k] = i;
        data[i] = (D3D11_SUBRESOURCE_DATA){texels[i], ROUND_SIZE * sizeof(float), 0};
    }
    if (SUCCEEDED(hr = ID3D11Device_CreateTexture2D(device, &desc, data, &image)))
        hr = ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)image, NULL, &srv);
    for (i = 0; SUCCEEDED(hr) && i < BIAS_ROWS; i += 2)
    {
        for (k = 0; SUCCEEDED(hr) && k < 2; k++)
        {
            sampler.Filter = rows[i + k].filter;
            sampler.MipLODBias = rows[i + k].bias;
            sampler.MinLOD = rows[i + k].min_lod;
            sampler.MaxLOD = rows[i + k].max_lod;
            memcpy(want[k], rows[i + k].want, sizeof(want[k]));
            hr = ID3D11Device_CreateSamplerState(device, &sampler, &samplers[k]);
        }
        if (FAILED(hr))
            break;
        ID3D11DeviceContext_PSSetShaderResources(context, 0, 1, &srv);
        ID3D11DeviceContext_PSSetSamplers(context, 0, 2, samplers);
        hr = draw_corners(device, context, bias_ps_code, sizeof(bias_ps_code), BIAS_WIDTH, 2, NULL, copies, maps);
        if (SUCCEEDED(hr))
            bad += check_targets(context, i ? "sampler-bias, MinLOD above MaxLOD" : "sampler-bias", BIAS_WIDTH, 2, want,
                                 copies, maps);
        ID3D11SamplerState_Release(samplers[0]);
        ID3D11SamplerState_Release(samplers[1]);
    }
    if (FAILED(hr))
    {
        printf(PREFIX "sampler-bias: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    printf(PREFIX "sampler-bias: %u of %u pixels wrong\n", bad, BIAS_ROWS * BIAS_WIDTH * 2);
    printf(PREFIX "sampler-bias check %s\n", bad ? "FAILED" : "ok");
    ID3D11ShaderResourceView_Release(srv);
    ID3D11Texture2D_Release(image);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

static int check_packed_inputs(ID3D11Device *device, ID3D11DeviceContext *context)
{
    /* The steps of A and B a quarter pixel to the right and up, and those to the only sample, the center */
    static const float want[2][4] = {{2.5f, 3.75f, -5, 7.5f}};
    D3D11_MAPPED_SUBRESOURCE maps[2];
    ID3D11Texture2D *copies[2];
    HRESULT hr;
    UINT bad;

    if (FAILED(hr = draw_triangle(device, context, packed_vs_code, sizeof(packed_vs_code), packed_ps_code,
                                  sizeof(packed_ps_code), 32, 2, NULL, copies, maps)))
    {
        printf(PREFIX "packed-inputs: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    bad = check_targets(context, "packed-inputs", 32, 2, want, copies, maps);
    printf(PREFIX "packed-inputs: %u of %u pixels wrong\n", bad, 2 * 32 * 2);
    printf(PREFIX "packed-inputs check %s\n", bad ? "FAILED" : "ok");
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

#define MASKED_SIZE 4

/* Draws with the pixel shader and compares both halves of what it writes for each pixel. */
static HRESULT draw_masked(ID3D11Device *device, ID3D11DeviceContext *context, const DWORD *code, SIZE_T size, BOOL place,
                           UINT *bad)
{
    static const char *const names[2][2] = {{"centroid input", "evaluated centroid"},
                                            {"position's x and y", "position's z and w"}};
    D3D11_TEXTURE2D_DESC desc = {MASKED_SIZE, MASKED_SIZE, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {4, 0},
                                 D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    /* The triangle covers the right half of the first column, so samples 1 and 3 of its pixels, and the mask has
       only 3. It covers the other columns whole, and WARP applies the mask to them as well. */
    D3D11_VIEWPORT viewport = {0.5f, 0, MASKED_SIZE, MASKED_SIZE, 0, 1};
    ID3D11Buffer *buffer = NULL, *staging = NULL;
    ID3D11UnorderedAccessView *uav = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    ID3D11Texture2D *target = NULL;
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    D3D11_MAPPED_SUBRESOURCE map;
    UINT row, column, i;
    HRESULT hr;

    if (FAILED(hr = ID3D11Device_CreateVertexShader(device, corners_vs_code, sizeof(corners_vs_code), NULL, &vs))
        || FAILED(hr = ID3D11Device_CreatePixelShader(device, code, size, NULL, &ps))
        || FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &target))
        || FAILED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target, NULL, &rtv))
        || FAILED(hr = create_uav(device, MASKED_SIZE * MASKED_SIZE * 16, 16, DXGI_FORMAT_UNKNOWN,
                                  MASKED_SIZE * MASKED_SIZE, 0, &buffer, &uav)))
        return hr;
    ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);
    ID3D11DeviceContext_OMSetBlendState(context, NULL, NULL, 8);
    ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(context, 1, &rtv, NULL, 1, 1, &uav, NULL);
    ID3D11DeviceContext_Draw(context, 3, 0);
    ID3D11DeviceContext_ClearState(context);
    if (FAILED(hr = map_buffer(device, context, buffer, MASKED_SIZE * MASKED_SIZE * 16, &staging, &map)))
        return hr;
    for (row = 0; row < MASKED_SIZE; row++)
    {
        for (column = 0; column < MASKED_SIZE; column++)
        {
            const float *got = (const float *)map.pData + (row * MASKED_SIZE + column) * 4;
            const float x = 160 * (2 * (column + 0.625f - 0.5f) / MASKED_SIZE - 1);
            const float y = 15 * (1 - 2 * (row + 0.875f) / MASKED_SIZE);
            const float inputs[4] = {x, y, x, y}, position[4] = {column + 0.625f, row + 0.875f, 0, 1};
            const float *want = place ? position : inputs;

            for (i = 0; i < 2; i++)
            {
                if (is_near(got[2 * i], want[2 * i]) && is_near(got[2 * i + 1], want[2 * i + 1]))
                    continue;
                if (!(*bad)++)
                    printf(PREFIX "masked-centroid: pixel %u, %u, the %s: %g %g, want %g %g\n", column, row,
                           names[place][i], got[2 * i], got[2 * i + 1], want[2 * i], want[2 * i + 1]);
            }
        }
    }
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);

    ID3D11Buffer_Release(staging);
    ID3D11UnorderedAccessView_Release(uav);
    ID3D11Buffer_Release(buffer);
    ID3D11RenderTargetView_Release(rtv);
    ID3D11Texture2D_Release(target);
    ID3D11PixelShader_Release(ps);
    ID3D11VertexShader_Release(vs);
    return S_OK;
}

static int check_masked_centroid(ID3D11Device *device, ID3D11DeviceContext *context)
{
    UINT inputs = 0, places = 0;
    HRESULT hr;

    if (FAILED(hr = draw_masked(device, context, masked_ps_code, sizeof(masked_ps_code), FALSE, &inputs))
        || FAILED(hr = draw_masked(device, context, place_ps_code, sizeof(place_ps_code), TRUE, &places)))
    {
        printf(PREFIX "masked-centroid: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    printf(PREFIX "masked-centroid: %u of %u centroids wrong\n", inputs + places, 4 * MASKED_SIZE * MASKED_SIZE);
    printf(PREFIX "masked-centroid check %s\n", inputs + places ? "FAILED" : "ok");
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return inputs + places != 0;
}

/* Counts the runs of each pixel of a target with four columns
   struct V { float4 uv : UV; float4 pos : SV_Position; float4 a : A; };
   RWStructuredBuffer<uint> counts : register(u1);
   void main(V v) {
     InterlockedAdd(counts[uint(v.pos.y) * 4 + uint(v.pos.x)], 1);
   }
*/
static const DWORD count_ps_code[] = {
    0x43425844, 0x0fa6d830, 0x802429a1, 0xc623d54d, 0xa2a4688b, 0x00000001, 0x00000310, 0x00000005,
    0x00000034, 0x0000013c, 0x000001a8, 0x000001b8, 0x00000274, 0x46454452, 0x00000100, 0x00000001,
    0x00000064, 0x00000001, 0x0000003c, 0xffff0500, 0x00000100, 0x000000d8, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x0000005c, 0x00000006,
    0x00000006, 0x00000001, 0x00000004, 0x00000001, 0x00000001, 0x00000001, 0x6e756f63, 0xab007374,
    0x0000005c, 0x00000001, 0x0000007c, 0x00000004, 0x00000000, 0x00000003, 0x000000a4, 0x00000000,
    0x00000004, 0x00000002, 0x000000b4, 0x00000000, 0xffffffff, 0x00000000, 0xffffffff, 0x00000000,
    0x656c4524, 0x746e656d, 0x6f776400, 0xab006472, 0x00130000, 0x00010001, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x000000ad, 0x7263694d, 0x666f736f, 0x52282074,
    0x4c482029, 0x53204c53, 0x65646168, 0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30, 0x4e475349,
    0x00000064, 0x00000003, 0x00000008, 0x00000050, 0x00000000, 0x00000000, 0x00000003, 0x00000000,
    0x0000000f, 0x00000053, 0x00000000, 0x00000001, 0x00000003, 0x00000001, 0x0000030f, 0x0000005f,
    0x00000000, 0x00000000, 0x00000003, 0x00000002, 0x0000000f, 0x53005655, 0x6f505f56, 0x69746973,
    0x41006e6f, 0xababab00, 0x4e47534f, 0x00000008, 0x00000000, 0x00000008, 0x58454853, 0x000000b4,
    0x00000050, 0x0000002d, 0x0100086a, 0x0400009e, 0x0011e000, 0x00000001, 0x00000004, 0x04002064,
    0x00101032, 0x00000001, 0x00000001, 0x02000068, 0x00000001, 0x0500001c, 0x00100032, 0x00000000,
    0x00101516, 0x00000001, 0x07000029, 0x00100012, 0x00000000, 0x0010000a, 0x00000000, 0x00004001,
    0x00000002, 0x0700001e, 0x00100012, 0x00000000, 0x0010001a, 0x00000000, 0x0010000a, 0x00000000,
    0x05000036, 0x00100022, 0x00000000, 0x00004001, 0x00000000, 0x070000ad, 0x0011e000, 0x00000001,
    0x00100046, 0x00000000, 0x00004001, 0x00000001, 0x0100003e, 0x54415453, 0x00000094, 0x00000006,
    0x00000001, 0x00000000, 0x00000001, 0x00000000, 0x00000002, 0x00000000, 0x00000001, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000001, 0x00000000, 0x00000001, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000001, 0x00000000,
};

/* Counts the runs of each thread
   RWStructuredBuffer<uint> counts : register(u1);
   [numthreads(16, 1, 1)] void main(uint i : SV_DispatchThreadID) {
     InterlockedAdd(counts[i], 1);
   }
*/
static const DWORD count_cs_code[] = {
    0x43425844, 0x2fb04505, 0x4d5c4fdc, 0x52926f32, 0xd2409e04, 0x00000001, 0x00000280, 0x00000005,
    0x00000034, 0x0000013c, 0x0000014c, 0x0000015c, 0x000001e4, 0x46454452, 0x00000100, 0x00000001,
    0x00000064, 0x00000001, 0x0000003c, 0x43530500, 0x00000100, 0x000000d8, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x0000005c, 0x00000006,
    0x00000006, 0x00000001, 0x00000004, 0x00000001, 0x00000001, 0x00000001, 0x6e756f63, 0xab007374,
    0x0000005c, 0x00000001, 0x0000007c, 0x00000004, 0x00000000, 0x00000003, 0x000000a4, 0x00000000,
    0x00000004, 0x00000002, 0x000000b4, 0x00000000, 0xffffffff, 0x00000000, 0xffffffff, 0x00000000,
    0x656c4524, 0x746e656d, 0x6f776400, 0xab006472, 0x00130000, 0x00010001, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x000000ad, 0x7263694d, 0x666f736f, 0x52282074,
    0x4c482029, 0x53204c53, 0x65646168, 0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30, 0x4e475349,
    0x00000008, 0x00000000, 0x00000008, 0x4e47534f, 0x00000008, 0x00000000, 0x00000008, 0x58454853,
    0x00000080, 0x00050050, 0x00000020, 0x0100086a, 0x0400009e, 0x0011e000, 0x00000001, 0x00000004,
    0x0200005f, 0x00020012, 0x02000068, 0x00000001, 0x0400009b, 0x00000010, 0x00000001, 0x00000001,
    0x04000036, 0x00100012, 0x00000000, 0x0002000a, 0x05000036, 0x00100022, 0x00000000, 0x00004001,
    0x00000000, 0x070000ad, 0x0011e000, 0x00000001, 0x00100046, 0x00000000, 0x00004001, 0x00000001,
    0x0100003e, 0x54415453, 0x00000094, 0x00000004, 0x00000001, 0x00000000, 0x00000001, 0x00000000,
    0x00000000, 0x00000000, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000002, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000000,
};

#define COUNTS_SIZE 4
#define COUNTS (COUNTS_SIZE * COUNTS_SIZE)

static int check_unbound_uavs(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const char *const kinds[3] = {"draw", "draw without a target", "dispatch"};
    D3D11_TEXTURE2D_DESC desc = {COUNTS_SIZE, COUNTS_SIZE, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                                 D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    D3D11_VIEWPORT viewport = {0, 0, COUNTS_SIZE, COUNTS_SIZE, 0, 1};
    ID3D11UnorderedAccessView *none = NULL;
    ID3D11DeviceContext *deferred = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    ID3D11Texture2D *target = NULL;
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    ID3D11ComputeShader *cs = NULL;
    UINT round, i, j, bad = 0;
    HRESULT hr;

    if (FAILED(hr = ID3D11Device_CreateVertexShader(device, corners_vs_code, sizeof(corners_vs_code), NULL, &vs))
        || FAILED(hr = ID3D11Device_CreatePixelShader(device, count_ps_code, sizeof(count_ps_code), NULL, &ps))
        || FAILED(hr = ID3D11Device_CreateComputeShader(device, count_cs_code, sizeof(count_cs_code), NULL, &cs))
        || FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &target))
        || FAILED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target, NULL, &rtv))
        || FAILED(hr = ID3D11Device_CreateDeferredContext(device, 0, &deferred)))
    {
        printf(PREFIX "unbound-uavs: setup failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    for (round = 0; round < 6; round++)
    {
        const UINT kind = round / 2, targets = kind == 0;
        ID3D11DeviceContext *to = round % 2 ? deferred : context;
        /* The first view is at the shader's slot for the first draw or dispatch, the second one at another slot for the
           second. A pass without a target needs one. */
        ID3D11UnorderedAccessView *views[2] = {0};
        ID3D11Buffer *buffers[2] = {0};

        for (i = 0; i < 2; i++)
        {
            if (FAILED(hr = create_uav(device, COUNTS * 4, 4, DXGI_FORMAT_UNKNOWN, COUNTS, 0, &buffers[i], &views[i])))
            {
                printf(PREFIX "unbound-uavs: buffer creation failed, %#lx\n", (unsigned long)hr);
                return 3;
            }
        }
        ID3D11DeviceContext_RSSetViewports(to, 1, &viewport);
        ID3D11DeviceContext_IASetPrimitiveTopology(to, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(to, vs, NULL, 0);
        ID3D11DeviceContext_PSSetShader(to, ps, NULL, 0);
        ID3D11DeviceContext_CSSetShader(to, cs, NULL, 0);
        for (i = 0; i < 2; i++)
        {
            if (kind == 2)
            {
                ID3D11DeviceContext_CSSetUnorderedAccessViews(to, 1, 1, &none, NULL);
                ID3D11DeviceContext_CSSetUnorderedAccessViews(to, 1 + i, 1, &views[i], NULL);
                ID3D11DeviceContext_Dispatch(to, 1, 1, 1);
            }
            else
            {
                ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(to, targets, &rtv, NULL, 1 + i, 1,
                                                                              &views[i], NULL);
                ID3D11DeviceContext_Draw(to, 3, 0);
            }
        }
        ID3D11DeviceContext_ClearState(to);
        if (to == deferred)
        {
            ID3D11CommandList *list;

            if (FAILED(hr = ID3D11DeviceContext_FinishCommandList(deferred, FALSE, &list)))
            {
                printf(PREFIX "unbound-uavs: FinishCommandList failed, %#lx\n", (unsigned long)hr);
                return 3;
            }
            ID3D11DeviceContext_ExecuteCommandList(context, list, FALSE);
            ID3D11CommandList_Release(list);
        }
        for (i = 0; i < 2; i++)
        {
            D3D11_MAPPED_SUBRESOURCE map;
            ID3D11Buffer *staging;
            UINT wrong = 0;

            if (FAILED(hr = map_buffer(device, context, buffers[i], COUNTS * 4, &staging, &map)))
            {
                printf(PREFIX "unbound-uavs: mapping failed, %#lx\n", (unsigned long)hr);
                return 3;
            }
            for (j = 0; j < COUNTS; j++)
                wrong += ((const UINT *)map.pData)[j] != !i;
            if (wrong)
                printf(PREFIX "unbound-uavs: %s, %s context: %u of %u counts of the %s view wrong, the first is %u\n",
                       kinds[kind], to == deferred ? "deferred" : "immediate", wrong, COUNTS, i ? "second" : "first",
                       ((const UINT *)map.pData)[0]);
            bad += wrong != 0;
            ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
            ID3D11Buffer_Release(staging);
            ID3D11UnorderedAccessView_Release(views[i]);
            ID3D11Buffer_Release(buffers[i]);
        }
    }
    printf(PREFIX "unbound-uavs: %u of 12 buffers wrong\n", bad);
    printf(PREFIX "unbound-uavs check %s\n", bad ? "FAILED" : "ok");

    ID3D11DeviceContext_Release(deferred);
    ID3D11RenderTargetView_Release(rtv);
    ID3D11Texture2D_Release(target);
    ID3D11ComputeShader_Release(cs);
    ID3D11PixelShader_Release(ps);
    ID3D11VertexShader_Release(vs);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

/* A triangle over the upper left half of the viewport
   struct V { float4 uv : UV; float4 pos : SV_Position; float4 a : A; };
   V main(uint id : SV_VertexID) {
     V v;
     v.pos = float4(id == 1 ? 1 : -1, id == 2 ? -1 : 1, 0, 1);
     v.uv = v.a = v.pos;
     return v;
   }
*/
static const DWORD half_vs_code[] = {
    0x43425844, 0x3bbe19ca, 0xc36a11a2, 0xdba7d394, 0xbd80c324, 0x00000001, 0x00000308, 0x00000005,
    0x00000034, 0x000000a0, 0x000000d4, 0x00000140, 0x0000026c, 0x46454452, 0x00000064, 0x00000000,
    0x00000000, 0x00000000, 0x0000003c, 0xfffe0500, 0x00000100, 0x0000003c, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x7263694d, 0x666f736f,
    0x52282074, 0x4c482029, 0x53204c53, 0x65646168, 0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30,
    0x4e475349, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000006, 0x00000001,
    0x00000000, 0x00000101, 0x565f5653, 0x65747265, 0x00444978, 0x4e47534f, 0x00000064, 0x00000003,
    0x00000008, 0x00000050, 0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x0000000f, 0x00000053,
    0x00000000, 0x00000001, 0x00000003, 0x00000001, 0x0000000f, 0x0000005f, 0x00000000, 0x00000000,
    0x00000003, 0x00000002, 0x0000000f, 0x53005655, 0x6f505f56, 0x69746973, 0x41006e6f, 0xababab00,
    0x58454853, 0x00000124, 0x00010050, 0x00000049, 0x0100086a, 0x04000060, 0x00101012, 0x00000000,
    0x00000006, 0x03000065, 0x001020f2, 0x00000000, 0x04000067, 0x001020f2, 0x00000001, 0x00000001,
    0x03000065, 0x001020f2, 0x00000002, 0x02000068, 0x00000001, 0x0a000020, 0x00100032, 0x00000000,
    0x00101006, 0x00000000, 0x00004002, 0x00000001, 0x00000002, 0x00000000, 0x00000000, 0x0f000037,
    0x00100032, 0x00000000, 0x00100046, 0x00000000, 0x00004002, 0x00000001, 0xffffffff, 0x00000000,
    0x00000000, 0x00004002, 0xffffffff, 0x00000001, 0x00000000, 0x00000000, 0x0500002b, 0x00100032,
    0x00000000, 0x00100046, 0x00000000, 0x08000036, 0x001000c2, 0x00000000, 0x00004002, 0x00000000,
    0x00000000, 0x00000000, 0x3f800000, 0x05000036, 0x001020f2, 0x00000000, 0x00100e46, 0x00000000,
    0x05000036, 0x001020f2, 0x00000001, 0x00100e46, 0x00000000, 0x05000036, 0x001020f2, 0x00000002,
    0x00100e46, 0x00000000, 0x0100003e, 0x54415453, 0x00000094, 0x00000008, 0x00000001, 0x00000000,
    0x00000004, 0x00000000, 0x00000001, 0x00000000, 0x00000001, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000004, 0x00000001, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000,
};

/* Discards the pixels whose column has a bit of "columns". The others count themselves, take the lock of a block
   of pixels, "rows" high and twice as wide, and count the locks and the most turns that one took
   struct V { float4 uv : UV; float4 pos : SV_Position; };
   cbuffer Draw : register(b0) { uint width; uint columns; uint turns; uint rows; };
   RWStructuredBuffer<uint> words : register(u1);
   float4 main(V v) : SV_Target {
     const uint2 at = v.pos.xy;
     const uint lock = 3 + at.y / rows * (width / rows / 2) + at.x / rows / 2;
     uint old;
     if (at.x & columns)
       discard;
     InterlockedAdd(words[0], 1);
     [loop] for (uint turn = 0; turn < turns; turn++) {
       InterlockedCompareExchange(words[lock], 0, 1, old);
       if (old == 0) {
         InterlockedAdd(words[1], 1);
         InterlockedMax(words[2], turn);
         InterlockedExchange(words[lock], 0, old);
         break;
       }
     }
     return 1;
   }
*/
static const DWORD spin_ps_code[] = {
    0x43425844, 0xb30d88f5, 0x1649cecc, 0x243499ee, 0xf45e9528, 0x00000001, 0x0000063c, 0x00000005,
    0x00000034, 0x00000258, 0x000002a8, 0x000002dc, 0x000005a0, 0x46454452, 0x0000021c, 0x00000002,
    0x00000088, 0x00000002, 0x0000003c, 0xffff0500, 0x00008100, 0x000001f4, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x0000007c, 0x00000006,
    0x00000006, 0x00000001, 0x00000004, 0x00000001, 0x00000001, 0x00000001, 0x00000082, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x64726f77, 0x72440073,
    0xab007761, 0x00000082, 0x00000004, 0x000000b8, 0x00000010, 0x00000000, 0x00000000, 0x0000007c,
    0x00000001, 0x0000019c, 0x00000004, 0x00000000, 0x00000003, 0x00000158, 0x00000000, 0x00000004,
    0x00000002, 0x00000164, 0x00000000, 0xffffffff, 0x00000000, 0xffffffff, 0x00000000, 0x00000188,
    0x00000004, 0x00000004, 0x00000002, 0x00000164, 0x00000000, 0xffffffff, 0x00000000, 0xffffffff,
    0x00000000, 0x00000190, 0x00000008, 0x00000004, 0x00000002, 0x00000164, 0x00000000, 0xffffffff,
    0x00000000, 0xffffffff, 0x00000000, 0x00000196, 0x0000000c, 0x00000004, 0x00000002, 0x00000164,
    0x00000000, 0xffffffff, 0x00000000, 0xffffffff, 0x00000000, 0x74646977, 0x77640068, 0x0064726f,
    0x00130000, 0x00010001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x0000015e, 0x756c6f63, 0x00736e6d, 0x6e727574, 0x6f720073, 0xab007377, 0x000001c4, 0x00000000,
    0x00000004, 0x00000002, 0x000001d0, 0x00000000, 0xffffffff, 0x00000000, 0xffffffff, 0x00000000,
    0x656c4524, 0x746e656d, 0xababab00, 0x00130000, 0x00010001, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x0000015e, 0x7263694d, 0x666f736f, 0x52282074, 0x4c482029,
    0x53204c53, 0x65646168, 0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30, 0x4e475349, 0x00000048,
    0x00000002, 0x00000008, 0x00000038, 0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x0000000f,
    0x0000003b, 0x00000000, 0x00000001, 0x00000003, 0x00000001, 0x0000030f, 0x53005655, 0x6f505f56,
    0x69746973, 0xab006e6f, 0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000,
    0x00000000, 0x00000003, 0x00000000, 0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x58454853,
    0x000002bc, 0x00000050, 0x000000af, 0x0100086a, 0x04000059, 0x00208e46, 0x00000000, 0x00000001,
    0x0400009e, 0x0011e000, 0x00000001, 0x00000004, 0x04002064, 0x00101032, 0x00000001, 0x00000001,
    0x03000065, 0x001020f2, 0x00000000, 0x02000068, 0x00000002, 0x0500001c, 0x00100032, 0x00000000,
    0x00101516, 0x00000001, 0x08000001, 0x00100042, 0x00000000, 0x0010001a, 0x00000000, 0x0020801a,
    0x00000000, 0x00000000, 0x0304000d, 0x0010002a, 0x00000000, 0x0900004e, 0x00100032, 0x00000000,
    0x0000d000, 0x00100046, 0x00000000, 0x00208ff6, 0x00000000, 0x00000000, 0x0a00004e, 0x00100042,
    0x00000000, 0x0000d000, 0x0020800a, 0x00000000, 0x00000000, 0x0020803a, 0x00000000, 0x00000000,
    0x0a000055, 0x00100062, 0x00000000, 0x00100656, 0x00000000, 0x00004002, 0x00000000, 0x00000001,
    0x00000001, 0x00000000, 0x09000023, 0x00100012, 0x00000000, 0x0010000a, 0x00000000, 0x0010002a,
    0x00000000, 0x00004001, 0x00000003, 0x0700001e, 0x00100012, 0x00000000, 0x0010001a, 0x00000000,
    0x0010000a, 0x00000000, 0x0a0000ad, 0x0011e000, 0x00000001, 0x00004002, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00004001, 0x00000001, 0x05000036, 0x00100022, 0x00000000, 0x00004001,
    0x00000000, 0x05000036, 0x00100042, 0x00000000, 0x00004001, 0x00000000, 0x01000030, 0x08000050,
    0x00100082, 0x00000000, 0x0010002a, 0x00000000, 0x0020802a, 0x00000000, 0x00000000, 0x03040003,
    0x0010003a, 0x00000000, 0x0b0000b9, 0x00100012, 0x00000001, 0x0011e000, 0x00000001, 0x00100046,
    0x00000000, 0x00004001, 0x00000000, 0x00004001, 0x00000001, 0x0300001f, 0x0010000a, 0x00000001,
    0x0a0000ad, 0x0011e000, 0x00000001, 0x00004002, 0x00000001, 0x00000000, 0x00000000, 0x00000000,
    0x00004001, 0x00000001, 0x0a0000b0, 0x0011e000, 0x00000001, 0x00004002, 0x00000002, 0x00000000,
    0x00000000, 0x00000000, 0x0010002a, 0x00000000, 0x090000b8, 0x00100012, 0x00000001, 0x0011e000,
    0x00000001, 0x00100046, 0x00000000, 0x00004001, 0x00000000, 0x01000002, 0x01000015, 0x0700001e,
    0x00100042, 0x00000000, 0x0010002a, 0x00000000, 0x00004001, 0x00000001, 0x01000016, 0x08000036,
    0x001020f2, 0x00000000, 0x00004002, 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000, 0x0100003e,
    0x54415453, 0x00000094, 0x00000019, 0x00000002, 0x00000000, 0x00000002, 0x00000000, 0x00000003,
    0x00000005, 0x00000002, 0x00000002, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x00000001,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000005, 0x00000000,
};

/* A triangle over the whole target, whose coordinates change by less than a texel in x
   struct V { float4 uv : UV; float4 pos : SV_Position; };
   V main(uint id : SV_VertexID) {
     V v;
     v.pos = float4(id == 2 ? 3 : -1, id == 1 ? 3 : -1, 0, 1);
     v.uv = float4(v.pos.xy * float2(0.8, 0.5), 1, 1);
     return v;
   }
*/
static const DWORD leave_mips_vs_code[] = {
    0x43425844, 0x29aa8ab2, 0x66a6b177, 0xa18875e9, 0xb886dff6, 0x00000001, 0x00000300, 0x00000005,
    0x00000034, 0x000000a0, 0x000000d4, 0x00000124, 0x00000264, 0x46454452, 0x00000064, 0x00000000,
    0x00000000, 0x00000000, 0x0000003c, 0xfffe0500, 0x00008100, 0x0000003c, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x7263694d, 0x666f736f,
    0x52282074, 0x4c482029, 0x53204c53, 0x65646168, 0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30,
    0x4e475349, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000006, 0x00000001,
    0x00000000, 0x00000101, 0x565f5653, 0x65747265, 0x00444978, 0x4e47534f, 0x00000048, 0x00000002,
    0x00000008, 0x00000038, 0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x0000000f, 0x0000003b,
    0x00000000, 0x00000001, 0x00000003, 0x00000001, 0x0000000f, 0x53005655, 0x6f505f56, 0x69746973,
    0xab006e6f, 0x58454853, 0x00000138, 0x00010050, 0x0000004e, 0x0100086a, 0x04000060, 0x00101012,
    0x00000000, 0x00000006, 0x03000065, 0x001020f2, 0x00000000, 0x04000067, 0x001020f2, 0x00000001,
    0x00000001, 0x02000068, 0x00000001, 0x0a000020, 0x00100032, 0x00000000, 0x00101006, 0x00000000,
    0x00004002, 0x00000002, 0x00000001, 0x00000000, 0x00000000, 0x0f000037, 0x00100032, 0x00000000,
    0x00100046, 0x00000000, 0x00004002, 0x00000003, 0x00000003, 0x00000000, 0x00000000, 0x00004002,
    0xffffffff, 0xffffffff, 0x00000000, 0x00000000, 0x0500002b, 0x00100032, 0x00000000, 0x00100046,
    0x00000000, 0x0a000038, 0x00102032, 0x00000000, 0x00100046, 0x00000000, 0x00004002, 0x3f4ccccd,
    0x3f000000, 0x00000000, 0x00000000, 0x05000036, 0x00102032, 0x00000001, 0x00100046, 0x00000000,
    0x08000036, 0x001020c2, 0x00000000, 0x00004002, 0x00000000, 0x00000000, 0x3f800000, 0x3f800000,
    0x08000036, 0x001020c2, 0x00000001, 0x00004002, 0x00000000, 0x00000000, 0x00000000, 0x3f800000,
    0x0100003e, 0x54415453, 0x00000094, 0x00000008, 0x00000001, 0x00000000, 0x00000003, 0x00000001,
    0x00000001, 0x00000000, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000003, 0x00000001,
    0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
};

/* The pixels of a quad whose bits its number has return early, as in leave_ps_code
   struct V { float4 uv : UV; float4 pos : SV_Position; };
   RWStructuredBuffer<float4> shown : register(u1);
   Texture2D<float> image : register(t0);
   TextureCube<float> cube : register(t1);
   SamplerState plain : register(s0);
   SamplerComparisonState compare : register(s1);
   float4 main(V v) : SV_Target {
     const uint2 at = uint2(v.pos.xy);
     const uint to = 2 * (at.y * 32 + at.x);
     [branch] if (at.x >> 1 >> ((at.x & 1) + 2 * at.y) & 1)
       return 0;
     float compared = 0;
     [unroll] for (int mip = 1; mip < 5; mip++)
       compared += image.SampleCmp(compare, v.uv.xy, (mip - 0.5) / 8);
     shown[to] = float4(8 * image.Sample(plain, v.uv.xy), 8 * image.SampleBias(plain, v.uv.xy, 1), compared,
                        image.CalculateLevelOfDetail(plain, v.uv.xy));
     shown[to + 1] = float4(image.CalculateLevelOfDetailUnclamped(plain, v.uv.xy), 8 * cube.Sample(plain, v.uv.xyz),
                            8 * image.SampleLevel(plain, v.uv.xy, 2), 1);
     return 1;
   }
*/
static const DWORD leave_mips_ps_code[] = {
    0x43425844, 0xded1629b, 0x0e8a1d2f, 0x72099701, 0xf0b20afd, 0x00000001, 0x000007e4, 0x00000005,
    0x00000034, 0x000001d4, 0x00000224, 0x00000258, 0x00000748, 0x46454452, 0x00000198, 0x00000001,
    0x000000fc, 0x00000005, 0x0000003c, 0xffff0500, 0x00008100, 0x00000170, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x000000dc, 0x00000003,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x000000e2, 0x00000003,
    0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x00000003, 0x000000ea, 0x00000002,
    0x00000005, 0x00000004, 0xffffffff, 0x00000000, 0x00000001, 0x00000001, 0x000000f0, 0x00000002,
    0x00000005, 0x00000009, 0xffffffff, 0x00000001, 0x00000001, 0x00000001, 0x000000f5, 0x00000006,
    0x00000006, 0x00000001, 0x00000010, 0x00000001, 0x00000001, 0x00000001, 0x69616c70, 0x6f63006e,
    0x7261706d, 0x6d690065, 0x00656761, 0x65627563, 0x6f687300, 0xab006e77, 0x000000f5, 0x00000001,
    0x00000114, 0x00000010, 0x00000000, 0x00000003, 0x0000013c, 0x00000000, 0x00000010, 0x00000002,
    0x0000014c, 0x00000000, 0xffffffff, 0x00000000, 0xffffffff, 0x00000000, 0x656c4524, 0x746e656d,
    0x6f6c6600, 0x00347461, 0x00030001, 0x00040001, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000145, 0x7263694d, 0x666f736f, 0x52282074, 0x4c482029, 0x53204c53,
    0x65646168, 0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30, 0x4e475349, 0x00000048, 0x00000002,
    0x00000008, 0x00000038, 0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x0000070f, 0x0000003b,
    0x00000000, 0x00000001, 0x00000003, 0x00000001, 0x0000030f, 0x53005655, 0x6f505f56, 0x69746973,
    0xab006e6f, 0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000000,
    0x00000003, 0x00000000, 0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x58454853, 0x000004e8,
    0x00000050, 0x0000013a, 0x0100086a, 0x0300005a, 0x00106000, 0x00000000, 0x0300085a, 0x00106000,
    0x00000001, 0x04001858, 0x00107000, 0x00000000, 0x00005555, 0x04003058, 0x00107000, 0x00000001,
    0x00005555, 0x0400009e, 0x0011e000, 0x00000001, 0x00000010, 0x03001062, 0x00101072, 0x00000000,
    0x04002064, 0x00101032, 0x00000001, 0x00000001, 0x03000065, 0x001020f2, 0x00000000, 0x02000068,
    0x00000002, 0x0500001c, 0x00100032, 0x00000000, 0x00101046, 0x00000001, 0x07000055, 0x00100042,
    0x00000000, 0x0010000a, 0x00000000, 0x00004001, 0x00000001, 0x0b00008c, 0x00100082, 0x00000000,
    0x00004001, 0x0000001f, 0x00004001, 0x00000001, 0x0010001a, 0x00000000, 0x0010000a, 0x00000000,
    0x07000055, 0x00100042, 0x00000000, 0x0010002a, 0x00000000, 0x0010003a, 0x00000000, 0x07000001,
    0x00100042, 0x00000000, 0x0010002a, 0x00000000, 0x00004001, 0x00000001, 0x0304001f, 0x0010002a,
    0x00000000, 0x08000036, 0x001020f2, 0x00000000, 0x00004002, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x0100003e, 0x01000015, 0x07000029, 0x00100022, 0x00000000, 0x0010001a, 0x00000000,
    0x00004001, 0x00000005, 0x0700001e, 0x00100012, 0x00000000, 0x0010000a, 0x00000000, 0x0010001a,
    0x00000000, 0x07000029, 0x00100022, 0x00000000, 0x0010000a, 0x00000000, 0x00004001, 0x00000001,
    0x8d000046, 0x800000c2, 0x00155543, 0x00100042, 0x00000000, 0x00101046, 0x00000000, 0x00107006,
    0x00000000, 0x00106000, 0x00000001, 0x00004001, 0x3d800000, 0x8d000046, 0x800000c2, 0x00155543,
    0x00100082, 0x00000000, 0x00101046, 0x00000000, 0x00107006, 0x00000000, 0x00106000, 0x00000001,
    0x00004001, 0x3e400000, 0x07000000, 0x00100042, 0x00000000, 0x0010003a, 0x00000000, 0x0010002a,
    0x00000000, 0x8d000046, 0x800000c2, 0x00155543, 0x00100082, 0x00000000, 0x00101046, 0x00000000,
    0x00107006, 0x00000000, 0x00106000, 0x00000001, 0x00004001, 0x3ea00000, 0x07000000, 0x00100042,
    0x00000000, 0x0010003a, 0x00000000, 0x0010002a, 0x00000000, 0x8d000046, 0x800000c2, 0x00155543,
    0x00100082, 0x00000000, 0x00101046, 0x00000000, 0x00107006, 0x00000000, 0x00106000, 0x00000001,
    0x00004001, 0x3ee00000, 0x07000000, 0x00100042, 0x00000001, 0x0010003a, 0x00000000, 0x0010002a,
    0x00000000, 0x8b000045, 0x800000c2, 0x00155543, 0x00100042, 0x00000000, 0x00101046, 0x00000000,
    0x00107c96, 0x00000000, 0x00106000, 0x00000000, 0x07000038, 0x00100012, 0x00000001, 0x0010002a,
    0x00000000, 0x00004001, 0x41000000, 0x8d00004a, 0x800000c2, 0x00155543, 0x00100042, 0x00000000,
    0x00101046, 0x00000000, 0x00107c96, 0x00000000, 0x00106000, 0x00000000, 0x00004001, 0x3f800000,
    0x07000038, 0x00100022, 0x00000001, 0x0010002a, 0x00000000, 0x00004001, 0x41000000, 0x0900006c,
    0x00100082, 0x00000001, 0x00101046, 0x00000000, 0x0010700a, 0x00000000, 0x00106000, 0x00000000,
    0x090000a8, 0x0011e0f2, 0x00000001, 0x0010001a, 0x00000000, 0x00004001, 0x00000000, 0x00100e46,
    0x00000001, 0x0b00008c, 0x00100012, 0x00000000, 0x00004001, 0x0000001f, 0x00004001, 0x00000001,
    0x0010000a, 0x00000000, 0x00004001, 0x00000001, 0x0900006c, 0x00100012, 0x00000001, 0x00101046,
    0x00000000, 0x0010701a, 0x00000000, 0x00106000, 0x00000000, 0x8b000045, 0x80000182, 0x00155543,
    0x00100042, 0x00000000, 0x00101246, 0x00000000, 0x00107c96, 0x00000001, 0x00106000, 0x00000000,
    0x07000038, 0x00100022, 0x00000001, 0x0010002a, 0x00000000, 0x00004001, 0x41000000, 0x8d000048,
    0x800000c2, 0x00155543, 0x00100042, 0x00000000, 0x00101046, 0x00000000, 0x00107c96, 0x00000000,
    0x00106000, 0x00000000, 0x00004001, 0x40000000, 0x07000038, 0x00100042, 0x00000001, 0x0010002a,
    0x00000000, 0x00004001, 0x41000000, 0x05000036, 0x00100082, 0x00000001, 0x00004001, 0x3f800000,
    0x090000a8, 0x0011e0f2, 0x00000001, 0x0010000a, 0x00000000, 0x00004001, 0x00000000, 0x00100e46,
    0x00000001, 0x08000036, 0x001020f2, 0x00000000, 0x00004002, 0x3f800000, 0x3f800000, 0x3f800000,
    0x3f800000, 0x0100003e, 0x54415453, 0x00000094, 0x00000023, 0x00000002, 0x00000000, 0x00000003,
    0x00000007, 0x00000003, 0x00000003, 0x00000002, 0x00000001, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000002, 0x00000001, 0x00000004, 0x00000001, 0x00000000, 0x00000003,
    0x00000000, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000002,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000002,
};

/* Draws a triangle with count_ps_code into a target with the samples, or without a target, and counts it in an occlusion
   query. The triangle ends far outside of the pixels but in the viewport, since Metal runs the pixel shader twice in a
   pixel that lies in both parts of a clipped one. A second draw has the forced count "then", if that is not 0. With
   "in_list" the draws are in a command list, which the immediate context executes in its query. */
static HRESULT count_samples(ID3D11Device *device, ID3D11DeviceContext *context, UINT samples, UINT forced, UINT then,
                             UINT mask, BOOL in_list, UINT counts[COUNTS], UINT64 *counted)
{
    D3D11_TEXTURE2D_DESC desc = {COUNTS_SIZE, COUNTS_SIZE, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {samples, 0},
                                 D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    D3D11_RASTERIZER_DESC1 raster_desc = {.FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE,
                                          .DepthClipEnable = TRUE, .ScissorEnable = TRUE,
                                          .ForcedSampleCount = forced};
    const D3D11_VIEWPORT viewport = {0.5f, 0, 4 * COUNTS_SIZE, 4 * COUNTS_SIZE, 0, 1};
    const D3D11_RECT scissor = {0, 0, COUNTS_SIZE, COUNTS_SIZE};
    const D3D11_QUERY_DESC query_desc = {D3D11_QUERY_OCCLUSION, 0};
    ID3D11Buffer *buffer = NULL, *staging = NULL;
    ID3D11UnorderedAccessView *uav = NULL;
    ID3D11RasterizerState1 *raster = NULL, *second = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    ID3D11Texture2D *target = NULL;
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    ID3D11DeviceContext *draws = context;
    ID3D11Device1 *device1 = NULL;
    ID3D11CommandList *list;
    ID3D11Query *query = NULL;
    D3D11_MAPPED_SUBRESOURCE map;
    ULONGLONG start;
    HRESULT hr;

    if (FAILED(hr = ID3D11Device_QueryInterface(device, &IID_ID3D11Device1, (void **)&device1))
        || FAILED(hr = ID3D11Device1_CreateRasterizerState1(device1, &raster_desc, &raster))
        || FAILED(hr = ID3D11Device_CreateVertexShader(device, half_vs_code, sizeof(half_vs_code), NULL, &vs))
        || FAILED(hr = ID3D11Device_CreatePixelShader(device, count_ps_code, sizeof(count_ps_code), NULL, &ps))
        || FAILED(hr = create_uav(device, COUNTS * 4, 4, DXGI_FORMAT_UNKNOWN, COUNTS, 0, &buffer, &uav))
        || FAILED(hr = ID3D11Device_CreateQuery(device, &query_desc, &query)))
        return hr;
    raster_desc.ForcedSampleCount = then;
    if (then && FAILED(hr = ID3D11Device1_CreateRasterizerState1(device1, &raster_desc, &second)))
        return hr;
    if (samples
        && (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &target))
            || FAILED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target, NULL, &rtv))))
        return hr;
    if (in_list && FAILED(hr = ID3D11Device_CreateDeferredContext(device, 0, &draws)))
        return hr;
    ID3D11DeviceContext_Begin(context, (ID3D11Asynchronous *)query);
    ID3D11DeviceContext_RSSetState(draws, (ID3D11RasterizerState *)raster);
    ID3D11DeviceContext_RSSetViewports(draws, 1, &viewport);
    ID3D11DeviceContext_RSSetScissorRects(draws, 1, &scissor);
    ID3D11DeviceContext_IASetPrimitiveTopology(draws, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(draws, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(draws, ps, NULL, 0);
    ID3D11DeviceContext_OMSetBlendState(draws, NULL, NULL, mask);
    ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(draws, samples != 0, &rtv, NULL, 1, 1, &uav, NULL);
    ID3D11DeviceContext_Draw(draws, 3, 0);
    if (then)
    {
        ID3D11DeviceContext_RSSetState(draws, (ID3D11RasterizerState *)second);
        ID3D11DeviceContext_Draw(draws, 3, 0);
        ID3D11RasterizerState1_Release(second);
    }
    if (in_list)
    {
        if (FAILED(hr = ID3D11DeviceContext_FinishCommandList(draws, FALSE, &list)))
            return hr;
        ID3D11DeviceContext_ExecuteCommandList(context, list, FALSE);
        ID3D11CommandList_Release(list);
        ID3D11DeviceContext_Release(draws);
    }
    ID3D11DeviceContext_End(context, (ID3D11Asynchronous *)query);
    ID3D11DeviceContext_ClearState(context);
    if (FAILED(hr = map_buffer(device, context, buffer, COUNTS * 4, &staging, &map)))
        return hr;
    memcpy(counts, map.pData, COUNTS * 4);
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
    start = GetTickCount64();
    while ((hr = ID3D11DeviceContext_GetData(context, (ID3D11Asynchronous *)query, counted, sizeof(*counted), 0))
           == S_FALSE && GetTickCount64() - start < QUERY_WAIT_MS)
        Sleep(1);
    if (hr == S_FALSE)
        hr = E_FAIL;

    if (samples)
    {
        ID3D11RenderTargetView_Release(rtv);
        ID3D11Texture2D_Release(target);
    }
    ID3D11Query_Release(query);
    ID3D11Buffer_Release(staging);
    ID3D11UnorderedAccessView_Release(uav);
    ID3D11Buffer_Release(buffer);
    ID3D11PixelShader_Release(ps);
    ID3D11VertexShader_Release(vs);
    ID3D11RasterizerState1_Release(raster);
    ID3D11Device1_Release(device1);
    return hr;
}

static int check_sample_counts(ID3D11Device *device, ID3D11DeviceContext *context)
{
    /* The runs in a pixel of the first column, of which the triangle covers the right half, with samples 1 and 3 of 4,
       and in one of the others, which it covers whole. The count is only checked without a target. In the row without
       a target and a forced count WARP has no run and counts 0: DXMT follows D3D11.3 3.5.6.4, not WARP */
    static const struct
    {
        UINT samples, forced, then, mask, first, others, counted;
        BOOL in_list;
    } rows[] = {
        {4, 0, 0, ~0u, 1, 1, 0}, {4, 0, 0, 0x8, 1, 1, 0}, {4, 0, 0, 0x4, 0, 1, 0}, {4, 0, 0, 0x10, 0, 0, 0},
        {1, 4, 0, 0x2, 1, 1, 0}, {0, 0, 0, 0x2, 1, 1, 4 * 4},
        {0, 4, 0, ~0u, 1, 1, 4 * (2 + 3 * 4)}, {0, 8, 0, ~0u, 1, 1, 4 * (4 + 3 * 8)},
        {0, 4, 0, 0x10, 1, 1, 4 * (2 + 3 * 4)}, {0, 4, 8, ~0u, 2, 2, 4 * (2 + 3 * 4) + 4 * (4 + 3 * 8)},
        {0, 4, 0, ~0u, 1, 1, 4 * (2 + 3 * 4), TRUE},
        {0, 4, 8, ~0u, 2, 2, 4 * (2 + 3 * 4) + 4 * (4 + 3 * 8), TRUE},
    };
    UINT counts[COUNTS], i, j, bad = 0;
    UINT64 counted;
    HRESULT hr;

    for (i = 0; i < ARRAYSIZE(rows); i++)
    {
        UINT wrong = 0;

        if (FAILED(hr = count_samples(device, context, rows[i].samples, rows[i].forced, rows[i].then, rows[i].mask,
                                      rows[i].in_list, counts, &counted)))
        {
            printf(PREFIX "sample-counts: a call failed, %#lx\n", (unsigned long)hr);
            return 3;
        }
        for (j = 0; j < COUNTS; j++)
            wrong += counts[j] != (j % COUNTS_SIZE ? rows[i].others : rows[i].first);
        if (wrong || (!rows[i].samples && counted != rows[i].counted))
        {
            printf(PREFIX "sample-counts: %u samples, %u forced, then %u, mask %#x%s: %u of %u pixels wrong, runs %u"
                          " and %u, want %u and %u, counted %llu, want %u\n", rows[i].samples, rows[i].forced,
                   rows[i].then, rows[i].mask, rows[i].in_list ? ", in a list" : "", wrong, COUNTS, counts[0], counts[1],
                   rows[i].first, rows[i].others, (unsigned long long)counted, rows[i].counted);
            bad++;
        }
    }
    printf(PREFIX "sample-counts: %u of %u draws wrong\n", bad, (UINT)ARRAYSIZE(rows));
    printf(PREFIX "sample-counts check %s\n", bad ? "FAILED" : "ok");
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

static int check_resource_clamp(ID3D11Device *device, ID3D11DeviceContext *context)
{
    /* Each mip holds its number plus one. A sample reads no mip before the clamp, a load and a gather, which name their
       mip, read 0 from one before the mip that holds the clamp, and a view all of whose mips are before it reads 0.
       DXMT reads those through a null texture. Metal gives 0 for it and its validation reports it, so the bundle step
       does not run this case with the validation */
    static const struct
    {
        float clamp, want[2][4];
    } rows[] = {
        {0, {{3, 1, 2, 1}, {2, 2, 1, 4}}},
        {2.5f, {{3.5f, 3.5f, 0, 0}, {3.5f, 0, 0, 4}}},
        {0.5f, {{3, 1.5f, 2, 1}, {2, 2, 1.5f, 4}}},
        {0, {{3, 1, 2, 1}, {2, 2, 1, 4}}},
    };
    static const UINT mips[3][2] = {{0, ROUND_MIPS}, {1, ROUND_MIPS - 1}, {0, 2}};
    D3D11_TEXTURE2D_DESC desc = {ROUND_SIZE, ROUND_SIZE, ROUND_MIPS, 1, DXGI_FORMAT_R32_FLOAT, {1, 0},
                                 D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0,
                                 D3D11_RESOURCE_MISC_RESOURCE_CLAMP};
    D3D11_SAMPLER_DESC sampler_desc = {.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR,
                                       .AddressU = D3D11_TEXTURE_ADDRESS_WRAP, .AddressV = D3D11_TEXTURE_ADDRESS_WRAP,
                                       .AddressW = D3D11_TEXTURE_ADDRESS_WRAP, .MaxAnisotropy = 1,
                                       .ComparisonFunc = D3D11_COMPARISON_NEVER, .MaxLOD = D3D11_FLOAT32_MAX};
    D3D11_SHADER_RESOURCE_VIEW_DESC view = {.Format = DXGI_FORMAT_R32_FLOAT,
                                            .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D};
    static float texels[ROUND_MIPS][ROUND_SIZE * ROUND_SIZE];
    D3D11_SUBRESOURCE_DATA data[ROUND_MIPS];
    ID3D11ShaderResourceView *srvs[3] = {0};
    ID3D11SamplerState *sampler = NULL;
    D3D11_MAPPED_SUBRESOURCE maps[2];
    ID3D11Texture2D *copies[2], *image = NULL;
    UINT i, k, bad = 0;
    HRESULT hr;

    for (i = 0; i < ROUND_MIPS; i++)
    {
        for (k = 0; k < ROUND_SIZE * ROUND_SIZE; k++)
            texels[i][k] = i + 1;
        data[i] = (D3D11_SUBRESOURCE_DATA){texels[i], ROUND_SIZE * sizeof(float), 0};
    }
    if (SUCCEEDED(hr = ID3D11Device_CreateTexture2D(device, &desc, data, &image)))
        hr = ID3D11Device_CreateSamplerState(device, &sampler_desc, &sampler);
    for (i = 0; SUCCEEDED(hr) && i < ARRAYSIZE(srvs); i++)
    {
        view.Texture2D.MostDetailedMip = mips[i][0];
        view.Texture2D.MipLevels = mips[i][1];
        hr = ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)image, &view, &srvs[i]);
    }
    for (i = 0; SUCCEEDED(hr) && i < ARRAYSIZE(rows); i++)
    {
        ID3D11DeviceContext_PSSetShaderResources(context, 0, ARRAYSIZE(srvs), srvs);
        ID3D11DeviceContext_PSSetSamplers(context, 0, 1, &sampler);
        ID3D11DeviceContext_SetResourceMinLOD(context, (ID3D11Resource *)image, rows[i].clamp);
        hr = draw_corners(device, context, clamp_ps_code, sizeof(clamp_ps_code), BIAS_WIDTH, 2, NULL, copies, maps);
        if (SUCCEEDED(hr))
            bad += check_targets(context, "resource-clamp", BIAS_WIDTH, 2, rows[i].want, copies, maps);
    }
    if (FAILED(hr))
    {
        printf(PREFIX "resource-clamp: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    printf(PREFIX "resource-clamp: %u of %u pixels wrong\n", bad, (UINT)ARRAYSIZE(rows) * 2 * BIAS_WIDTH * 2);
    printf(PREFIX "resource-clamp check %s\n", bad ? "FAILED" : "ok");
    for (i = 0; i < ARRAYSIZE(srvs); i++)
        ID3D11ShaderResourceView_Release(srvs[i]);
    ID3D11SamplerState_Release(sampler);
    ID3D11Texture2D_Release(image);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

/* Mips by their numbers in eighths, read by all sample functions
   struct V { float4 uv : UV; float4 pos : SV_Position; };
   Texture2D<float> image : register(t0);
   TextureCube<float> cube : register(t1);
   RWStructuredBuffer<float4> results : register(u0);
   SamplerState plain : register(s0);
   SamplerComparisonState compare : register(s1);
   void main(V v, out float4 first : SV_Target0, out float4 second : SV_Target1) {
     const float2 at = v.uv.xy / float2(160, 240), dx = float2(1.0 / 16, 0), dy = float2(0, 1.0 / 16);
     float4 compared = 0;
     [unroll] for (int mip = 1; mip < 5; mip++)
       compared.xy += float2(image.SampleCmp(compare, at, (mip - 0.5) / 8), image.SampleCmpLevelZero(compare, at, (mip - 0.5) / 8));
     first = 8 * float4(image.Sample(plain, at), image.SampleBias(plain, at, 1), image.SampleLevel(plain, at, 0),
                        image.SampleGrad(plain, at, dx, dy));
     second = float4(compared.xy, 8 * image.SampleLevel(plain, at, 2), image.CalculateLevelOfDetail(plain, at));
   }
   void main_cube(V v, out float4 first : SV_Target0, out float4 second : SV_Target1) {
     const float3 at = float3(v.uv.xy / float2(200, 240), 1), dx = float3(1.0 / 16, 0, 0), dy = float3(0, 1.0 / 16, 0);
     float4 compared = 0;
     [unroll] for (int mip = 1; mip < 5; mip++)
       compared.xy += float2(cube.SampleCmp(compare, at, (mip - 0.5) / 8), cube.SampleCmpLevelZero(compare, at, (mip - 0.5) / 8));
     first = 8 * float4(cube.Sample(plain, at), cube.SampleBias(plain, at, 1), cube.SampleLevel(plain, at, 0),
                        cube.SampleGrad(plain, at, dx, dy));
     second = float4(compared.xy, 8 * cube.SampleLevel(plain, at, 2), cube.CalculateLevelOfDetail(plain, at));
   }
   [numthreads(1, 1, 1)] void main_cs() {
     const float3 at = float3(0.25, 0.25, 1), dx = float3(1.0 / 16, 0, 0), dy = float3(0, 1.0 / 16, 0);
     float4 compared = 0;
     [unroll] for (int mip = 1; mip < 5; mip++)
       compared.xy += float2(image.SampleCmpLevelZero(compare, at.xy, (mip - 0.5) / 8), cube.SampleCmpLevelZero(compare, at, (mip - 0.5) / 8));
     results[0] = 8 * float4(image.SampleLevel(plain, at.xy, 0), image.SampleGrad(plain, at.xy, dx.xy, dy.xy),
                             cube.SampleLevel(plain, at, 0), cube.SampleGrad(plain, at, dx, dy));
     results[1] = float4(compared.xy, 8 * image.SampleLevel(plain, at.xy, 2), 8 * cube.SampleLevel(plain, at, 2));
   }
*/
static const DWORD limit_ps_code[] = {
    0x43425844, 0x8953f113, 0x800b2492, 0x3f1b7754, 0xcf5bf3b1, 0x00000001, 0x00000658, 0x00000005,
    0x00000034, 0x00000114, 0x00000164, 0x000001b0, 0x000005bc, 0x46454452, 0x000000d8, 0x00000000,
    0x00000000, 0x00000003, 0x0000003c, 0xffff0500, 0x00000100, 0x000000b0, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x0000009c, 0x00000003,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x000000a2, 0x00000003,
    0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x00000003, 0x000000aa, 0x00000002,
    0x00000005, 0x00000004, 0xffffffff, 0x00000000, 0x00000001, 0x00000001, 0x69616c70, 0x6f63006e,
    0x7261706d, 0x6d690065, 0x00656761, 0x7263694d, 0x666f736f, 0x52282074, 0x4c482029, 0x53204c53,
    0x65646168, 0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30, 0x4e475349, 0x00000048, 0x00000002,
    0x00000008, 0x00000038, 0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x0000030f, 0x0000003b,
    0x00000000, 0x00000001, 0x00000003, 0x00000001, 0x0000000f, 0x53005655, 0x6f505f56, 0x69746973,
    0xab006e6f, 0x4e47534f, 0x00000044, 0x00000002, 0x00000008, 0x00000038, 0x00000000, 0x00000000,
    0x00000003, 0x00000000, 0x0000000f, 0x00000038, 0x00000001, 0x00000000, 0x00000003, 0x00000001,
    0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x58454853, 0x00000404, 0x00000050, 0x00000101,
    0x0100086a, 0x0300005a, 0x00106000, 0x00000000, 0x0300085a, 0x00106000, 0x00000001, 0x04001858,
    0x00107000, 0x00000000, 0x00005555, 0x03001062, 0x00101032, 0x00000000, 0x03000065, 0x001020f2,
    0x00000000, 0x03000065, 0x001020f2, 0x00000001, 0x02000068, 0x00000003, 0x0a000038, 0x00100032,
    0x00000000, 0x00101046, 0x00000000, 0x00004002, 0x3bcccccd, 0x3b888889, 0x00000000, 0x00000000,
    0x8b000045, 0x800000c2, 0x00155543, 0x00100012, 0x00000001, 0x00100046, 0x00000000, 0x00107e46,
    0x00000000, 0x00106000, 0x00000000, 0x8d00004a, 0x800000c2, 0x00155543, 0x00100022, 0x00000001,
    0x00100046, 0x00000000, 0x00107e16, 0x00000000, 0x00106000, 0x00000000, 0x00004001, 0x3f800000,
    0x8d000048, 0x800000c2, 0x00155543, 0x00100042, 0x00000001, 0x00100046, 0x00000000, 0x00107c96,
    0x00000000, 0x00106000, 0x00000000, 0x00004001, 0x00000000, 0x95000049, 0x800000c2, 0x00155543,
    0x00100082, 0x00000001, 0x00100046, 0x00000000, 0x00107396, 0x00000000, 0x00106000, 0x00000000,
    0x00004002, 0x3d800000, 0x00000000, 0x00000000, 0x00000000, 0x00004002, 0x00000000, 0x3d800000,
    0x00000000, 0x00000000, 0x0a000038, 0x001020f2, 0x00000000, 0x00100e46, 0x00000001, 0x00004002,
    0x41000000, 0x41000000, 0x41000000, 0x41000000, 0x8d000046, 0x800000c2, 0x00155543, 0x00100012,
    0x00000001, 0x00100046, 0x00000000, 0x00107006, 0x00000000, 0x00106000, 0x00000001, 0x00004001,
    0x3d800000, 0x8d000047, 0x800000c2, 0x00155543, 0x00100022, 0x00000001, 0x00100046, 0x00000000,
    0x00107006, 0x00000000, 0x00106000, 0x00000001, 0x00004001, 0x3d800000, 0x8d000046, 0x800000c2,
    0x00155543, 0x00100012, 0x00000002, 0x00100046, 0x00000000, 0x00107006, 0x00000000, 0x00106000,
    0x00000001, 0x00004001, 0x3e400000, 0x8d000047, 0x800000c2, 0x00155543, 0x00100022, 0x00000002,
    0x00100046, 0x00000000, 0x00107006, 0x00000000, 0x00106000, 0x00000001, 0x00004001, 0x3e400000,
    0x07000000, 0x001000c2, 0x00000000, 0x00100406, 0x00000001, 0x00100406, 0x00000002, 0x8d000046,
    0x800000c2, 0x00155543, 0x00100012, 0x00000001, 0x00100046, 0x00000000, 0x00107006, 0x00000000,
    0x00106000, 0x00000001, 0x00004001, 0x3ea00000, 0x8d000047, 0x800000c2, 0x00155543, 0x00100022,
    0x00000001, 0x00100046, 0x00000000, 0x00107006, 0x00000000, 0x00106000, 0x00000001, 0x00004001,
    0x3ea00000, 0x07000000, 0x001000c2, 0x00000000, 0x00100ea6, 0x00000000, 0x00100406, 0x00000001,
    0x8d000046, 0x800000c2, 0x00155543, 0x00100012, 0x00000001, 0x00100046, 0x00000000, 0x00107006,
    0x00000000, 0x00106000, 0x00000001, 0x00004001, 0x3ee00000, 0x8d000047, 0x800000c2, 0x00155543,
    0x00100022, 0x00000001, 0x00100046, 0x00000000, 0x00107006, 0x00000000, 0x00106000, 0x00000001,
    0x00004001, 0x3ee00000, 0x07000000, 0x00102032, 0x00000001, 0x00100ae6, 0x00000000, 0x00100046,
    0x00000001, 0x8d000048, 0x800000c2, 0x00155543, 0x00100042, 0x00000000, 0x00100046, 0x00000000,
    0x00107c96, 0x00000000, 0x00106000, 0x00000000, 0x00004001, 0x40000000, 0x0900006c, 0x00102082,
    0x00000001, 0x00100046, 0x00000000, 0x0010700a, 0x00000000, 0x00106000, 0x00000000, 0x07000038,
    0x00102042, 0x00000001, 0x0010002a, 0x00000000, 0x00004001, 0x41000000, 0x0100003e, 0x54415453,
    0x00000094, 0x00000015, 0x00000003, 0x00000000, 0x00000003, 0x00000006, 0x00000000, 0x00000000,
    0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001,
    0x00000002, 0x00000008, 0x00000001, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
};

static const DWORD limit_cube_ps_code[] = {
    0x43425844, 0x0257c8a2, 0x6fdb2383, 0x178cf1bb, 0x8408d375, 0x00000001, 0x0000066c, 0x00000005,
    0x00000034, 0x00000114, 0x00000164, 0x000001b0, 0x000005d0, 0x46454452, 0x000000d8, 0x00000000,
    0x00000000, 0x00000003, 0x0000003c, 0xffff0500, 0x00000100, 0x000000af, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x0000009c, 0x00000003,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x000000a2, 0x00000003,
    0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x00000003, 0x000000aa, 0x00000002,
    0x00000005, 0x00000009, 0xffffffff, 0x00000001, 0x00000001, 0x00000001, 0x69616c70, 0x6f63006e,
    0x7261706d, 0x75630065, 0x4d006562, 0x6f726369, 0x74666f73, 0x29522820, 0x534c4820, 0x6853204c,
    0x72656461, 0x6d6f4320, 0x656c6970, 0x30312072, 0xab00312e, 0x4e475349, 0x00000048, 0x00000002,
    0x00000008, 0x00000038, 0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x0000030f, 0x0000003b,
    0x00000000, 0x00000001, 0x00000003, 0x00000001, 0x0000000f, 0x53005655, 0x6f505f56, 0x69746973,
    0xab006e6f, 0x4e47534f, 0x00000044, 0x00000002, 0x00000008, 0x00000038, 0x00000000, 0x00000000,
    0x00000003, 0x00000000, 0x0000000f, 0x00000038, 0x00000001, 0x00000000, 0x00000003, 0x00000001,
    0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x58454853, 0x00000418, 0x00000050, 0x00000106,
    0x0100086a, 0x0300005a, 0x00106000, 0x00000000, 0x0300085a, 0x00106000, 0x00000001, 0x04003058,
    0x00107000, 0x00000001, 0x00005555, 0x03001062, 0x00101032, 0x00000000, 0x03000065, 0x001020f2,
    0x00000000, 0x03000065, 0x001020f2, 0x00000001, 0x02000068, 0x00000003, 0x0a000038, 0x00100032,
    0x00000000, 0x00101046, 0x00000000, 0x00004002, 0x3ba3d70a, 0x3b888889, 0x00000000, 0x00000000,
    0x05000036, 0x00100042, 0x00000000, 0x00004001, 0x3f800000, 0x8b000045, 0x80000182, 0x00155543,
    0x00100012, 0x00000001, 0x00100246, 0x00000000, 0x00107e46, 0x00000001, 0x00106000, 0x00000000,
    0x8d00004a, 0x80000182, 0x00155543, 0x00100022, 0x00000001, 0x00100246, 0x00000000, 0x00107e16,
    0x00000001, 0x00106000, 0x00000000, 0x00004001, 0x3f800000, 0x8d000048, 0x80000182, 0x00155543,
    0x00100042, 0x00000001, 0x00100246, 0x00000000, 0x00107c96, 0x00000001, 0x00106000, 0x00000000,
    0x00004001, 0x00000000, 0x95000049, 0x80000182, 0x00155543, 0x00100082, 0x00000001, 0x00100246,
    0x00000000, 0x00107396, 0x00000001, 0x00106000, 0x00000000, 0x00004002, 0x3d800000, 0x00000000,
    0x00000000, 0x00000000, 0x00004002, 0x00000000, 0x3d800000, 0x00000000, 0x00000000, 0x0a000038,
    0x001020f2, 0x00000000, 0x00100e46, 0x00000001, 0x00004002, 0x41000000, 0x41000000, 0x41000000,
    0x41000000, 0x8d000046, 0x80000182, 0x00155543, 0x00100012, 0x00000001, 0x00100246, 0x00000000,
    0x00107006, 0x00000001, 0x00106000, 0x00000001, 0x00004001, 0x3d800000, 0x8d000047, 0x80000182,
    0x00155543, 0x00100022, 0x00000001, 0x00100246, 0x00000000, 0x00107006, 0x00000001, 0x00106000,
    0x00000001, 0x00004001, 0x3d800000, 0x8d000046, 0x80000182, 0x00155543, 0x00100012, 0x00000002,
    0x00100246, 0x00000000, 0x00107006, 0x00000001, 0x00106000, 0x00000001, 0x00004001, 0x3e400000,
    0x8d000047, 0x80000182, 0x00155543, 0x00100022, 0x00000002, 0x00100246, 0x00000000, 0x00107006,
    0x00000001, 0x00106000, 0x00000001, 0x00004001, 0x3e400000, 0x07000000, 0x00100032, 0x00000001,
    0x00100046, 0x00000001, 0x00100046, 0x00000002, 0x8d000046, 0x80000182, 0x00155543, 0x00100012,
    0x00000002, 0x00100246, 0x00000000, 0x00107006, 0x00000001, 0x00106000, 0x00000001, 0x00004001,
    0x3ea00000, 0x8d000047, 0x80000182, 0x00155543, 0x00100022, 0x00000002, 0x00100246, 0x00000000,
    0x00107006, 0x00000001, 0x00106000, 0x00000001, 0x00004001, 0x3ea00000, 0x07000000, 0x00100032,
    0x00000001, 0x00100046, 0x00000001, 0x00100046, 0x00000002, 0x8d000046, 0x80000182, 0x00155543,
    0x00100012, 0x00000002, 0x00100246, 0x00000000, 0x00107006, 0x00000001, 0x00106000, 0x00000001,
    0x00004001, 0x3ee00000, 0x8d000047, 0x80000182, 0x00155543, 0x00100022, 0x00000002, 0x00100246,
    0x00000000, 0x00107006, 0x00000001, 0x00106000, 0x00000001, 0x00004001, 0x3ee00000, 0x07000000,
    0x00102032, 0x00000001, 0x00100046, 0x00000001, 0x00100046, 0x00000002, 0x8d000048, 0x80000182,
    0x00155543, 0x00100082, 0x00000000, 0x00100246, 0x00000000, 0x00107396, 0x00000001, 0x00106000,
    0x00000000, 0x00004001, 0x40000000, 0x0900006c, 0x00102082, 0x00000001, 0x00100246, 0x00000000,
    0x0010700a, 0x00000001, 0x00106000, 0x00000000, 0x07000038, 0x00102042, 0x00000001, 0x0010003a,
    0x00000000, 0x00004001, 0x41000000, 0x0100003e, 0x54415453, 0x00000094, 0x00000016, 0x00000003,
    0x00000000, 0x00000003, 0x00000006, 0x00000000, 0x00000000, 0x00000001, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000002, 0x00000008, 0x00000001,
    0x00000001, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000,
};

static const DWORD limit_cs_code[] = {
    0x43425844, 0xffd74a5c, 0x5f2371ad, 0x044635e7, 0xb848c004, 0x00000001, 0x000007c8, 0x00000005,
    0x00000034, 0x000001d8, 0x000001e8, 0x000001f8, 0x0000072c, 0x46454452, 0x0000019c, 0x00000001,
    0x00000100, 0x00000005, 0x0000003c, 0x43530500, 0x00000100, 0x00000174, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x000000dc, 0x00000003,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x000000e2, 0x00000003,
    0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x00000003, 0x000000ea, 0x00000002,
    0x00000005, 0x00000004, 0xffffffff, 0x00000000, 0x00000001, 0x00000001, 0x000000f0, 0x00000002,
    0x00000005, 0x00000009, 0xffffffff, 0x00000001, 0x00000001, 0x00000001, 0x000000f5, 0x00000006,
    0x00000006, 0x00000001, 0x00000010, 0x00000000, 0x00000001, 0x00000001, 0x69616c70, 0x6f63006e,
    0x7261706d, 0x6d690065, 0x00656761, 0x65627563, 0x73657200, 0x73746c75, 0xababab00, 0x000000f5,
    0x00000001, 0x00000118, 0x00000010, 0x00000000, 0x00000003, 0x00000140, 0x00000000, 0x00000010,
    0x00000002, 0x00000150, 0x00000000, 0xffffffff, 0x00000000, 0xffffffff, 0x00000000, 0x656c4524,
    0x746e656d, 0x6f6c6600, 0x00347461, 0x00030001, 0x00040001, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000149, 0x7263694d, 0x666f736f, 0x52282074, 0x4c482029,
    0x53204c53, 0x65646168, 0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30, 0x4e475349, 0x00000008,
    0x00000000, 0x00000008, 0x4e47534f, 0x00000008, 0x00000000, 0x00000008, 0x58454853, 0x0000052c,
    0x00050050, 0x0000014b, 0x0100086a, 0x0300005a, 0x00106000, 0x00000000, 0x0300085a, 0x00106000,
    0x00000001, 0x04001858, 0x00107000, 0x00000000, 0x00005555, 0x04003058, 0x00107000, 0x00000001,
    0x00005555, 0x0400009e, 0x0011e000, 0x00000000, 0x00000010, 0x02000068, 0x00000002, 0x0400009b,
    0x00000001, 0x00000001, 0x00000001, 0x90000048, 0x800000c2, 0x00155543, 0x00100012, 0x00000000,
    0x00004002, 0x3e800000, 0x3e800000, 0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x00106000,
    0x00000000, 0x00004001, 0x00000000, 0x98000049, 0x800000c2, 0x00155543, 0x00100022, 0x00000000,
    0x00004002, 0x3e800000, 0x3e800000, 0x00000000, 0x00000000, 0x00107e16, 0x00000000, 0x00106000,
    0x00000000, 0x00004002, 0x3d800000, 0x00000000, 0x00000000, 0x00000000, 0x00004002, 0x00000000,
    0x3d800000, 0x00000000, 0x00000000, 0x90000048, 0x80000182, 0x00155543, 0x00100042, 0x00000000,
    0x00004002, 0x3e800000, 0x3e800000, 0x3f800000, 0x00000000, 0x00107c96, 0x00000001, 0x00106000,
    0x00000000, 0x00004001, 0x00000000, 0x98000049, 0x80000182, 0x00155543, 0x00100082, 0x00000000,
    0x00004002, 0x3e800000, 0x3e800000, 0x3f800000, 0x00000000, 0x00107396, 0x00000001, 0x00106000,
    0x00000000, 0x00004002, 0x3d800000, 0x00000000, 0x00000000, 0x00000000, 0x00004002, 0x00000000,
    0x3d800000, 0x00000000, 0x00000000, 0x0a000038, 0x001000f2, 0x00000000, 0x00100e46, 0x00000000,
    0x00004002, 0x41000000, 0x41000000, 0x41000000, 0x41000000, 0x090000a8, 0x0011e0f2, 0x00000000,
    0x00004001, 0x00000000, 0x00004001, 0x00000000, 0x00100e46, 0x00000000, 0x90000047, 0x800000c2,
    0x00155543, 0x00100012, 0x00000000, 0x00004002, 0x3e800000, 0x3e800000, 0x00000000, 0x00000000,
    0x00107006, 0x00000000, 0x00106000, 0x00000001, 0x00004001, 0x3d800000, 0x90000047, 0x80000182,
    0x00155543, 0x00100022, 0x00000000, 0x00004002, 0x3e800000, 0x3e800000, 0x3f800000, 0x00000000,
    0x00107006, 0x00000001, 0x00106000, 0x00000001, 0x00004001, 0x3d800000, 0x90000047, 0x800000c2,
    0x00155543, 0x00100012, 0x00000001, 0x00004002, 0x3e800000, 0x3e800000, 0x00000000, 0x00000000,
    0x00107006, 0x00000000, 0x00106000, 0x00000001, 0x00004001, 0x3e400000, 0x90000047, 0x80000182,
    0x00155543, 0x00100022, 0x00000001, 0x00004002, 0x3e800000, 0x3e800000, 0x3f800000, 0x00000000,
    0x00107006, 0x00000001, 0x00106000, 0x00000001, 0x00004001, 0x3e400000, 0x07000000, 0x00100032,
    0x00000000, 0x00100046, 0x00000000, 0x00100046, 0x00000001, 0x90000047, 0x800000c2, 0x00155543,
    0x00100012, 0x00000001, 0x00004002, 0x3e800000, 0x3e800000, 0x00000000, 0x00000000, 0x00107006,
    0x00000000, 0x00106000, 0x00000001, 0x00004001, 0x3ea00000, 0x90000047, 0x80000182, 0x00155543,
    0x00100022, 0x00000001, 0x00004002, 0x3e800000, 0x3e800000, 0x3f800000, 0x00000000, 0x00107006,
    0x00000001, 0x00106000, 0x00000001, 0x00004001, 0x3ea00000, 0x07000000, 0x00100032, 0x00000000,
    0x00100046, 0x00000000, 0x00100046, 0x00000001, 0x90000047, 0x800000c2, 0x00155543, 0x00100012,
    0x00000001, 0x00004002, 0x3e800000, 0x3e800000, 0x00000000, 0x00000000, 0x00107006, 0x00000000,
    0x00106000, 0x00000001, 0x00004001, 0x3ee00000, 0x90000047, 0x80000182, 0x00155543, 0x00100022,
    0x00000001, 0x00004002, 0x3e800000, 0x3e800000, 0x3f800000, 0x00000000, 0x00107006, 0x00000001,
    0x00106000, 0x00000001, 0x00004001, 0x3ee00000, 0x07000000, 0x00100032, 0x00000000, 0x00100046,
    0x00000000, 0x00100046, 0x00000001, 0x90000048, 0x800000c2, 0x00155543, 0x00100012, 0x00000001,
    0x00004002, 0x3e800000, 0x3e800000, 0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x00106000,
    0x00000000, 0x00004001, 0x40000000, 0x07000038, 0x00100042, 0x00000000, 0x0010000a, 0x00000001,
    0x00004001, 0x41000000, 0x90000048, 0x80000182, 0x00155543, 0x00100012, 0x00000001, 0x00004002,
    0x3e800000, 0x3e800000, 0x3f800000, 0x00000000, 0x00107e46, 0x00000001, 0x00106000, 0x00000000,
    0x00004001, 0x40000000, 0x07000038, 0x00100082, 0x00000000, 0x0010000a, 0x00000001, 0x00004001,
    0x41000000, 0x090000a8, 0x0011e0f2, 0x00000000, 0x00004001, 0x00000001, 0x00004001, 0x00000000,
    0x00100e46, 0x00000000, 0x0100003e, 0x54415453, 0x00000094, 0x00000017, 0x00000002, 0x00000000,
    0x00000000, 0x00000006, 0x00000000, 0x00000000, 0x00000001, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000004, 0x00000008, 0x00000000, 0x00000002,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000002,
};

/* The mips that limit_ps_code reads, with a clamp that the shader passes
   struct V { float4 uv : UV; float4 pos : SV_Position; };
   cbuffer Draw : register(b0) { float low; };
   Texture2D<float> image : register(t0);
   TextureCube<float> cube : register(t1);
   SamplerState plain : register(s0);
   SamplerComparisonState compare : register(s1);
   void main(V v, out float4 first : SV_Target0, out float4 second : SV_Target1) {
     const float2 at = v.uv.xy / float2(160, 240);
     const float3 way = float3(v.uv.xy / float2(200, 240), 1), dx = float3(1.0 / 16, 0, 0), dy = float3(0, 1.0 / 16, 0);
     float2 compared = 0;
     [unroll] for (int mip = 1; mip < 5; mip++)
       compared += float2(image.SampleCmp(compare, at, (mip - 0.5) / 8, 0, low), cube.SampleCmp(compare, way, (mip - 0.5) / 8, low));
     first = float4(8 * float3(image.Sample(plain, at, 0, low), image.SampleBias(plain, at, 1, 0, low),
                               image.SampleGrad(plain, at, dx.xy, dy.xy, 0, low)), compared.x);
     second = float4(8 * float3(cube.Sample(plain, way, low), cube.SampleBias(plain, way, 1, low),
                                cube.SampleGrad(plain, way, dx, dy, low)), compared.y);
   }
*/
static const DWORD low_ps_code[] = {
    0x43425844, 0xd2c87e70, 0xe3a691fd, 0x305353cb, 0xd086684c, 0x00000001, 0x0000097c, 0x00000006,
    0x00000038, 0x000001d4, 0x00000224, 0x00000270, 0x000008d0, 0x000008e0, 0x46454452, 0x00000194,
    0x00000001, 0x000000fc, 0x00000005, 0x0000003c, 0xffff0500, 0x00008100, 0x0000016c, 0x31314452,
    0x0000003c, 0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x000000dc,
    0x00000003, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x000000e2,
    0x00000003, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x00000003, 0x000000ea,
    0x00000002, 0x00000005, 0x00000004, 0xffffffff, 0x00000000, 0x00000001, 0x00000001, 0x000000f0,
    0x00000002, 0x00000005, 0x00000009, 0xffffffff, 0x00000001, 0x00000001, 0x00000001, 0x000000f5,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x69616c70,
    0x6f63006e, 0x7261706d, 0x6d690065, 0x00656761, 0x65627563, 0x61724400, 0xabab0077, 0x000000f5,
    0x00000001, 0x00000114, 0x00000010, 0x00000000, 0x00000000, 0x0000013c, 0x00000000, 0x00000004,
    0x00000002, 0x00000148, 0x00000000, 0xffffffff, 0x00000000, 0xffffffff, 0x00000000, 0x00776f6c,
    0x616f6c66, 0xabab0074, 0x00030000, 0x00010001, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000140, 0x7263694d, 0x666f736f, 0x52282074, 0x4c482029, 0x53204c53,
    0x65646168, 0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30, 0x4e475349, 0x00000048, 0x00000002,
    0x00000008, 0x00000038, 0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x0000030f, 0x0000003b,
    0x00000000, 0x00000001, 0x00000003, 0x00000001, 0x0000000f, 0x53005655, 0x6f505f56, 0x69746973,
    0xab006e6f, 0x4e47534f, 0x00000044, 0x00000002, 0x00000008, 0x00000038, 0x00000000, 0x00000000,
    0x00000003, 0x00000000, 0x0000000f, 0x00000038, 0x00000001, 0x00000000, 0x00000003, 0x00000001,
    0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x58454853, 0x00000658, 0x00000050, 0x00000196,
    0x0100086a, 0x04000059, 0x00208e46, 0x00000000, 0x00000001, 0x0300005a, 0x00106000, 0x00000000,
    0x0300085a, 0x00106000, 0x00000001, 0x04001858, 0x00107000, 0x00000000, 0x00005555, 0x04003058,
    0x00107000, 0x00000001, 0x00005555, 0x03001062, 0x00101032, 0x00000000, 0x03000065, 0x001020f2,
    0x00000000, 0x03000065, 0x001020f2, 0x00000001, 0x02000068, 0x00000005, 0x0a000038, 0x00100032,
    0x00000000, 0x00101046, 0x00000000, 0x00004002, 0x3bcccccd, 0x3b888889, 0x00000000, 0x00000000,
    0x920000e9, 0x800000c2, 0x00155543, 0x00100012, 0x00000001, 0x0000d000, 0x00100046, 0x00000000,
    0x00107006, 0x00000000, 0x00106000, 0x00000001, 0x00004001, 0x3d800000, 0x0020800a, 0x00000000,
    0x00000000, 0x00000000, 0x920000e9, 0x800000c2, 0x00155543, 0x00100012, 0x00000002, 0x0000d000,
    0x00100046, 0x00000000, 0x00107006, 0x00000000, 0x00106000, 0x00000001, 0x00004001, 0x3e400000,
    0x0020800a, 0x00000000, 0x00000000, 0x00000000, 0x0a000038, 0x00100032, 0x00000003, 0x00101046,
    0x00000000, 0x00004002, 0x3ba3d70a, 0x3b888889, 0x00000000, 0x00000000, 0x05000036, 0x00100042,
    0x00000003, 0x00004001, 0x3f800000, 0x910000e9, 0x80000182, 0x00155543, 0x00100012, 0x00000004,
    0x0000d000, 0x00100246, 0x00000003, 0x00107006, 0x00000001, 0x00106000, 0x00000001, 0x00004001,
    0x3d800000, 0x0020800a, 0x00000000, 0x00000000, 0x05000036, 0x00100022, 0x00000001, 0x0010000a,
    0x00000004, 0x910000e9, 0x80000182, 0x00155543, 0x00100012, 0x00000004, 0x0000d000, 0x00100246,
    0x00000003, 0x00107006, 0x00000001, 0x00106000, 0x00000001, 0x00004001, 0x3e400000, 0x0020800a,
    0x00000000, 0x00000000, 0x05000036, 0x00100022, 0x00000002, 0x0010000a, 0x00000004, 0x07000000,
    0x001000c2, 0x00000000, 0x00100406, 0x00000001, 0x00100406, 0x00000002, 0x920000e9, 0x800000c2,
    0x00155543, 0x00100012, 0x00000001, 0x0000d000, 0x00100046, 0x00000000, 0x00107006, 0x00000000,
    0x00106000, 0x00000001, 0x00004001, 0x3ea00000, 0x0020800a, 0x00000000, 0x00000000, 0x00000000,
    0x910000e9, 0x80000182, 0x00155543, 0x00100012, 0x00000002, 0x0000d000, 0x00100246, 0x00000003,
    0x00107006, 0x00000001, 0x00106000, 0x00000001, 0x00004001, 0x3ea00000, 0x0020800a, 0x00000000,
    0x00000000, 0x05000036, 0x00100022, 0x00000001, 0x0010000a, 0x00000002, 0x07000000, 0x001000c2,
    0x00000000, 0x00100ea6, 0x00000000, 0x00100406, 0x00000001, 0x920000e9, 0x800000c2, 0x00155543,
    0x00100012, 0x00000001, 0x0000d000, 0x00100046, 0x00000000, 0x00107006, 0x00000000, 0x00106000,
    0x00000001, 0x00004001, 0x3ee00000, 0x0020800a, 0x00000000, 0x00000000, 0x00000000, 0x910000e9,
    0x80000182, 0x00155543, 0x00100012, 0x00000002, 0x0000d000, 0x00100246, 0x00000003, 0x00107006,
    0x00000001, 0x00106000, 0x00000001, 0x00004001, 0x3ee00000, 0x0020800a, 0x00000000, 0x00000000,
    0x05000036, 0x00100022, 0x00000001, 0x0010000a, 0x00000002, 0x07000000, 0x001000c2, 0x00000000,
    0x00100ea6, 0x00000000, 0x00100406, 0x00000001, 0x05000036, 0x00102082, 0x00000000, 0x0010002a,
    0x00000000, 0x05000036, 0x00102082, 0x00000001, 0x0010003a, 0x00000000, 0x900000e6, 0x800000c2,
    0x00155543, 0x00100012, 0x00000001, 0x0000d000, 0x00100046, 0x00000000, 0x00107e46, 0x00000000,
    0x00106000, 0x00000000, 0x0020800a, 0x00000000, 0x00000000, 0x00000000, 0x920000e7, 0x800000c2,
    0x00155543, 0x00100012, 0x00000002, 0x0000d000, 0x00100046, 0x00000000, 0x00107e46, 0x00000000,
    0x00106000, 0x00000000, 0x00004001, 0x3f800000, 0x0020800a, 0x00000000, 0x00000000, 0x00000000,
    0x9a0000e8, 0x800000c2, 0x00155543, 0x00100012, 0x00000000, 0x0000d000, 0x00100046, 0x00000000,
    0x00107e46, 0x00000000, 0x00106000, 0x00000000, 0x00004002, 0x3d800000, 0x00000000, 0x00000000,
    0x00000000, 0x00004002, 0x00000000, 0x3d800000, 0x00000000, 0x00000000, 0x0020800a, 0x00000000,
    0x00000000, 0x00002000, 0x05000036, 0x00100042, 0x00000001, 0x0010000a, 0x00000000, 0x05000036,
    0x00100022, 0x00000001, 0x0010000a, 0x00000002, 0x0a000038, 0x00102072, 0x00000000, 0x00100246,
    0x00000001, 0x00004002, 0x41000000, 0x41000000, 0x41000000, 0x00000000, 0x8f0000e6, 0x80000182,
    0x00155543, 0x00100012, 0x00000000, 0x0000d000, 0x00100246, 0x00000003, 0x00107e46, 0x00000001,
    0x00106000, 0x00000000, 0x0020800a, 0x00000000, 0x00000000, 0x910000e7, 0x80000182, 0x00155543,
    0x00100012, 0x00000001, 0x0000d000, 0x00100246, 0x00000003, 0x00107e46, 0x00000001, 0x00106000,
    0x00000000, 0x00004001, 0x3f800000, 0x0020800a, 0x00000000, 0x00000000, 0x990000e8, 0x80000182,
    0x00155543, 0x00100012, 0x00000002, 0x0000d000, 0x00100246, 0x00000003, 0x00107e46, 0x00000001,
    0x00106000, 0x00000000, 0x00004002, 0x3d800000, 0x00000000, 0x00000000, 0x00000000, 0x00004002,
    0x00000000, 0x3d800000, 0x00000000, 0x00000000, 0x0020800a, 0x00000000, 0x00000000, 0x05000036,
    0x00100042, 0x00000000, 0x0010000a, 0x00000002, 0x05000036, 0x00100022, 0x00000000, 0x0010000a,
    0x00000001, 0x0a000038, 0x00102072, 0x00000001, 0x00100246, 0x00000000, 0x00004002, 0x41000000,
    0x41000000, 0x41000000, 0x00000000, 0x0100003e, 0x30494653, 0x00000008, 0x00000100, 0x00000000,
    0x54415453, 0x00000094, 0x00000021, 0x00000005, 0x00000000, 0x00000003, 0x00000007, 0x00000000,
    0x00000000, 0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000002, 0x00000000, 0x00000008, 0x00000002, 0x00000002, 0x0000000b, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
};

/* A texture whose mips hold their numbers, in eighths, which a comparison takes as well */
static HRESULT create_numbered_mips(ID3D11Device *device, UINT layers, UINT misc, ID3D11ShaderResourceView **srv)
{
    const D3D11_TEXTURE2D_DESC desc = {ROUND_SIZE, ROUND_SIZE, ROUND_MIPS, layers, DXGI_FORMAT_R32_FLOAT, {1, 0},
                                       D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0,
                                       misc | D3D11_RESOURCE_MISC_RESOURCE_CLAMP};
    static float texels[ROUND_MIPS][ROUND_SIZE * ROUND_SIZE];
    D3D11_SUBRESOURCE_DATA data[6 * ROUND_MIPS];
    ID3D11Texture2D *image;
    UINT i, k;
    HRESULT hr;

    for (i = 0; i < ROUND_MIPS; i++)
        for (k = 0; k < ROUND_SIZE * ROUND_SIZE; k++)
            texels[i][k] = i / 8.0f;
    for (i = 0; i < layers * ROUND_MIPS; i++)
        data[i] = (D3D11_SUBRESOURCE_DATA){texels[i % ROUND_MIPS], ROUND_SIZE * sizeof(float), 0};
    if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, data, &image)))
        return hr;
    hr = ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)image, NULL, srv);
    ID3D11Texture2D_Release(image);
    return hr;
}

/* Dispatches limit_cs_code with the shader resources and samplers bound and adds its wrong values to bad */
static HRESULT dispatch_limit(ID3D11Device *device, ID3D11DeviceContext *context, const char *name, float want, UINT *bad)
{
    ID3D11Buffer *buffer = NULL, *staging = NULL;
    ID3D11UnorderedAccessView *uav = NULL;
    ID3D11ComputeShader *cs = NULL;
    D3D11_MAPPED_SUBRESOURCE map;
    const float *got;
    HRESULT hr;
    UINT i;

    if (SUCCEEDED(hr = create_uav(device, 32, 16, DXGI_FORMAT_UNKNOWN, 2, 0, &buffer, &uav))
        && SUCCEEDED(hr = ID3D11Device_CreateComputeShader(device, limit_cs_code, sizeof(limit_cs_code), NULL, &cs)))
    {
        ID3D11DeviceContext_CSSetShader(context, cs, NULL, 0);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &uav, NULL);
        ID3D11DeviceContext_Dispatch(context, 1, 1, 1);
        hr = map_buffer(device, context, buffer, 32, &staging, &map);
    }
    if (SUCCEEDED(hr))
    {
        got = map.pData;
        for (i = 0; i < 8; i++)
            if (!is_near(got[i], want) && !(*bad)++)
                printf(PREFIX "%s, compute shader, value %u: %g, want %g\n", name, i, got[i], want);
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
    }
    if (staging)
        ID3D11Buffer_Release(staging);
    if (cs)
        ID3D11ComputeShader_Release(cs);
    if (uav)
        ID3D11UnorderedAccessView_Release(uav);
    if (buffer)
        ID3D11Buffer_Release(buffer);
    return hr;
}

/* The same with other kinds of textures
   struct V { float4 uv : UV; float4 pos : SV_Position; };
   RWStructuredBuffer<float4> shown : register(u1);
   Texture1D<float> row : register(t0);
   Texture3D<float> volume : register(t1);
   Texture2DArray<float> layers : register(t2);
   TextureCube<float> cube : register(t3);
   SamplerState plain : register(s0);
   SamplerComparisonState compare : register(s1);
   float4 main(V v) : SV_Target {
     const uint2 at = uint2(v.pos.xy);
     const uint to = 2 * (at.y * 32 + at.x);
     [branch] if (at.x >> 1 >> ((at.x & 1) + 2 * at.y) & 1)
       return 0;
     float2 compared = 0;
     [unroll] for (int mip = 1; mip < 5; mip++)
       compared += float2(layers.SampleCmp(compare, v.uv.xyz, (mip - 0.5) / 8), cube.SampleCmp(compare, v.uv.xyz, (mip - 0.5) / 8));
     shown[to] = float4(8 * row.Sample(plain, v.uv.y), 8 * volume.Sample(plain, v.uv.xyz), 8 * layers.Sample(plain, v.uv.xyz),
                        compared.x);
     shown[to + 1] = float4(8 * row.SampleBias(plain, v.uv.y, 1), 8 * layers.SampleBias(plain, v.uv.xyz, 1), compared.y, 1);
     return 1;
   }
*/
static const DWORD leave_kinds_ps_code[] = {
    0x43425844, 0x9058a7c0, 0x7e0f76c9, 0xf9cba94f, 0x7b569426, 0x00000001, 0x00000934, 0x00000005,
    0x00000034, 0x00000220, 0x00000270, 0x000002a4, 0x00000898, 0x46454452, 0x000001e4, 0x00000001,
    0x00000148, 0x00000007, 0x0000003c, 0xffff0500, 0x00008100, 0x000001bc, 0x31314452, 0x0000003c,
    0x00000018, 0x00000020, 0x00000028, 0x00000024, 0x0000000c, 0x00000000, 0x0000011c, 0x00000003,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x00000122, 0x00000003,
    0x00000000, 0x00000000, 0x00000000, 0x00000001, 0x00000001, 0x00000003, 0x0000012a, 0x00000002,
    0x00000005, 0x00000002, 0xffffffff, 0x00000000, 0x00000001, 0x00000001, 0x0000012e, 0x00000002,
    0x00000005, 0x00000008, 0xffffffff, 0x00000001, 0x00000001, 0x00000001, 0x00000135, 0x00000002,
    0x00000005, 0x00000005, 0xffffffff, 0x00000002, 0x00000001, 0x00000001, 0x0000013c, 0x00000002,
    0x00000005, 0x00000009, 0xffffffff, 0x00000003, 0x00000001, 0x00000001, 0x00000141, 0x00000006,
    0x00000006, 0x00000001, 0x00000010, 0x00000001, 0x00000001, 0x00000001, 0x69616c70, 0x6f63006e,
    0x7261706d, 0x6f720065, 0x6f760077, 0x656d756c, 0x79616c00, 0x00737265, 0x65627563, 0x6f687300,
    0xab006e77, 0x00000141, 0x00000001, 0x00000160, 0x00000010, 0x00000000, 0x00000003, 0x00000188,
    0x00000000, 0x00000010, 0x00000002, 0x00000198, 0x00000000, 0xffffffff, 0x00000000, 0xffffffff,
    0x00000000, 0x656c4524, 0x746e656d, 0x6f6c6600, 0x00347461, 0x00030001, 0x00040001, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000191, 0x7263694d, 0x666f736f,
    0x52282074, 0x4c482029, 0x53204c53, 0x65646168, 0x6f432072, 0x6c69706d, 0x31207265, 0x00312e30,
    0x4e475349, 0x00000048, 0x00000002, 0x00000008, 0x00000038, 0x00000000, 0x00000000, 0x00000003,
    0x00000000, 0x0000070f, 0x0000003b, 0x00000000, 0x00000001, 0x00000003, 0x00000001, 0x0000030f,
    0x53005655, 0x6f505f56, 0x69746973, 0xab006e6f, 0x4e47534f, 0x0000002c, 0x00000001, 0x00000008,
    0x00000020, 0x00000000, 0x00000000, 0x00000003, 0x00000000, 0x0000000f, 0x545f5653, 0x65677261,
    0xabab0074, 0x58454853, 0x000005ec, 0x00000050, 0x0000017b, 0x0100086a, 0x0300005a, 0x00106000,
    0x00000000, 0x0300085a, 0x00106000, 0x00000001, 0x04001058, 0x00107000, 0x00000000, 0x00005555,
    0x04002858, 0x00107000, 0x00000001, 0x00005555, 0x04004058, 0x00107000, 0x00000002, 0x00005555,
    0x04003058, 0x00107000, 0x00000003, 0x00005555, 0x0400009e, 0x0011e000, 0x00000001, 0x00000010,
    0x03001062, 0x00101072, 0x00000000, 0x04002064, 0x00101032, 0x00000001, 0x00000001, 0x03000065,
    0x001020f2, 0x00000000, 0x02000068, 0x00000003, 0x0500001c, 0x00100032, 0x00000000, 0x00101046,
    0x00000001, 0x07000055, 0x00100042, 0x00000000, 0x0010000a, 0x00000000, 0x00004001, 0x00000001,
    0x0b00008c, 0x00100082, 0x00000000, 0x00004001, 0x0000001f, 0x00004001, 0x00000001, 0x0010001a,
    0x00000000, 0x0010000a, 0x00000000, 0x07000055, 0x00100042, 0x00000000, 0x0010002a, 0x00000000,
    0x0010003a, 0x00000000, 0x07000001, 0x00100042, 0x00000000, 0x0010002a, 0x00000000, 0x00004001,
    0x00000001, 0x0304001f, 0x0010002a, 0x00000000, 0x08000036, 0x001020f2, 0x00000000, 0x00004002,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x0100003e, 0x01000015, 0x07000029, 0x00100022,
    0x00000000, 0x0010001a, 0x00000000, 0x00004001, 0x00000005, 0x0700001e, 0x00100012, 0x00000000,
    0x0010000a, 0x00000000, 0x0010001a, 0x00000000, 0x07000029, 0x00100022, 0x00000000, 0x0010000a,
    0x00000000, 0x00004001, 0x00000001, 0x8d000046, 0x80000202, 0x00155543, 0x00100012, 0x00000001,
    0x00101246, 0x00000000, 0x00107006, 0x00000002, 0x00106000, 0x00000001, 0x00004001, 0x3d800000,
    0x8d000046, 0x80000182, 0x00155543, 0x00100022, 0x00000001, 0x00101246, 0x00000000, 0x00107006,
    0x00000003, 0x00106000, 0x00000001, 0x00004001, 0x3d800000, 0x8d000046, 0x80000202, 0x00155543,
    0x00100012, 0x00000002, 0x00101246, 0x00000000, 0x00107006, 0x00000002, 0x00106000, 0x00000001,
    0x00004001, 0x3e400000, 0x8d000046, 0x80000182, 0x00155543, 0x00100022, 0x00000002, 0x00101246,
    0x00000000, 0x00107006, 0x00000003, 0x00106000, 0x00000001, 0x00004001, 0x3e400000, 0x07000000,
    0x001000c2, 0x00000000, 0x00100406, 0x00000001, 0x00100406, 0x00000002, 0x8d000046, 0x80000202,
    0x00155543, 0x00100012, 0x00000001, 0x00101246, 0x00000000, 0x00107006, 0x00000002, 0x00106000,
    0x00000001, 0x00004001, 0x3ea00000, 0x8d000046, 0x80000182, 0x00155543, 0x00100022, 0x00000001,
    0x00101246, 0x00000000, 0x00107006, 0x00000003, 0x00106000, 0x00000001, 0x00004001, 0x3ea00000,
    0x07000000, 0x001000c2, 0x00000000, 0x00100ea6, 0x00000000, 0x00100406, 0x00000001, 0x8d000046,
    0x80000202, 0x00155543, 0x00100012, 0x00000001, 0x00101246, 0x00000000, 0x00107006, 0x00000002,
    0x00106000, 0x00000001, 0x00004001, 0x3ee00000, 0x8d000046, 0x80000182, 0x00155543, 0x00100022,
    0x00000001, 0x00101246, 0x00000000, 0x00107006, 0x00000003, 0x00106000, 0x00000001, 0x00004001,
    0x3ee00000, 0x07000000, 0x00100052, 0x00000001, 0x00100ba6, 0x00000000, 0x00100106, 0x00000001,
    0x8b000045, 0x80000082, 0x00155543, 0x00100042, 0x00000000, 0x00101556, 0x00000000, 0x00107c96,
    0x00000000, 0x00106000, 0x00000000, 0x07000038, 0x00100012, 0x00000002, 0x0010002a, 0x00000000,
    0x00004001, 0x41000000, 0x8b000045, 0x80000142, 0x00155543, 0x00100042, 0x00000000, 0x00101246,
    0x00000000, 0x00107c96, 0x00000001, 0x00106000, 0x00000000, 0x07000038, 0x00100022, 0x00000002,
    0x0010002a, 0x00000000, 0x00004001, 0x41000000, 0x8b000045, 0x80000202, 0x00155543, 0x00100042,
    0x00000000, 0x00101246, 0x00000000, 0x00107c96, 0x00000002, 0x00106000, 0x00000000, 0x07000038,
    0x00100042, 0x00000002, 0x0010002a, 0x00000000, 0x00004001, 0x41000000, 0x05000036, 0x00100082,
    0x00000002, 0x0010000a, 0x00000001, 0x090000a8, 0x0011e0f2, 0x00000001, 0x0010001a, 0x00000000,
    0x00004001, 0x00000000, 0x00100e46, 0x00000002, 0x0b00008c, 0x00100012, 0x00000000, 0x00004001,
    0x0000001f, 0x00004001, 0x00000001, 0x0010000a, 0x00000000, 0x00004001, 0x00000001, 0x8d00004a,
    0x80000082, 0x00155543, 0x00100042, 0x00000000, 0x0010101a, 0x00000000, 0x00107c96, 0x00000000,
    0x00106000, 0x00000000, 0x00004001, 0x3f800000, 0x07000038, 0x00100012, 0x00000001, 0x0010002a,
    0x00000000, 0x00004001, 0x41000000, 0x8d00004a, 0x80000202, 0x00155543, 0x00100042, 0x00000000,
    0x00101246, 0x00000000, 0x00107c96, 0x00000002, 0x00106000, 0x00000000, 0x00004001, 0x3f800000,
    0x07000038, 0x00100022, 0x00000001, 0x0010002a, 0x00000000, 0x00004001, 0x41000000, 0x05000036,
    0x00100082, 0x00000001, 0x00004001, 0x3f800000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x0010000a,
    0x00000000, 0x00004001, 0x00000000, 0x00100e46, 0x00000001, 0x08000036, 0x001020f2, 0x00000000,
    0x00004002, 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000, 0x0100003e, 0x54415453, 0x00000094,
    0x00000028, 0x00000003, 0x00000000, 0x00000003, 0x00000008, 0x00000003, 0x00000003, 0x00000002,
    0x00000001, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000003, 0x00000000,
    0x00000008, 0x00000002, 0x00000000, 0x00000004, 0x00000000, 0x00000001, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000002,
};

/* As create_numbered_mips, with one dimension or three */
static HRESULT create_numbered_kind(ID3D11Device *device, BOOL volume, ID3D11ShaderResourceView **srv)
{
    const D3D11_TEXTURE1D_DESC line = {ROUND_SIZE, ROUND_MIPS, 1, DXGI_FORMAT_R32_FLOAT, D3D11_USAGE_DEFAULT,
                                       D3D11_BIND_SHADER_RESOURCE, 0, 0};
    const D3D11_TEXTURE3D_DESC solid = {ROUND_SIZE, ROUND_SIZE, ROUND_SIZE, ROUND_MIPS, DXGI_FORMAT_R32_FLOAT,
                                        D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    static float texels[ROUND_MIPS][ROUND_SIZE * ROUND_SIZE * ROUND_SIZE];
    D3D11_SUBRESOURCE_DATA data[ROUND_MIPS];
    ID3D11Resource *image;
    UINT i, k;
    HRESULT hr;

    for (i = 0; i < ROUND_MIPS; i++)
    {
        for (k = 0; k < ARRAYSIZE(texels[i]); k++)
            texels[i][k] = i / 8.0f;
        data[i] = (D3D11_SUBRESOURCE_DATA){texels[i], ROUND_SIZE * sizeof(float), ROUND_SIZE * ROUND_SIZE * sizeof(float)};
    }
    hr = volume ? ID3D11Device_CreateTexture3D(device, &solid, data, (ID3D11Texture3D **)&image)
                : ID3D11Device_CreateTexture1D(device, &line, data, (ID3D11Texture1D **)&image);
    if (FAILED(hr))
        return hr;
    hr = ID3D11Device_CreateShaderResourceView(device, image, NULL, srv);
    ID3D11Resource_Release(image);
    return hr;
}

static int check_quad_samples(ID3D11Device *device, ID3D11DeviceContext *context)
{
    /* Sample, SampleBias, SampleCmp and CalculateLevelOfDetail, CalculateLevelOfDetailUnclamped, Sample of the cube,
       SampleLevel and a 1. Then Sample from one dimension, three and an array, SampleCmp from the array, SampleBias from
       one dimension and the array, SampleCmp from the cube and a 1 */
    static const struct
    {
        const DWORD *code;
        SIZE_T size;
        UINT first;
        float want[8];
    } draws[] = {{leave_mips_ps_code, sizeof(leave_mips_ps_code), 0, {3, 4, 3, 3, 3, 2, 2, 1}},
                 {leave_kinds_ps_code, sizeof(leave_kinds_ps_code), 2, {3, 3, 3, 3, 4, 4, 2, 1}}};
    D3D11_SAMPLER_DESC desc = {.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR, .AddressU = D3D11_TEXTURE_ADDRESS_WRAP,
                               .AddressV = D3D11_TEXTURE_ADDRESS_WRAP, .AddressW = D3D11_TEXTURE_ADDRESS_WRAP,
                               .MaxAnisotropy = 1, .ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL,
                               .MaxLOD = D3D11_FLOAT32_MAX};
    ID3D11ShaderResourceView *srvs[6] = {NULL};
    ID3D11SamplerState *samplers[2];
    UINT draw, i, k, bad = 0;
    HRESULT hr;

    if (SUCCEEDED(hr = create_numbered_mips(device, 1, 0, &srvs[0])))
        hr = create_numbered_mips(device, 6, D3D11_RESOURCE_MISC_TEXTURECUBE, &srvs[1]);
    for (k = 0; SUCCEEDED(hr) && k < 2; k++)
        hr = create_numbered_kind(device, k, &srvs[2 + k]);
    if (SUCCEEDED(hr))
        hr = create_numbered_mips(device, 6, 0, &srvs[4]);
    if (SUCCEEDED(hr))
        ID3D11ShaderResourceView_AddRef(srvs[5] = srvs[1]);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateSamplerState(device, &desc, &samplers[0]);
    desc.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR;
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateSamplerState(device, &desc, &samplers[1]);
    for (draw = 0; SUCCEEDED(hr) && draw < ARRAYSIZE(draws); draw++)
    {
        ID3D11Buffer *buffer, *staging;
        ID3D11UnorderedAccessView *uav;
        D3D11_MAPPED_SUBRESOURCE map, maps[2];
        ID3D11Texture2D *copies[2];

        if (FAILED(hr = create_uav(device, QUAD_PIXELS * 32, 16, DXGI_FORMAT_UNKNOWN, 2 * QUAD_PIXELS, 0, &buffer, &uav)))
            break;
        ID3D11DeviceContext_PSSetShaderResources(context, 0, 4, srvs + draws[draw].first);
        ID3D11DeviceContext_PSSetSamplers(context, 0, 2, samplers);
        if (FAILED(hr = draw_triangle(device, context, leave_mips_vs_code, sizeof(leave_mips_vs_code), draws[draw].code,
                                      draws[draw].size, QUAD_PIXELS / 2, 2, uav, copies, maps))
            || FAILED(hr = map_buffer(device, context, buffer, QUAD_PIXELS * 32, &staging, &map)))
            break;
        for (i = 0; i < QUAD_PIXELS; i++)
        {
            const float *got = (const float *)map.pData + 8 * i;
            const UINT x = i % (QUAD_PIXELS / 2), y = i / (QUAD_PIXELS / 2), left = x / 2 >> ((x & 1) + 2 * y) & 1;

            for (k = 0; k < 8 && is_near(got[k], left ? 0 : draws[draw].want[k]); k++)
                ;
            if (k == 8)
                continue;
            bad++;
            printf(PREFIX "quad-samples: draw %u, pixel %u of quad %#x, which %s: %g %g %g %g, %g %g %g\n", draw,
                   (x & 1) + 2 * y, x / 2, left ? "returned" : "went on", got[0], got[1], got[2], got[3], got[4], got[5],
                   got[6]);
        }
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
        for (k = 0; k < 2; k++)
        {
            ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)copies[k], 0);
            ID3D11Texture2D_Release(copies[k]);
        }
        ID3D11Buffer_Release(staging);
        ID3D11UnorderedAccessView_Release(uav);
        ID3D11Buffer_Release(buffer);
    }
    if (FAILED(hr))
    {
        printf(PREFIX "quad-samples: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    printf(PREFIX "quad-samples: %u of %u pixels wrong\n", bad, QUAD_PIXELS * (UINT)ARRAYSIZE(draws));
    printf(PREFIX "quad-samples check %s\n", bad ? "FAILED" : "ok");
    for (k = 0; k < 2; k++)
        ID3D11SamplerState_Release(samplers[k]);
    for (k = 0; k < ARRAYSIZE(srvs); k++)
        ID3D11ShaderResourceView_Release(srvs[k]);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

static int check_clamp_above_max(ID3D11Device *device, ID3D11DeviceContext *context)
{
    /* The last four have a clamp that MaxLOD does not limit, and the samplers above without one again. The two in front
       of them have one after the last mip: the shader's reads the last mip (WARP, windows/results/lodclamp.txt). The
       texture's leaves no mip, which resource-clamp has: Metal's validation reports such a read */
    static const struct
    {
        float min_lod, max_lod, clamp, linear, point;
    } rows[] = {
        {0, 0, 1, 1, 1},          {0, 0, 2, 2, 2},          {0, 0, 3.25f, 3.25f, 3}, {0, 1.25f, 2, 2, 2},
        {0, 1.25f, 3.25f, 3.25f, 3}, {1, 2, 3.25f, 3.25f, 3}, {0, 1.25f, 2.5f, 2.5f, 3},
        {0, 8, 5.25f, 4, 4}, {0, 1.25f, 5.25f, 4, 4},
        {0, 8, 2.5f, 2.5f, 3}, {0, 1.25f, 1.25f, 1.25f, 1}, {3, 3, 2, 3, 3}, {1, 1, 0, 1, 1},
    };
    static const D3D11_FILTER filters[][2] = {
        {D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR},
        {D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT, D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT},
        {D3D11_FILTER_MIN_LINEAR_MAG_MIP_POINT, D3D11_FILTER_COMPARISON_MIN_LINEAR_MAG_MIP_POINT},
    };
    D3D11_SAMPLER_DESC desc = {.AddressU = D3D11_TEXTURE_ADDRESS_WRAP, .AddressV = D3D11_TEXTURE_ADDRESS_WRAP,
                               .AddressW = D3D11_TEXTURE_ADDRESS_WRAP, .MaxAnisotropy = 1,
                               .ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL};
    static const struct
    {
        const char *name;
        const DWORD *code;
        SIZE_T size;
    } shaders[] = {
        {"2D", limit_ps_code, sizeof(limit_ps_code)},
        {"cube", limit_cube_ps_code, sizeof(limit_cube_ps_code)},
    };
    ID3D11ShaderResourceView *srvs[2] = {NULL}, *unclamped[2] = {NULL};
    ID3D11Buffer *constants = NULL;
    ID3D11SamplerState *samplers[2];
    D3D11_MAPPED_SUBRESOURCE maps[2];
    ID3D11Resource *images[2] = {NULL};
    ID3D11Texture2D *copies[2];
    char name[80];
    UINT i, f, k, bad = 0, bad_values = 0, draws = 0, dispatches = 0;
    float want[2][4], low[4] = {0};
    HRESULT hr;

    if (SUCCEEDED(hr = create_numbered_mips(device, 1, 0, &srvs[0])))
        hr = create_numbered_mips(device, 6, D3D11_RESOURCE_MISC_TEXTURECUBE, &srvs[1]);
    if (SUCCEEDED(hr) && SUCCEEDED(hr = create_numbered_mips(device, 1, 0, &unclamped[0])))
        hr = create_numbered_mips(device, 6, D3D11_RESOURCE_MISC_TEXTURECUBE, &unclamped[1]);
    if (SUCCEEDED(hr))
        hr = create_buffer(device, 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, &constants);
    for (k = 0; SUCCEEDED(hr) && k < 2; k++)
        ID3D11ShaderResourceView_GetResource(srvs[k], &images[k]);
    for (i = 0; SUCCEEDED(hr) && i < ARRAYSIZE(rows) * ARRAYSIZE(filters); i++)
    {
        const UINT row = i / ARRAYSIZE(filters);
        const BOOL has_mip = rows[row].clamp <= ROUND_MIPS - 1;

        f = i % ARRAYSIZE(filters);
        desc.MinLOD = rows[row].min_lod;
        desc.MaxLOD = rows[row].max_lod;
        for (k = 0; SUCCEEDED(hr) && k < 2; k++)
        {
            desc.Filter = filters[f][k];
            hr = ID3D11Device_CreateSamplerState(device, &desc, &samplers[k]);
        }
        if (FAILED(hr))
            break;
        for (k = 0; k < 8; k++)
            want[k / 4][k % 4] = f ? rows[row].point : rows[row].linear;
        /* The clamp of the shader, the first time before any texture of the device had one */
        low[0] = rows[row].clamp;
        ID3D11DeviceContext_UpdateSubresource(context, (ID3D11Resource *)constants, 0, NULL, low, 0, 0);
        ID3D11DeviceContext_PSSetConstantBuffers(context, 0, 1, &constants);
        ID3D11DeviceContext_PSSetShaderResources(context, 0, 2, unclamped);
        ID3D11DeviceContext_PSSetSamplers(context, 0, 2, samplers);
        snprintf(name, sizeof(name), "clamp-above-max, %g to %g, clamp %g of the shader, filter %u", rows[row].min_lod,
                 rows[row].max_lod, rows[row].clamp, f);
        if (SUCCEEDED(hr = draw_corners(device, context, low_ps_code, sizeof(low_ps_code), BIAS_WIDTH, 2, NULL, copies,
                                        maps)))
            bad += check_targets(context, name, BIAS_WIDTH, 2, want, copies, maps);
        for (k = 0; k < 2; k++)
            ID3D11DeviceContext_SetResourceMinLOD(context, images[k], rows[row].clamp);
        for (k = 0; SUCCEEDED(hr) && has_mip && k < ARRAYSIZE(shaders); k++)
        {
            snprintf(name, sizeof(name), "clamp-above-max, %g to %g, clamp %g, filter %u, %s", rows[row].min_lod,
                     rows[row].max_lod, rows[row].clamp, f, shaders[k].name);
            ID3D11DeviceContext_PSSetShaderResources(context, 0, 2, srvs);
            ID3D11DeviceContext_PSSetSamplers(context, 0, 2, samplers);
            if (SUCCEEDED(hr = draw_corners(device, context, shaders[k].code, shaders[k].size, BIAS_WIDTH, 2, NULL, copies,
                                            maps)))
                bad += check_targets(context, name, BIAS_WIDTH, 2, want, copies, maps);
        }
        snprintf(name, sizeof(name), "clamp-above-max, %g to %g, clamp %g, filter %u", rows[row].min_lod,
                 rows[row].max_lod, rows[row].clamp, f);
        ID3D11DeviceContext_CSSetShaderResources(context, 0, 2, srvs);
        ID3D11DeviceContext_CSSetSamplers(context, 0, 2, samplers);
        if (SUCCEEDED(hr) && has_mip)
            hr = dispatch_limit(device, context, name, want[0][0], &bad_values);
        draws += has_mip ? 1 + ARRAYSIZE(shaders) : 1;
        dispatches += has_mip;
        ID3D11DeviceContext_ClearState(context);
        for (k = 0; k < 2; k++)
            ID3D11SamplerState_Release(samplers[k]);
    }
    if (FAILED(hr))
    {
        printf(PREFIX "clamp-above-max: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    printf(PREFIX "clamp-above-max: %u of %u pixels wrong, %u of %u values of the compute shader\n", bad,
           draws * 2 * BIAS_WIDTH * 2, bad_values, dispatches * 8);
    printf(PREFIX "clamp-above-max check %s\n", bad || bad_values ? "FAILED" : "ok");
    ID3D11Buffer_Release(constants);
    for (k = 0; k < 2; k++)
    {
        ID3D11Resource_Release(images[k]);
        ID3D11ShaderResourceView_Release(srvs[k]);
        ID3D11ShaderResourceView_Release(unclamped[k]);
    }
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad || bad_values;
}

/* All reads of a texture that is compared as well, and the same of one that is not
   Texture2D image : register(t0);
   Texture2D plain : register(t1);
   SamplerState nearest : register(s0);
   SamplerComparisonState compare : register(s1);
   RWStructuredBuffer<float4> results : register(u1);
   void read(Texture2D from, uint to) {
     results[to] = from.SampleLevel(nearest, 0.3, 0);
     results[to + 1] = from.SampleLevel(nearest, 0.31, 0).yzwx;
     results[to + 2] = from.SampleGrad(nearest, 0.32, 0, 0).wzyx;
     results[to + 3] = from.Load(int3(1, 1, 0));
     results[to + 4] = from.Load(int3(0, 1, 0), int2(1, 0)).yzwx;
     results[to + 5] = from.Load(int3(9, 9, 0));
     results[to + 6] = from.GatherRed(nearest, 0.5).yzwx;
     results[to + 7] = from.GatherGreen(nearest, 0.5);
     results[to + 8] = from.GatherBlue(nearest, 0.5);
     results[to + 9] = from.GatherAlpha(nearest, 0.5);
     results[to + 10] = float4(from.SampleLevel(nearest, 0.33, 0).a, from.Load(int3(2, 1, 0)).g, from.Load(int3(1, 2, 0)).a,
                               from.SampleLevel(nearest, 0.34, 0).b);
   }
   void read_all() {
     read(image, 0);
     read(plain, 13);
     results[26] = float4(image.SampleCmpLevelZero(compare, 0.3, 0.3), image.SampleCmpLevelZero(compare, 0.3, 0.4),
                          image.GatherCmp(compare, 0.5, 0.4).xw);
   }
   [numthreads(1, 1, 1)] void main_cs() {
     read_all();
   }
   float4 main_ps() : SV_Target {
     read_all();
     results[11] = image.Sample(nearest, 0.35).yzwx;
     results[12] = image.SampleBias(nearest, 0.36, 0);
     results[24] = plain.Sample(nearest, 0.35).yzwx;
     results[25] = plain.SampleBias(nearest, 0.36, 0);
     return 1;
   }
*/
static const DWORD compared_ps_code[] = {
    0x43425844, 0x6fcb5e23, 0xcb24cbb7, 0x22bf0d22, 0x52ae62f4, 0x00000001, 0x00000ce8, 0x00000003,
    0x0000002c, 0x0000003c, 0x00000070, 0x4e475349, 0x00000008, 0x00000000, 0x00000008, 0x4e47534f,
    0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000000, 0x00000003, 0x00000000,
    0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x58454853, 0x00000c70, 0x00000050, 0x0000031c,
    0x0100086a, 0x0300005a, 0x00106000, 0x00000000, 0x0300085a, 0x00106000, 0x00000001, 0x04001858,
    0x00107000, 0x00000000, 0x00005555, 0x04001858, 0x00107000, 0x00000001, 0x00005555, 0x0400009e,
    0x0011e000, 0x00000001, 0x00000010, 0x03000065, 0x001020f2, 0x00000000, 0x02000068, 0x00000001,
    0x90000048, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3e99999a, 0x3e99999a,
    0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x00106000, 0x00000000, 0x00004001, 0x00000000,
    0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000000, 0x00004001, 0x00000000, 0x00100e46,
    0x00000000, 0x90000048, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3e9eb852,
    0x3e9eb852, 0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x00106000, 0x00000000, 0x00004001,
    0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000001, 0x00004001, 0x00000000,
    0x00100396, 0x00000000, 0x98000049, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002,
    0x3ea3d70a, 0x3ea3d70a, 0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x00106000, 0x00000000,
    0x00004002, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00004002, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000002, 0x00004001,
    0x00000000, 0x001001b6, 0x00000000, 0x8c00002d, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000,
    0x00004002, 0x00000001, 0x00000001, 0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x090000a8,
    0x0011e0f2, 0x00000001, 0x00004001, 0x00000003, 0x00004001, 0x00000000, 0x00100e46, 0x00000000,
    0x8d00002d, 0x80000201, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x00000000,
    0x00000001, 0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001,
    0x00004001, 0x00000004, 0x00004001, 0x00000000, 0x00100396, 0x00000000, 0x8c00002d, 0x800000c2,
    0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x00000009, 0x00000009, 0x00000000, 0x00000000,
    0x00107e46, 0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000005, 0x00004001,
    0x00000000, 0x00100e46, 0x00000000, 0x8e00006d, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000,
    0x00004002, 0x3f000000, 0x3f000000, 0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x0010600a,
    0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000006, 0x00004001, 0x00000000,
    0x00100396, 0x00000000, 0x8e00006d, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002,
    0x3f000000, 0x3f000000, 0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x0010601a, 0x00000000,
    0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000007, 0x00004001, 0x00000000, 0x00100e46,
    0x00000000, 0x8e00006d, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3f000000,
    0x3f000000, 0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x0010602a, 0x00000000, 0x090000a8,
    0x0011e0f2, 0x00000001, 0x00004001, 0x00000008, 0x00004001, 0x00000000, 0x00100e46, 0x00000000,
    0x8e00006d, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3f000000, 0x3f000000,
    0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x0010603a, 0x00000000, 0x090000a8, 0x0011e0f2,
    0x00000001, 0x00004001, 0x00000009, 0x00004001, 0x00000000, 0x00100e46, 0x00000000, 0x90000048,
    0x800000c2, 0x00155543, 0x00100012, 0x00000000, 0x00004002, 0x3ea8f5c3, 0x3ea8f5c3, 0x00000000,
    0x00000000, 0x00107936, 0x00000000, 0x00106000, 0x00000000, 0x00004001, 0x00000000, 0x8c00002d,
    0x800000c2, 0x00155543, 0x00100022, 0x00000000, 0x00004002, 0x00000002, 0x00000001, 0x00000000,
    0x00000000, 0x00107e46, 0x00000000, 0x8c00002d, 0x800000c2, 0x00155543, 0x00100042, 0x00000000,
    0x00004002, 0x00000001, 0x00000002, 0x00000000, 0x00000000, 0x00107b46, 0x00000000, 0x90000048,
    0x800000c2, 0x00155543, 0x00100082, 0x00000000, 0x00004002, 0x3eae147b, 0x3eae147b, 0x00000000,
    0x00000000, 0x00107b46, 0x00000000, 0x00106000, 0x00000000, 0x00004001, 0x00000000, 0x090000a8,
    0x0011e0f2, 0x00000001, 0x00004001, 0x0000000a, 0x00004001, 0x00000000, 0x00100e46, 0x00000000,
    0x90000048, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3e99999a, 0x3e99999a,
    0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x00106000, 0x00000000, 0x00004001, 0x00000000,
    0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x0000000d, 0x00004001, 0x00000000, 0x00100e46,
    0x00000000, 0x90000048, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3e9eb852,
    0x3e9eb852, 0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x00106000, 0x00000000, 0x00004001,
    0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x0000000e, 0x00004001, 0x00000000,
    0x00100396, 0x00000000, 0x98000049, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002,
    0x3ea3d70a, 0x3ea3d70a, 0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x00106000, 0x00000000,
    0x00004002, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00004002, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x0000000f, 0x00004001,
    0x00000000, 0x001001b6, 0x00000000, 0x8c00002d, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000,
    0x00004002, 0x00000001, 0x00000001, 0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x090000a8,
    0x0011e0f2, 0x00000001, 0x00004001, 0x00000010, 0x00004001, 0x00000000, 0x00100e46, 0x00000000,
    0x8d00002d, 0x80000201, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x00000000,
    0x00000001, 0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x090000a8, 0x0011e0f2, 0x00000001,
    0x00004001, 0x00000011, 0x00004001, 0x00000000, 0x00100396, 0x00000000, 0x8c00002d, 0x800000c2,
    0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x00000009, 0x00000009, 0x00000000, 0x00000000,
    0x00107e46, 0x00000001, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000012, 0x00004001,
    0x00000000, 0x00100e46, 0x00000000, 0x8e00006d, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000,
    0x00004002, 0x3f000000, 0x3f000000, 0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x0010600a,
    0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000013, 0x00004001, 0x00000000,
    0x00100396, 0x00000000, 0x8e00006d, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002,
    0x3f000000, 0x3f000000, 0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x0010601a, 0x00000000,
    0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000014, 0x00004001, 0x00000000, 0x00100e46,
    0x00000000, 0x8e00006d, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3f000000,
    0x3f000000, 0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x0010602a, 0x00000000, 0x090000a8,
    0x0011e0f2, 0x00000001, 0x00004001, 0x00000015, 0x00004001, 0x00000000, 0x00100e46, 0x00000000,
    0x8e00006d, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3f000000, 0x3f000000,
    0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x0010603a, 0x00000000, 0x090000a8, 0x0011e0f2,
    0x00000001, 0x00004001, 0x00000016, 0x00004001, 0x00000000, 0x00100e46, 0x00000000, 0x90000048,
    0x800000c2, 0x00155543, 0x00100012, 0x00000000, 0x00004002, 0x3ea8f5c3, 0x3ea8f5c3, 0x00000000,
    0x00000000, 0x00107936, 0x00000001, 0x00106000, 0x00000000, 0x00004001, 0x00000000, 0x8c00002d,
    0x800000c2, 0x00155543, 0x00100022, 0x00000000, 0x00004002, 0x00000002, 0x00000001, 0x00000000,
    0x00000000, 0x00107e46, 0x00000001, 0x8c00002d, 0x800000c2, 0x00155543, 0x00100042, 0x00000000,
    0x00004002, 0x00000001, 0x00000002, 0x00000000, 0x00000000, 0x00107b46, 0x00000001, 0x90000048,
    0x800000c2, 0x00155543, 0x00100082, 0x00000000, 0x00004002, 0x3eae147b, 0x3eae147b, 0x00000000,
    0x00000000, 0x00107b46, 0x00000001, 0x00106000, 0x00000000, 0x00004001, 0x00000000, 0x090000a8,
    0x0011e0f2, 0x00000001, 0x00004001, 0x00000017, 0x00004001, 0x00000000, 0x00100e46, 0x00000000,
    0x9000007e, 0x800000c2, 0x00155543, 0x001000c2, 0x00000000, 0x00004002, 0x3f000000, 0x3f000000,
    0x00000000, 0x00000000, 0x00107c96, 0x00000000, 0x0010600a, 0x00000001, 0x00004001, 0x3ecccccd,
    0x90000047, 0x800000c2, 0x00155543, 0x00100012, 0x00000000, 0x00004002, 0x3e99999a, 0x3e99999a,
    0x00000000, 0x00000000, 0x00107006, 0x00000000, 0x00106000, 0x00000001, 0x00004001, 0x3e99999a,
    0x90000047, 0x800000c2, 0x00155543, 0x00100022, 0x00000000, 0x00004002, 0x3e99999a, 0x3e99999a,
    0x00000000, 0x00000000, 0x00107006, 0x00000000, 0x00106000, 0x00000001, 0x00004001, 0x3ecccccd,
    0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x0000001a, 0x00004001, 0x00000000, 0x00100e46,
    0x00000000, 0x8e000045, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3eb33333,
    0x3eb33333, 0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x00106000, 0x00000000, 0x090000a8,
    0x0011e0f2, 0x00000001, 0x00004001, 0x0000000b, 0x00004001, 0x00000000, 0x00100396, 0x00000000,
    0x9000004a, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3eb851ec, 0x3eb851ec,
    0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x00106000, 0x00000000, 0x00004001, 0x00000000,
    0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x0000000c, 0x00004001, 0x00000000, 0x00100e46,
    0x00000000, 0x8e000045, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3eb33333,
    0x3eb33333, 0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x00106000, 0x00000000, 0x090000a8,
    0x0011e0f2, 0x00000001, 0x00004001, 0x00000018, 0x00004001, 0x00000000, 0x00100396, 0x00000000,
    0x9000004a, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3eb851ec, 0x3eb851ec,
    0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x00106000, 0x00000000, 0x00004001, 0x00000000,
    0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000019, 0x00004001, 0x00000000, 0x00100e46,
    0x00000000, 0x08000036, 0x001020f2, 0x00000000, 0x00004002, 0x3f800000, 0x3f800000, 0x3f800000,
    0x3f800000, 0x0100003e,
};

static const DWORD compared_cs_code[] = {
    0x43425844, 0xb22744b1, 0x0343a561, 0x2c52764e, 0x9e3fbbb7, 0x00000001, 0x00000b28, 0x00000003,
    0x0000002c, 0x0000003c, 0x0000004c, 0x4e475349, 0x00000008, 0x00000000, 0x00000008, 0x4e47534f,
    0x00000008, 0x00000000, 0x00000008, 0x58454853, 0x00000ad4, 0x00050050, 0x000002b5, 0x0100086a,
    0x0300005a, 0x00106000, 0x00000000, 0x0300085a, 0x00106000, 0x00000001, 0x04001858, 0x00107000,
    0x00000000, 0x00005555, 0x04001858, 0x00107000, 0x00000001, 0x00005555, 0x0400009e, 0x0011e000,
    0x00000001, 0x00000010, 0x02000068, 0x00000001, 0x0400009b, 0x00000001, 0x00000001, 0x00000001,
    0x90000048, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3e99999a, 0x3e99999a,
    0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x00106000, 0x00000000, 0x00004001, 0x00000000,
    0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000000, 0x00004001, 0x00000000, 0x00100e46,
    0x00000000, 0x90000048, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3e9eb852,
    0x3e9eb852, 0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x00106000, 0x00000000, 0x00004001,
    0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000001, 0x00004001, 0x00000000,
    0x00100396, 0x00000000, 0x98000049, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002,
    0x3ea3d70a, 0x3ea3d70a, 0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x00106000, 0x00000000,
    0x00004002, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00004002, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000002, 0x00004001,
    0x00000000, 0x001001b6, 0x00000000, 0x8c00002d, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000,
    0x00004002, 0x00000001, 0x00000001, 0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x090000a8,
    0x0011e0f2, 0x00000001, 0x00004001, 0x00000003, 0x00004001, 0x00000000, 0x00100e46, 0x00000000,
    0x8d00002d, 0x80000201, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x00000000,
    0x00000001, 0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001,
    0x00004001, 0x00000004, 0x00004001, 0x00000000, 0x00100396, 0x00000000, 0x8c00002d, 0x800000c2,
    0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x00000009, 0x00000009, 0x00000000, 0x00000000,
    0x00107e46, 0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000005, 0x00004001,
    0x00000000, 0x00100e46, 0x00000000, 0x8e00006d, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000,
    0x00004002, 0x3f000000, 0x3f000000, 0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x0010600a,
    0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000006, 0x00004001, 0x00000000,
    0x00100396, 0x00000000, 0x8e00006d, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002,
    0x3f000000, 0x3f000000, 0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x0010601a, 0x00000000,
    0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000007, 0x00004001, 0x00000000, 0x00100e46,
    0x00000000, 0x8e00006d, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3f000000,
    0x3f000000, 0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x0010602a, 0x00000000, 0x090000a8,
    0x0011e0f2, 0x00000001, 0x00004001, 0x00000008, 0x00004001, 0x00000000, 0x00100e46, 0x00000000,
    0x8e00006d, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3f000000, 0x3f000000,
    0x00000000, 0x00000000, 0x00107e46, 0x00000000, 0x0010603a, 0x00000000, 0x090000a8, 0x0011e0f2,
    0x00000001, 0x00004001, 0x00000009, 0x00004001, 0x00000000, 0x00100e46, 0x00000000, 0x90000048,
    0x800000c2, 0x00155543, 0x00100012, 0x00000000, 0x00004002, 0x3ea8f5c3, 0x3ea8f5c3, 0x00000000,
    0x00000000, 0x00107936, 0x00000000, 0x00106000, 0x00000000, 0x00004001, 0x00000000, 0x8c00002d,
    0x800000c2, 0x00155543, 0x00100022, 0x00000000, 0x00004002, 0x00000002, 0x00000001, 0x00000000,
    0x00000000, 0x00107e46, 0x00000000, 0x8c00002d, 0x800000c2, 0x00155543, 0x00100042, 0x00000000,
    0x00004002, 0x00000001, 0x00000002, 0x00000000, 0x00000000, 0x00107b46, 0x00000000, 0x90000048,
    0x800000c2, 0x00155543, 0x00100082, 0x00000000, 0x00004002, 0x3eae147b, 0x3eae147b, 0x00000000,
    0x00000000, 0x00107b46, 0x00000000, 0x00106000, 0x00000000, 0x00004001, 0x00000000, 0x090000a8,
    0x0011e0f2, 0x00000001, 0x00004001, 0x0000000a, 0x00004001, 0x00000000, 0x00100e46, 0x00000000,
    0x90000048, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3e99999a, 0x3e99999a,
    0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x00106000, 0x00000000, 0x00004001, 0x00000000,
    0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x0000000d, 0x00004001, 0x00000000, 0x00100e46,
    0x00000000, 0x90000048, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3e9eb852,
    0x3e9eb852, 0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x00106000, 0x00000000, 0x00004001,
    0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x0000000e, 0x00004001, 0x00000000,
    0x00100396, 0x00000000, 0x98000049, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002,
    0x3ea3d70a, 0x3ea3d70a, 0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x00106000, 0x00000000,
    0x00004002, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00004002, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x0000000f, 0x00004001,
    0x00000000, 0x001001b6, 0x00000000, 0x8c00002d, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000,
    0x00004002, 0x00000001, 0x00000001, 0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x090000a8,
    0x0011e0f2, 0x00000001, 0x00004001, 0x00000010, 0x00004001, 0x00000000, 0x00100e46, 0x00000000,
    0x8d00002d, 0x80000201, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x00000000,
    0x00000001, 0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x090000a8, 0x0011e0f2, 0x00000001,
    0x00004001, 0x00000011, 0x00004001, 0x00000000, 0x00100396, 0x00000000, 0x8c00002d, 0x800000c2,
    0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x00000009, 0x00000009, 0x00000000, 0x00000000,
    0x00107e46, 0x00000001, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000012, 0x00004001,
    0x00000000, 0x00100e46, 0x00000000, 0x8e00006d, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000,
    0x00004002, 0x3f000000, 0x3f000000, 0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x0010600a,
    0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000013, 0x00004001, 0x00000000,
    0x00100396, 0x00000000, 0x8e00006d, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002,
    0x3f000000, 0x3f000000, 0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x0010601a, 0x00000000,
    0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000014, 0x00004001, 0x00000000, 0x00100e46,
    0x00000000, 0x8e00006d, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3f000000,
    0x3f000000, 0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x0010602a, 0x00000000, 0x090000a8,
    0x0011e0f2, 0x00000001, 0x00004001, 0x00000015, 0x00004001, 0x00000000, 0x00100e46, 0x00000000,
    0x8e00006d, 0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3f000000, 0x3f000000,
    0x00000000, 0x00000000, 0x00107e46, 0x00000001, 0x0010603a, 0x00000000, 0x090000a8, 0x0011e0f2,
    0x00000001, 0x00004001, 0x00000016, 0x00004001, 0x00000000, 0x00100e46, 0x00000000, 0x90000048,
    0x800000c2, 0x00155543, 0x00100012, 0x00000000, 0x00004002, 0x3ea8f5c3, 0x3ea8f5c3, 0x00000000,
    0x00000000, 0x00107936, 0x00000001, 0x00106000, 0x00000000, 0x00004001, 0x00000000, 0x8c00002d,
    0x800000c2, 0x00155543, 0x00100022, 0x00000000, 0x00004002, 0x00000002, 0x00000001, 0x00000000,
    0x00000000, 0x00107e46, 0x00000001, 0x8c00002d, 0x800000c2, 0x00155543, 0x00100042, 0x00000000,
    0x00004002, 0x00000001, 0x00000002, 0x00000000, 0x00000000, 0x00107b46, 0x00000001, 0x90000048,
    0x800000c2, 0x00155543, 0x00100082, 0x00000000, 0x00004002, 0x3eae147b, 0x3eae147b, 0x00000000,
    0x00000000, 0x00107b46, 0x00000001, 0x00106000, 0x00000000, 0x00004001, 0x00000000, 0x090000a8,
    0x0011e0f2, 0x00000001, 0x00004001, 0x00000017, 0x00004001, 0x00000000, 0x00100e46, 0x00000000,
    0x9000007e, 0x800000c2, 0x00155543, 0x001000c2, 0x00000000, 0x00004002, 0x3f000000, 0x3f000000,
    0x00000000, 0x00000000, 0x00107c96, 0x00000000, 0x0010600a, 0x00000001, 0x00004001, 0x3ecccccd,
    0x90000047, 0x800000c2, 0x00155543, 0x00100012, 0x00000000, 0x00004002, 0x3e99999a, 0x3e99999a,
    0x00000000, 0x00000000, 0x00107006, 0x00000000, 0x00106000, 0x00000001, 0x00004001, 0x3e99999a,
    0x90000047, 0x800000c2, 0x00155543, 0x00100022, 0x00000000, 0x00004002, 0x3e99999a, 0x3e99999a,
    0x00000000, 0x00000000, 0x00107006, 0x00000000, 0x00106000, 0x00000001, 0x00004001, 0x3ecccccd,
    0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x0000001a, 0x00004001, 0x00000000, 0x00100e46,
    0x00000000, 0x0100003e,
};

#define COMPARED_SIZE 4
#define COMPARED_READS 13
#define COMPARED_ROWS (2 * COMPARED_READS + 1)

/* A texture whose texels hold their numbers from 1 on, in sixteenths */
static HRESULT create_numbered_texels(ID3D11Device *device, ID3D11DeviceContext *context, DXGI_FORMAT format,
                                      DXGI_FORMAT view_format, UINT bind, UINT misc, ID3D11Texture2D **image,
                                      ID3D11ShaderResourceView **srv)
{
    D3D11_TEXTURE2D_DESC desc = {COMPARED_SIZE, COMPARED_SIZE, 1, 1, format, {1, 0}, D3D11_USAGE_DEFAULT,
                                 bind | D3D11_BIND_SHADER_RESOURCE, 0, misc};
    const D3D11_SHADER_RESOURCE_VIEW_DESC view = {.Format = view_format,
                                                  .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
                                                  .Texture2D = {0, 1}};
    const BOOL is_unorm = view_format == DXGI_FORMAT_R16_UNORM;
    float floats[COMPARED_SIZE * COMPARED_SIZE];
    USHORT unorms[COMPARED_SIZE * COMPARED_SIZE];
    const D3D11_SUBRESOURCE_DATA data = {is_unorm ? (const void *)unorms : floats,
                                         COMPARED_SIZE * (is_unorm ? sizeof(*unorms) : sizeof(*floats)), 0};
    ID3D11Texture2D *staging;
    HRESULT hr;
    UINT i;

    for (i = 0; i < ARRAYSIZE(floats); i++)
    {
        floats[i] = (i + 1) / 16.0f;
        unorms[i] = (i + 1) * 65535 / 16;
    }
    if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, image)))
        return hr;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, &data, &staging)))
        return hr;
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)*image, (ID3D11Resource *)staging);
    ID3D11Texture2D_Release(staging);
    return ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)*image, &view, srv);
}

/* One for samples and one for comparisons */
static HRESULT create_point_samplers(ID3D11Device *device, ID3D11SamplerState *samplers[2])
{
    D3D11_SAMPLER_DESC desc = {.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT, .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
                               .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
                               .MaxAnisotropy = 1, .ComparisonFunc = D3D11_COMPARISON_NEVER,
                               .MaxLOD = D3D11_FLOAT32_MAX};
    HRESULT hr;

    if (FAILED(hr = ID3D11Device_CreateSamplerState(device, &desc, &samplers[0])))
        return hr;
    desc.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_POINT;
    desc.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
    return ID3D11Device_CreateSamplerState(device, &desc, &samplers[1]);
}

/* Reads the view in a pixel and a compute shader and adds the rows that differ, or that are not 0 of nothing, to bad */
static HRESULT read_compared(ID3D11Device *device, ID3D11DeviceContext *context, const char *name,
                             ID3D11ShaderResourceView *srv, BOOL is_nothing, UINT *bad)
{
    /* Texel 1, 1 is number 6. A gather has its x at the lower left and goes on counterclockwise */
    static const float t = 6 / 16.0f, reads[COMPARED_READS][4] = {
        {t, 0, 0, 1}, {0, 0, 1, t}, {1, 0, 0, t}, {t, 0, 0, 1}, {0, 0, 1, t}, {0, 0, 0, 1},
        {11 / 16.0f, 7 / 16.0f, 6 / 16.0f, 10 / 16.0f}, {0, 0, 0, 0}, {0, 0, 0, 0}, {1, 1, 1, 1}, {1, 0, 1, 0},
        {0, 0, 1, t}, {t, 0, 0, 1},
    }, comparisons[4] = {1, 0, 1, 0}, nothing[4] = {0};
    static const char *const what[COMPARED_READS] = {
        "SampleLevel", "SampleLevel.yzwx", "SampleGrad.wzyx", "Load", "Load.yzwx", "Load outside", "GatherRed.yzwx",
        "GatherGreen", "GatherBlue", "GatherAlpha", "single components", "Sample.yzwx", "SampleBias",
    };
    static const UINT nines[4] = {0x41100000, 0x41100000, 0x41100000, 0x41100000};
    ID3D11ShaderResourceView *const srvs[2] = {srv, srv};
    ID3D11SamplerState *samplers[2] = {NULL};
    ID3D11ComputeShader *cs = NULL;
    HRESULT hr;
    UINT i, k, c, compute;

    if (FAILED(hr = create_point_samplers(device, samplers))
        || FAILED(hr = ID3D11Device_CreateComputeShader(device, compared_cs_code, sizeof(compared_cs_code), NULL, &cs)))
        return hr;
    for (compute = 0; compute < 2; compute++)
    {
        ID3D11UnorderedAccessView *uav;
        ID3D11Buffer *buffer, *staging;
        ID3D11Texture2D *copies[2];
        D3D11_MAPPED_SUBRESOURCE maps[2], map;

        if (FAILED(hr = create_uav(device, COMPARED_ROWS * 16, 16, DXGI_FORMAT_UNKNOWN, COMPARED_ROWS, 0, &buffer, &uav)))
            return hr;
        ID3D11DeviceContext_ClearUnorderedAccessViewUint(context, uav, nines);
        if (compute)
        {
            ID3D11DeviceContext_CSSetShader(context, cs, NULL, 0);
            ID3D11DeviceContext_CSSetShaderResources(context, 0, 2, srvs);
            ID3D11DeviceContext_CSSetSamplers(context, 0, 2, samplers);
            ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 1, 1, &uav, NULL);
            ID3D11DeviceContext_Dispatch(context, 1, 1, 1);
            ID3D11DeviceContext_ClearState(context);
        }
        else
        {
            ID3D11DeviceContext_PSSetShaderResources(context, 0, 2, srvs);
            ID3D11DeviceContext_PSSetSamplers(context, 0, 2, samplers);
            if (FAILED(hr = draw_corners(device, context, compared_ps_code, sizeof(compared_ps_code), 1, 1, uav, copies, maps)))
                return hr;
            for (k = 0; k < 2; k++)
            {
                ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)copies[k], 0);
                ID3D11Texture2D_Release(copies[k]);
            }
        }
        if (FAILED(hr = map_buffer(device, context, buffer, COMPARED_ROWS * 16, &staging, &map)))
            return hr;
        for (i = 0; i < COMPARED_ROWS; i++)
        {
            const float *got = (const float *)map.pData + 4 * i, *want = nothing;
            const UINT read = i % COMPARED_READS;
            const BOOL compares = i == 2 * COMPARED_READS;

            /* Those take the LOD from the neighbours, which a compute shader has not */
            if (compute && !compares && read >= COMPARED_READS - 2)
                continue;
            if (!is_nothing)
                want = compares ? comparisons : reads[read];
            for (c = 0; c < 4 && fabsf(got[c] - want[c]) < 1 / 1024.0f; c++)
                ;
            if (c < 4 && ++*bad)
                printf(PREFIX "%s, %s shader, %s of the texture that is %scompared: %g %g %g %g, want %g %g %g %g\n", name,
                       compute ? "compute" : "pixel", compares ? "comparisons" : what[read],
                       i < COMPARED_READS || compares ? "" : "not ", got[0], got[1], got[2], got[3], want[0], want[1],
                       want[2], want[3]);
        }
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
        ID3D11Buffer_Release(staging);
        ID3D11UnorderedAccessView_Release(uav);
        ID3D11Buffer_Release(buffer);
    }
    ID3D11ComputeShader_Release(cs);
    for (k = 0; k < 2; k++)
        ID3D11SamplerState_Release(samplers[k]);
    return S_OK;
}

/* The second slice of an array, compared as well and not, and a texture with 4 samples
   Texture2DArray image : register(t0);
   Texture2DArray plain : register(t1);
   Texture2DMS<float4> samples : register(t2);
   SamplerState nearest : register(s0);
   SamplerComparisonState compare : register(s1);
   RWStructuredBuffer<float4> results : register(u1);
   void read(Texture2DArray from, uint to) {
     results[to] = from.SampleLevel(nearest, float3(0.3, 0.3, 1), 0).yzwx;
     results[to + 1] = from.Load(int4(1, 1, 1, 0));
     results[to + 2] = from.GatherGreen(nearest, float3(0.5, 0.5, 1));
     results[to + 3] = from.GatherAlpha(nearest, float3(0.5, 0.5, 1));
   }
   [numthreads(1, 1, 1)] void kinds_cs() {
     read(image, 0);
     read(plain, 4);
     results[8] = samples.Load(int2(1, 1), 2);
     results[9] = samples.Load(int2(2, 1), 3).yzwx;
     results[10] = float4(image.SampleCmpLevelZero(compare, float3(0.3, 0.3, 1), 0.3),
                          image.SampleCmpLevelZero(compare, float3(0.3, 0.3, 1), 0.4), 0, 1);
   }
*/
static const DWORD depth_kinds_cs_code[] = {
    0x43425844, 0xd660e205, 0xca48bfeb, 0xee317f16, 0x6282dd56, 0x00000001, 0x00000530, 0x00000003,
    0x0000002c, 0x0000003c, 0x0000004c, 0x4e475349, 0x00000008, 0x00000000, 0x00000008, 0x4e47534f,
    0x00000008, 0x00000000, 0x00000008, 0x58454853, 0x000004dc, 0x00050050, 0x00000137, 0x0100086a,
    0x0300005a, 0x00106000, 0x00000000, 0x0300085a, 0x00106000, 0x00000001, 0x04004058, 0x00107000,
    0x00000000, 0x00005555, 0x04004058, 0x00107000, 0x00000001, 0x00005555, 0x04002058, 0x00107000,
    0x00000002, 0x00005555, 0x0400009e, 0x0011e000, 0x00000001, 0x00000010, 0x02000068, 0x00000001,
    0x0400009b, 0x00000001, 0x00000001, 0x00000001, 0x90000048, 0x80000202, 0x00155543, 0x001000f2,
    0x00000000, 0x00004002, 0x3e99999a, 0x3e99999a, 0x3f800000, 0x00000000, 0x00107e46, 0x00000000,
    0x00106000, 0x00000000, 0x00004001, 0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001,
    0x00000000, 0x00004001, 0x00000000, 0x00100396, 0x00000000, 0x8c00002d, 0x80000202, 0x00155543,
    0x001000f2, 0x00000000, 0x00004002, 0x00000001, 0x00000001, 0x00000001, 0x00000000, 0x00107e46,
    0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000001, 0x00004001, 0x00000000,
    0x00100e46, 0x00000000, 0x8e00006d, 0x80000202, 0x00155543, 0x001000f2, 0x00000000, 0x00004002,
    0x3f000000, 0x3f000000, 0x3f800000, 0x00000000, 0x00107e46, 0x00000000, 0x0010601a, 0x00000000,
    0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000002, 0x00004001, 0x00000000, 0x00100e46,
    0x00000000, 0x8e00006d, 0x80000202, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3f000000,
    0x3f000000, 0x3f800000, 0x00000000, 0x00107e46, 0x00000000, 0x0010603a, 0x00000000, 0x090000a8,
    0x0011e0f2, 0x00000001, 0x00004001, 0x00000003, 0x00004001, 0x00000000, 0x00100e46, 0x00000000,
    0x90000048, 0x80000202, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3e99999a, 0x3e99999a,
    0x3f800000, 0x00000000, 0x00107e46, 0x00000001, 0x00106000, 0x00000000, 0x00004001, 0x00000000,
    0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000004, 0x00004001, 0x00000000, 0x00100396,
    0x00000000, 0x8c00002d, 0x80000202, 0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x00000001,
    0x00000001, 0x00000001, 0x00000000, 0x00107e46, 0x00000001, 0x090000a8, 0x0011e0f2, 0x00000001,
    0x00004001, 0x00000005, 0x00004001, 0x00000000, 0x00100e46, 0x00000000, 0x8e00006d, 0x80000202,
    0x00155543, 0x001000f2, 0x00000000, 0x00004002, 0x3f000000, 0x3f000000, 0x3f800000, 0x00000000,
    0x00107e46, 0x00000001, 0x0010601a, 0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001,
    0x00000006, 0x00004001, 0x00000000, 0x00100e46, 0x00000000, 0x8e00006d, 0x80000202, 0x00155543,
    0x001000f2, 0x00000000, 0x00004002, 0x3f000000, 0x3f000000, 0x3f800000, 0x00000000, 0x00107e46,
    0x00000001, 0x0010603a, 0x00000000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000007,
    0x00004001, 0x00000000, 0x00100e46, 0x00000000, 0x8e00002e, 0x80000102, 0x00155543, 0x001000f2,
    0x00000000, 0x00004002, 0x00000001, 0x00000001, 0x00000000, 0x00000000, 0x00107e46, 0x00000002,
    0x00004001, 0x00000002, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000008, 0x00004001,
    0x00000000, 0x00100e46, 0x00000000, 0x8e00002e, 0x80000102, 0x00155543, 0x001000f2, 0x00000000,
    0x00004002, 0x00000002, 0x00000001, 0x00000000, 0x00000000, 0x00107e46, 0x00000002, 0x00004001,
    0x00000003, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x00000009, 0x00004001, 0x00000000,
    0x00100396, 0x00000000, 0x90000047, 0x80000202, 0x00155543, 0x00100012, 0x00000000, 0x00004002,
    0x3e99999a, 0x3e99999a, 0x3f800000, 0x00000000, 0x00107006, 0x00000000, 0x00106000, 0x00000001,
    0x00004001, 0x3e99999a, 0x90000047, 0x80000202, 0x00155543, 0x00100022, 0x00000000, 0x00004002,
    0x3e99999a, 0x3e99999a, 0x3f800000, 0x00000000, 0x00107006, 0x00000000, 0x00106000, 0x00000001,
    0x00004001, 0x3ecccccd, 0x08000036, 0x001000c2, 0x00000000, 0x00004002, 0x00000000, 0x00000000,
    0x00000000, 0x3f800000, 0x090000a8, 0x0011e0f2, 0x00000001, 0x00004001, 0x0000000a, 0x00004001,
    0x00000000, 0x00100e46, 0x00000000, 0x0100003e,
};

/* Reads the depth in depth textures with slices and with samples and adds the rows that differ to bad */
static HRESULT read_depth_kinds(ID3D11Device *device, ID3D11DeviceContext *context, const char *name, DXGI_FORMAT format,
                                DXGI_FORMAT view_format, UINT *bad)
{
    static const float t = 6 / 16.0f, want[11][4] = {
        {0, 0, 1, t}, {t, 0, 0, 1}, {0, 0, 0, 0}, {1, 1, 1, 1}, {0, 0, 1, t}, {t, 0, 0, 1}, {0, 0, 0, 0}, {1, 1, 1, 1},
        {t, 0, 0, 1}, {0, 0, 1, t}, {1, 0, 0, 1},
    };
    D3D11_TEXTURE2D_DESC desc = {COMPARED_SIZE, COMPARED_SIZE, 1, 2, format, {1, 0}, D3D11_USAGE_DEFAULT,
                                 D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {.Format = view_format,
                                                .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY,
                                                .Texture2DArray = {0, 1, 0, 2}};
    D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc = {
        .Format = view_format == DXGI_FORMAT_R16_UNORM ? DXGI_FORMAT_D16_UNORM : DXGI_FORMAT_D32_FLOAT,
        .ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY, .Texture2DArray = {0, 0, 1}};
    ID3D11ShaderResourceView *srvs[3] = {NULL};
    ID3D11SamplerState *samplers[2] = {NULL};
    ID3D11UnorderedAccessView *uav;
    ID3D11Buffer *buffer, *staging;
    ID3D11Texture2D *images[2];
    ID3D11DepthStencilView *dsv;
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11ComputeShader *cs;
    HRESULT hr;
    UINT i, c;

    if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &images[0])))
        return hr;
    desc.ArraySize = 1;
    desc.SampleDesc.Count = 4;
    if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &images[1])))
        return hr;
    /* The first slice, the second one and the samples */
    for (i = 0; i < 3; i++)
    {
        dsv_desc.Texture2DArray.FirstArraySlice = i;
        if (i == 2)
            dsv_desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
        if (FAILED(hr = ID3D11Device_CreateDepthStencilView(device, (ID3D11Resource *)images[i / 2], &dsv_desc, &dsv)))
            return hr;
        ID3D11DeviceContext_ClearDepthStencilView(context, dsv, D3D11_CLEAR_DEPTH, i ? t : 0.75f, 0);
        ID3D11DepthStencilView_Release(dsv);
    }
    if (FAILED(hr = ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)images[0], &srv_desc, &srvs[0])))
        return hr;
    srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
    if (FAILED(hr = ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)images[1], &srv_desc, &srvs[2]))
        || FAILED(hr = create_point_samplers(device, samplers))
        || FAILED(hr = create_uav(device, sizeof(want), 16, DXGI_FORMAT_UNKNOWN, ARRAYSIZE(want), 0, &buffer, &uav))
        || FAILED(hr = ID3D11Device_CreateComputeShader(device, depth_kinds_cs_code, sizeof(depth_kinds_cs_code), NULL, &cs)))
        return hr;
    srvs[1] = srvs[0];
    ID3D11DeviceContext_CSSetShader(context, cs, NULL, 0);
    ID3D11DeviceContext_CSSetShaderResources(context, 0, 3, srvs);
    ID3D11DeviceContext_CSSetSamplers(context, 0, 2, samplers);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 1, 1, &uav, NULL);
    ID3D11DeviceContext_Dispatch(context, 1, 1, 1);
    ID3D11DeviceContext_ClearState(context);
    if (FAILED(hr = map_buffer(device, context, buffer, sizeof(want), &staging, &map)))
        return hr;
    for (i = 0; i < ARRAYSIZE(want); i++)
    {
        const float *got = (const float *)map.pData + 4 * i;

        for (c = 0; c < 4 && fabsf(got[c] - want[i][c]) < 1 / 1024.0f; c++)
            ;
        if (c < 4 && ++*bad)
            printf(PREFIX "%s, %s, read %u: %g %g %g %g, want %g %g %g %g\n", name,
                   i == 10 ? "comparisons with a slice" : i >= 8 ? "4 samples"
                   : i >= 4 ? "a slice that is not compared" : "a slice that is compared",
                   i, got[0], got[1], got[2], got[3], want[i][0], want[i][1], want[i][2], want[i][3]);
    }
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
    ID3D11Buffer_Release(staging);
    ID3D11ComputeShader_Release(cs);
    ID3D11UnorderedAccessView_Release(uav);
    ID3D11Buffer_Release(buffer);
    for (i = 0; i < 2; i++)
    {
        ID3D11SamplerState_Release(samplers[i]);
        ID3D11ShaderResourceView_Release(srvs[2 * i]);
        ID3D11Texture2D_Release(images[i]);
    }
    return S_OK;
}

static int check_compared_color(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const struct
    {
        const char *name;
        DXGI_FORMAT format, view;
        UINT bind;
    } rows[] = {
        {"R32_FLOAT", DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_FLOAT, 0},
        {"R16_UNORM", DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UNORM, 0},
        {"D32_FLOAT", DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT, D3D11_BIND_DEPTH_STENCIL},
        {"D16_UNORM", DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_R16_UNORM, D3D11_BIND_DEPTH_STENCIL},
    };
    ID3D11ShaderResourceView *srv;
    ID3D11Texture2D *image;
    UINT i, bad = 0;
    HRESULT hr = S_OK;

    for (i = 0; SUCCEEDED(hr) && i < ARRAYSIZE(rows); i++)
    {
        if (FAILED(hr = create_numbered_texels(device, context, rows[i].format, rows[i].view, rows[i].bind, 0, &image, &srv)))
            break;
        hr = read_compared(device, context, rows[i].name, srv, FALSE, &bad);
        if (SUCCEEDED(hr) && rows[i].bind)
            hr = read_depth_kinds(device, context, rows[i].name, rows[i].format, rows[i].view, &bad);
        ID3D11ShaderResourceView_Release(srv);
        ID3D11Texture2D_Release(image);
    }
    if (FAILED(hr))
    {
        printf(PREFIX "compared-color: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    printf(PREFIX "compared-color: %u reads wrong\n", bad);
    printf(PREFIX "compared-color check %s\n", bad ? "FAILED" : "ok");
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

/* Without a view, and with one whose only mip SetResourceMinLOD takes off, every read gives 0, also the alpha (WARP,
   windows/results/lodclamp.txt). DXMT reads those through a null texture, which Metal's validation reports, so the
   bundle step does not run this case with it */
static int check_compared_nothing(ID3D11Device *device, ID3D11DeviceContext *context)
{
    ID3D11ShaderResourceView *srv = NULL;
    ID3D11Texture2D *image = NULL;
    UINT bad = 0;
    HRESULT hr;

    if (SUCCEEDED(hr = create_numbered_texels(device, context, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_FLOAT, 0,
                                              D3D11_RESOURCE_MISC_RESOURCE_CLAMP, &image, &srv))
        && SUCCEEDED(hr = read_compared(device, context, "no view", NULL, TRUE, &bad)))
    {
        ID3D11DeviceContext_SetResourceMinLOD(context, (ID3D11Resource *)image, 1);
        hr = read_compared(device, context, "no mip", srv, TRUE, &bad);
    }
    if (FAILED(hr))
    {
        printf(PREFIX "compared-nothing: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    printf(PREFIX "compared-nothing: %u reads wrong\n", bad);
    printf(PREFIX "compared-nothing check %s\n", bad ? "FAILED" : "ok");
    ID3D11ShaderResourceView_Release(srv);
    ID3D11Texture2D_Release(image);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

#define CLEAR_SIZE 8
#define CLEAR_LAYERS 2
#define CLEAR_LARGE 1024
#define CLEAR_READINGS 5
#define CLEAR_ATTEMPTS 3
#define CLEAR_TEXELS (CLEAR_SIZE * CLEAR_SIZE * CLEAR_LAYERS)

/* CLEAR_SLICE clears the second mip of the second of three slices */
enum clear_kind
{
    CLEAR_2D,
    CLEAR_ARRAY,
    CLEAR_SLICE,
    CLEAR_3D,
    CLEAR_BUFFER,
    CLEAR_RAW,
    CLEAR_STRUCTURED,
    CLEAR_KINDS
};

static const char *const clear_kinds[CLEAR_KINDS] = {
    "2D", "2D array", "one mip and slice", "3D", "typed buffer", "raw buffer", "structured buffer",
};

struct clear_format
{
    DXGI_FORMAT format;
    UINT bits[4]; /* of red, green, blue and alpha */
    BOOL blue_first;
};

/* A texel whose channels have the lower bits of the values. Returns its size in bytes */
static UINT pack_texel(const struct clear_format *format, const UINT *values, BYTE *texel)
{
    UINT i, c, bit, at = 0;

    memset(texel, 0, 16);
    for (i = 0; i < 4; i++)
    {
        c = format->blue_first && i != 1 && i != 3 ? 2 - i : i;
        for (bit = 0; bit < format->bits[c]; bit++, at++)
            texel[at / 8] |= (values[c] >> bit & 1) << at % 8;
    }
    return at / 8;
}

/* The elements at each end of a buffer that its view leaves out. A raw view starts at a multiple of 16 bytes */
static UINT clear_margin(enum clear_kind kind)
{
    return kind == CLEAR_BUFFER ? 1 : 4;
}

static HRESULT create_cleared(ID3D11Device *device, enum clear_kind kind, DXGI_FORMAT format, UINT texel_size,
                              BOOL staging, ID3D11Resource **resource)
{
    const D3D11_USAGE usage = staging ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT;
    const UINT bind = staging ? 0 : D3D11_BIND_UNORDERED_ACCESS, cpu = staging ? D3D11_CPU_ACCESS_READ : 0;
    const D3D11_TEXTURE2D_DESC image = {CLEAR_SIZE, CLEAR_SIZE, kind == CLEAR_SLICE ? 2 : 1,
                                        kind == CLEAR_SLICE ? 3 : kind == CLEAR_ARRAY ? CLEAR_LAYERS : 1, format,
                                        {1, 0}, usage, bind, cpu, 0};
    const D3D11_TEXTURE3D_DESC volume = {CLEAR_SIZE, CLEAR_SIZE, CLEAR_LAYERS, 1, format, usage, bind, cpu, 0};
    D3D11_BUFFER_DESC buffer = {CLEAR_TEXELS * texel_size, usage, bind, cpu, 0, 0};

    if (kind == CLEAR_RAW && !staging)
        buffer.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    if (kind == CLEAR_STRUCTURED && !staging)
    {
        buffer.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        buffer.StructureByteStride = texel_size;
    }
    if (kind >= CLEAR_BUFFER)
        return ID3D11Device_CreateBuffer(device, &buffer, NULL, (ID3D11Buffer **)resource);
    if (kind == CLEAR_3D)
        return ID3D11Device_CreateTexture3D(device, &volume, NULL, (ID3D11Texture3D **)resource);
    return ID3D11Device_CreateTexture2D(device, &image, NULL, (ID3D11Texture2D **)resource);
}

static HRESULT create_cleared_view(ID3D11Device *device, enum clear_kind kind, DXGI_FORMAT format,
                                   ID3D11Resource *resource, ID3D11UnorderedAccessView **uav)
{
    D3D11_UNORDERED_ACCESS_VIEW_DESC desc = {.Format = format, .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY};

    switch (kind)
    {
    case CLEAR_2D:
        desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        break;
    case CLEAR_ARRAY:
        desc.Texture2DArray.ArraySize = CLEAR_LAYERS;
        break;
    case CLEAR_SLICE:
        desc.Texture2DArray = (D3D11_TEX2D_ARRAY_UAV){1, 1, 1};
        break;
    case CLEAR_3D:
        desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE3D;
        desc.Texture3D.WSize = CLEAR_LAYERS;
        break;
    default:
        desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        desc.Buffer.FirstElement = clear_margin(kind);
        desc.Buffer.NumElements = CLEAR_TEXELS - 2 * clear_margin(kind);
        if (kind == CLEAR_RAW)
        {
            desc.Format = DXGI_FORMAT_R32_TYPELESS;
            desc.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        }
        else if (kind == CLEAR_STRUCTURED)
            desc.Format = DXGI_FORMAT_UNKNOWN;
        break;
    }
    return ID3D11Device_CreateUnorderedAccessView(device, resource, &desc, uav);
}

/* Whether a clear of the rectangles, or of the whole view without any, reaches a texel of the view */
static BOOL is_cleared(const D3D11_RECT *rects, UINT count, LONG x, LONG y)
{
    UINT i;

    for (i = 0; i < count; i++)
        if (rects[i].left <= x && x < rects[i].right && rects[i].top <= y && y < rects[i].bottom)
            return TRUE;
    return !count;
}

/* The texels of the copy that are not the wanted one, or not 0 where the clear does not reach: outside of the
   rectangles, at both ends of a buffer and in the other mips and slices of CLEAR_SLICE */
static HRESULT count_wrong_texels(ID3D11DeviceContext *context, enum clear_kind kind, ID3D11Resource *copy,
                                  const D3D11_RECT *rects, UINT count, const BYTE *want, UINT texel_size, UINT *wrong,
                                  BYTE *first)
{
    static const BYTE zero[16];
    const UINT subresources = kind == CLEAR_SLICE ? 6 : kind == CLEAR_ARRAY ? CLEAR_LAYERS : 1;
    const UINT depth = kind == CLEAR_3D || kind >= CLEAR_BUFFER ? CLEAR_LAYERS : 1, margin = clear_margin(kind);
    D3D11_MAPPED_SUBRESOURCE map;
    UINT i, x, y, z, sub;
    HRESULT hr;

    *wrong = 0;
    for (sub = 0; sub < subresources; sub++)
    {
        const UINT size = kind == CLEAR_SLICE && sub % 2 ? CLEAR_SIZE / 2 : CLEAR_SIZE;

        if (FAILED(hr = ID3D11DeviceContext_Map(context, copy, sub, D3D11_MAP_READ, 0, &map)))
            return hr;
        for (i = 0; i < depth * size * size; i++)
        {
            const BYTE *got = (const BYTE *)map.pData + i * texel_size;
            BOOL reached;

            x = i % size;
            y = i / size % size;
            z = i / (size * size);
            if (kind >= CLEAR_BUFFER)
                reached = i >= margin && i < CLEAR_TEXELS - margin && is_cleared(rects, count, i - margin, 0);
            else
            {
                got = (const BYTE *)map.pData + z * map.DepthPitch + y * map.RowPitch + x * texel_size;
                reached = (kind != CLEAR_SLICE || sub == 3) && is_cleared(rects, count, x, y);
            }
            if (memcmp(got, reached ? want : zero, texel_size) && !(*wrong)++)
                memcpy(first, got, texel_size);
        }
        ID3D11DeviceContext_Unmap(context, copy, sub);
    }
    return S_OK;
}

static void print_wrong_texels(UINT wrong, const BYTE *first, const BYTE *want, UINT texel_size)
{
    UINT i;

    printf("%u texels wrong, bytes", wrong);
    for (i = 0; i < texel_size; i++)
        printf(" %02x", first[i]);
    printf(", want");
    for (i = 0; i < texel_size; i++)
        printf(" %02x", want[i]);
    printf("\n");
}

/* How much the memory of the device grows with an image of the format, without and with unordered access. DXMT allocates
   and frees other memory on its own threads meanwhile, so it is the middle one of some readings */
static HRESULT measure_images(ID3D11Device *device, IDXGIAdapter3 *adapter, DXGI_FORMAT format, UINT64 bytes[2])
{
    D3D11_TEXTURE2D_DESC desc = {CLEAR_LARGE, CLEAR_LARGE, 1, 1, format, {1, 0}, D3D11_USAGE_DEFAULT, 0, 0, 0};
    ID3D11Texture2D *images[2 * CLEAR_READINGS] = {NULL};
    DXGI_QUERY_VIDEO_MEMORY_INFO before, after;
    UINT64 sorted[2][CLEAR_READINGS], growth;
    HRESULT hr = S_OK;
    UINT i, k;

    for (i = 0; SUCCEEDED(hr) && i < ARRAYSIZE(images); i++)
    {
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (i % 2 ? D3D11_BIND_UNORDERED_ACCESS : 0);
        if (FAILED(hr = IDXGIAdapter3_QueryVideoMemoryInfo(adapter, 0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &before))
            || FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &images[i]))
            || FAILED(hr = IDXGIAdapter3_QueryVideoMemoryInfo(adapter, 0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &after)))
            break;
        growth = after.CurrentUsage - before.CurrentUsage;
        for (k = i / 2; k && sorted[i % 2][k - 1] > growth; k--)
            sorted[i % 2][k] = sorted[i % 2][k - 1];
        sorted[i % 2][k] = growth;
    }
    for (i = 0; i < ARRAYSIZE(images); i++)
        if (images[i])
            ID3D11Texture2D_Release(images[i]);
    for (i = 0; SUCCEEDED(hr) && i < 2; i++)
        bytes[i] = sorted[i][CLEAR_READINGS / 2];
    return hr;
}

static int check_uint_clears(ID3D11Device *device, ID3D11DeviceContext *context)
{
    /* No NaN in any float format, and no lowest value of an SNORM one, which has a second representation */
    static const UINT values[2][4] = {{0x11, 0x22, 0x33, 0x44}, {0x12345a9b, 0x9abc9c5d, 0x0def6e17, 0x76543a7a}};
    static const struct clear_format formats[] = {
        {DXGI_FORMAT_A8_UNORM, {0, 0, 0, 8}, FALSE},
        {DXGI_FORMAT_R8_UNORM, {8}, FALSE},
        {DXGI_FORMAT_R8_SNORM, {8}, FALSE},
        {DXGI_FORMAT_R8_UINT, {8}, FALSE},
        {DXGI_FORMAT_R8_SINT, {8}, FALSE},
        {DXGI_FORMAT_R8G8_UNORM, {8, 8}, FALSE},
        {DXGI_FORMAT_R8G8_SNORM, {8, 8}, FALSE},
        {DXGI_FORMAT_R8G8B8A8_UNORM, {8, 8, 8, 8}, FALSE},
        {DXGI_FORMAT_R8G8B8A8_SNORM, {8, 8, 8, 8}, FALSE},
        {DXGI_FORMAT_R8G8B8A8_UINT, {8, 8, 8, 8}, FALSE},
        {DXGI_FORMAT_R8G8B8A8_SINT, {8, 8, 8, 8}, FALSE},
        {DXGI_FORMAT_B8G8R8A8_UNORM, {8, 8, 8, 8}, TRUE},
        {DXGI_FORMAT_R10G10B10A2_UNORM, {10, 10, 10, 2}, FALSE},
        {DXGI_FORMAT_R10G10B10A2_UINT, {10, 10, 10, 2}, FALSE},
        {DXGI_FORMAT_R11G11B10_FLOAT, {11, 11, 10}, FALSE},
        {DXGI_FORMAT_R16_UNORM, {16}, FALSE},
        {DXGI_FORMAT_R16_SNORM, {16}, FALSE},
        {DXGI_FORMAT_R16_FLOAT, {16}, FALSE},
        {DXGI_FORMAT_R16G16_UNORM, {16, 16}, FALSE},
        {DXGI_FORMAT_R16G16_SNORM, {16, 16}, FALSE},
        {DXGI_FORMAT_R16G16_FLOAT, {16, 16}, FALSE},
        {DXGI_FORMAT_R16G16B16A16_UNORM, {16, 16, 16, 16}, FALSE},
        {DXGI_FORMAT_R16G16B16A16_SNORM, {16, 16, 16, 16}, FALSE},
        {DXGI_FORMAT_R16G16B16A16_FLOAT, {16, 16, 16, 16}, FALSE},
        {DXGI_FORMAT_R16G16B16A16_SINT, {16, 16, 16, 16}, FALSE},
        {DXGI_FORMAT_R32_FLOAT, {32}, FALSE},
        {DXGI_FORMAT_R32_SINT, {32}, FALSE},
        {DXGI_FORMAT_R32G32_FLOAT, {32, 32}, FALSE},
        {DXGI_FORMAT_R32G32B32A32_FLOAT, {32, 32, 32, 32}, FALSE},
    };
    UINT i, k, v, wrong, texel_size, checked = 0, bad = 0;
    IDXGIAdapter *adapter = NULL;
    IDXGIAdapter3 *adapter3 = NULL;
    IDXGIDevice *dxgi = NULL;
    HRESULT hr;

    if (SUCCEEDED(hr = ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi))
        && SUCCEEDED(hr = IDXGIDevice_GetAdapter(dxgi, &adapter)))
        hr = IDXGIAdapter_QueryInterface(adapter, &IID_IDXGIAdapter3, (void **)&adapter3);
    for (i = 0; SUCCEEDED(hr) && i < ARRAYSIZE(formats); i++)
    {
        UINT64 bytes[2] = {0, 1};

        /* Allows atomic operations as well */
        if (formats[i].format == DXGI_FORMAT_R32_SINT)
            continue;
        for (k = 0; SUCCEEDED(hr) && k < CLEAR_ATTEMPTS && bytes[0] != bytes[1]; k++)
        {
            /* The images before are freed once the GPU is done with them */
            ID3D11DeviceContext_Flush(context);
            Sleep(5);
            hr = measure_images(device, adapter3, formats[i].format, bytes);
        }
        if (FAILED(hr) || bytes[0] == bytes[1])
            continue;
        bad++;
        printf(PREFIX "uint-clears: format %u: %llu bytes with unordered access, %llu without\n", formats[i].format,
               (unsigned long long)bytes[1], (unsigned long long)bytes[0]);
    }
    if (adapter3)
        IDXGIAdapter3_Release(adapter3);
    if (adapter)
        IDXGIAdapter_Release(adapter);
    if (dxgi)
        IDXGIDevice_Release(dxgi);
    for (i = 0; SUCCEEDED(hr) && i < ARRAYSIZE(formats); i++)
    {
        for (k = 0; SUCCEEDED(hr) && k < CLEAR_KINDS; k++)
        {
            ID3D11Resource *resource = NULL, *copy = NULL;
            ID3D11UnorderedAccessView *uav = NULL;
            BYTE want[16], first[16] = {0};

            /* Has no typed buffers, see typed-buffers */
            if (k == CLEAR_BUFFER && formats[i].format == DXGI_FORMAT_B8G8R8A8_UNORM)
                continue;
            /* Have no format and store words */
            if (k > CLEAR_BUFFER && formats[i].format != DXGI_FORMAT_R32_SINT)
                continue;
            texel_size = pack_texel(&formats[i], values[0], want);
            if (SUCCEEDED(hr = create_cleared(device, k, formats[i].format, texel_size, FALSE, &resource))
                && SUCCEEDED(hr = create_cleared(device, k, formats[i].format, texel_size, TRUE, &copy)))
                hr = create_cleared_view(device, k, formats[i].format, resource, &uav);
            for (v = 0; SUCCEEDED(hr) && v < 2; v++, checked++)
            {
                static const UINT zeros[4];

                pack_texel(&formats[i], values[v], want);
                ID3D11DeviceContext_ClearUnorderedAccessViewUint(context, uav, zeros);
                ID3D11DeviceContext_ClearUnorderedAccessViewUint(context, uav, values[v]);
                ID3D11DeviceContext_CopyResource(context, copy, resource);
                hr = count_wrong_texels(context, k, copy, NULL, 0, want, texel_size, &wrong, first);
                if (FAILED(hr) || !wrong)
                    continue;
                bad++;
                printf(PREFIX "uint-clears: format %u, %s, %s values: ", formats[i].format, clear_kinds[k],
                       v ? "wide" : "small");
                print_wrong_texels(wrong, first, want, texel_size);
            }
            if (FAILED(hr))
                printf(PREFIX "uint-clears: format %u, %s\n", formats[i].format, clear_kinds[k]);
            if (uav)
                ID3D11UnorderedAccessView_Release(uav);
            if (copy)
                ID3D11Resource_Release(copy);
            if (resource)
                ID3D11Resource_Release(resource);
        }
    }
    if (FAILED(hr))
    {
        printf(PREFIX "uint-clears: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    printf(PREFIX "uint-clears: %u of %u checks wrong\n", bad, checked + (UINT)ARRAYSIZE(formats) - 1);
    printf(PREFIX "uint-clears check %s\n", bad ? "FAILED" : "ok");
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

static int check_clear_view(ID3D11Device *device, ID3D11DeviceContext *context)
{
    /* Inside, over two edges, up to the last texel of the mip of CLEAR_SLICE, and one that ends before it starts */
    static const D3D11_RECT areas[] = {{1, 1, 3, 2}, {-5, 2, 2, 100}, {2, 0, 2, 4}, {4, 3, 2, 4}};
    static const D3D11_RECT ranges[] = {{3, 0, 9, 1}, {-5, 0, 1, 1}, {100, 0, 1000, 1}, {20, 0, 20, 1}, {40, 0, 30, 1}};
    static const struct
    {
        struct clear_format format;
        float color[4];
        UINT want[4];
    } clears[] = {
        {{DXGI_FORMAT_R8G8B8A8_UNORM, {8, 8, 8, 8}, FALSE}, {1.0f, 0.2f, -1.0f, 2.0f}, {255, 51, 0, 255}},
        {{DXGI_FORMAT_R8G8B8A8_UINT, {8, 8, 8, 8}, FALSE}, {17.0f, 235.99f, 300.0f, -5.0f}, {17, 235, 255, 0}},
        {{DXGI_FORMAT_R8G8B8A8_SINT, {8, 8, 8, 8}, FALSE}, {-5.0f, 100.75f, 300.0f, -300.0f}, {-5, 100, 127, -128}},
        {{DXGI_FORMAT_R32G32B32A32_UINT, {32, 32, 32, 32}, FALSE}, {NAN, INFINITY, 16777216.0f, 1.0f},
         {0, 0xffffffff, 0x1000000, 1}},
        {{DXGI_FORMAT_R32_SINT, {32}, FALSE}, {-3e9f}, {0x80000000}},
        {{DXGI_FORMAT_R32_FLOAT, {32}, FALSE}, {1.5f, 2.0f, 3.0f, 4.0f}, {0x3fc00000}},
    };
    UINT i, k, round, wrong, texel_size, checked = 0, bad = 0;
    ID3D11DeviceContext1 *context1 = NULL;
    HRESULT hr;

    hr = ID3D11DeviceContext_QueryInterface(context, &IID_ID3D11DeviceContext1, (void **)&context1);
    for (i = 0; SUCCEEDED(hr) && i < ARRAYSIZE(clears) * CLEAR_KINDS; i++)
    {
        const struct clear_format *format = &clears[i / CLEAR_KINDS].format;
        ID3D11Resource *resource = NULL, *copy = NULL;
        ID3D11UnorderedAccessView *uav = NULL;
        BYTE want[16], first[16] = {0};

        k = i % CLEAR_KINDS;
        /* Have no format and store the bits of the first component */
        if (k > CLEAR_BUFFER && format->format != DXGI_FORMAT_R32_FLOAT)
            continue;
        texel_size = pack_texel(format, clears[i / CLEAR_KINDS].want, want);
        if (k == CLEAR_3D)
            memset(want, 0, sizeof(want));
        if (SUCCEEDED(hr = create_cleared(device, k, format->format, texel_size, FALSE, &resource))
            && SUCCEEDED(hr = create_cleared(device, k, format->format, texel_size, TRUE, &copy)))
            hr = create_cleared_view(device, k, format->format, resource, &uav);
        for (round = 0; SUCCEEDED(hr) && round < 2; round++, checked++)
        {
            const D3D11_RECT *rects = !round ? NULL : k >= CLEAR_BUFFER ? ranges : areas;
            const UINT count = !round ? 0 : k >= CLEAR_BUFFER ? ARRAYSIZE(ranges) : ARRAYSIZE(areas);
            static const UINT zeros[4];

            ID3D11DeviceContext_ClearUnorderedAccessViewUint(context, uav, zeros);
            ID3D11DeviceContext1_ClearView(context1, (ID3D11View *)uav, clears[i / CLEAR_KINDS].color, rects, count);
            ID3D11DeviceContext_CopyResource(context, copy, resource);
            hr = count_wrong_texels(context, k, copy, rects, count, want, texel_size, &wrong, first);
            if (FAILED(hr) || !wrong)
                continue;
            bad++;
            printf(PREFIX "clear-view: format %u, %s, %u rectangles: ", format->format, clear_kinds[k], count);
            print_wrong_texels(wrong, first, want, texel_size);
        }
        if (FAILED(hr))
            printf(PREFIX "clear-view: format %u, %s\n", format->format, clear_kinds[k]);
        if (uav)
            ID3D11UnorderedAccessView_Release(uav);
        if (copy)
            ID3D11Resource_Release(copy);
        if (resource)
            ID3D11Resource_Release(resource);
    }
    if (FAILED(hr))
    {
        printf(PREFIX "clear-view: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    printf(PREFIX "clear-view: %u of %u checks wrong\n", bad, checked);
    printf(PREFIX "clear-view check %s\n", bad ? "FAILED" : "ok");
    ID3D11DeviceContext1_Release(context1);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

#define EARLY_SIZE 16

static int check_early_stores(ID3D11Device *device, ID3D11DeviceContext *context)
{
    /* The left half of the depth buffer is in front of the draw, so with a depth test no store happens there. Without a
       depth buffer DXMT drops the forced early tests, with one it stores with atomics */
    static const D3D11_VIEWPORT left = {0, 0, EARLY_SIZE / 2, EARLY_SIZE, 0.25f, 0.25f},
                                whole = {0, 0, EARLY_SIZE, EARLY_SIZE, 0.5f, 0.5f};
    static const UINT zeros[EARLY_SIZE * EARLY_SIZE];
    UINT samples, tested, x, y, i, k, bad = 0, checked = 0;
    ID3D11UnorderedAccessView *uavs[2];
    ID3D11Buffer *words, *word_copy;
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    HRESULT hr;

    if (SUCCEEDED(hr = ID3D11Device_CreateVertexShader(device, corners_vs_code, sizeof(corners_vs_code), NULL, &vs)))
        hr = ID3D11Device_CreatePixelShader(device, early_ps_code, sizeof(early_ps_code), NULL, &ps);
    for (i = 0; SUCCEEDED(hr) && i < 8; i++)
    {
        D3D11_TEXTURE2D_DESC desc = {EARLY_SIZE, EARLY_SIZE, 1, 1, DXGI_FORMAT_R32_UINT, {1, 0}, D3D11_USAGE_DEFAULT,
                                     D3D11_BIND_UNORDERED_ACCESS, 0, 0};
        const D3D11_SUBRESOURCE_DATA data = {zeros, EARLY_SIZE * sizeof(UINT), 0};
        ID3D11Texture2D *image, *image_copy, *target, *depth;
        D3D11_MAPPED_SUBRESOURCE maps[2];
        ID3D11RenderTargetView *rtv;
        ID3D11DepthStencilView *dsv;

        samples = 1 << (i / 2);
        tested = i % 2;
        if (FAILED(hr = create_uav(device, sizeof(zeros), 0, DXGI_FORMAT_R32_UINT, ARRAYSIZE(zeros), 0, &words, &uavs[1]))
            || FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, &data, &image))
            || FAILED(hr = ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)image, NULL, &uavs[0])))
            break;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &image_copy)))
            break;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.CPUAccessFlags = 0;
        desc.SampleDesc.Count = samples;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &target))
            || FAILED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target, NULL, &rtv)))
            break;
        desc.Format = DXGI_FORMAT_D32_FLOAT;
        desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &depth))
            || FAILED(hr = ID3D11Device_CreateDepthStencilView(device, (ID3D11Resource *)depth, NULL, &dsv)))
            break;
        ID3D11DeviceContext_ClearDepthStencilView(context, dsv, D3D11_CLEAR_DEPTH, 1, 0);
        ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
        ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(context, 1, &rtv, tested ? dsv : NULL, 1, 2, uavs,
                                                                      NULL);
        if (tested)
        {
            ID3D11DeviceContext_RSSetViewports(context, 1, &left);
            ID3D11DeviceContext_Draw(context, 3, 0);
        }
        ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);
        ID3D11DeviceContext_RSSetViewports(context, 1, &whole);
        ID3D11DeviceContext_Draw(context, 3, 0);
        ID3D11DeviceContext_ClearState(context);
        ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)image_copy, (ID3D11Resource *)image);
        if (FAILED(hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)image_copy, 0, D3D11_MAP_READ, 0, &maps[0]))
            || FAILED(hr = map_buffer(device, context, words, sizeof(zeros), &word_copy, &maps[1])))
            break;
        maps[1].RowPitch = EARLY_SIZE * sizeof(UINT);
        for (k = 0; k < 2; k++)
        {
            for (y = 0; y < EARLY_SIZE; y++)
            {
                for (x = 0; x < EARLY_SIZE; x++, checked++)
                {
                    const UINT got = ((const UINT *)((const char *)maps[k].pData + y * maps[k].RowPitch))[x];
                    const UINT want = tested && x < EARLY_SIZE / 2 ? 0 : y * EARLY_SIZE + x + 1;

                    if (got != want && !bad++)
                        printf(PREFIX "early-stores: %u samples, %s, %s, pixel %u, %u: %u, want %u\n", samples,
                               tested ? "depth test" : "no depth buffer", k ? "typed buffer" : "texture", x, y, got, want);
                }
            }
        }
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)image_copy, 0);
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)word_copy, 0);
        ID3D11DepthStencilView_Release(dsv);
        ID3D11RenderTargetView_Release(rtv);
        ID3D11UnorderedAccessView_Release(uavs[0]);
        ID3D11UnorderedAccessView_Release(uavs[1]);
        ID3D11Texture2D_Release(depth);
        ID3D11Texture2D_Release(target);
        ID3D11Texture2D_Release(image_copy);
        ID3D11Texture2D_Release(image);
        ID3D11Buffer_Release(word_copy);
        ID3D11Buffer_Release(words);
    }
    if (FAILED(hr))
    {
        printf(PREFIX "early-stores: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    printf(PREFIX "early-stores: %u of %u values wrong\n", bad, checked);
    printf(PREFIX "early-stores check %s\n", bad ? "FAILED" : "ok");
    ID3D11PixelShader_Release(ps);
    ID3D11VertexShader_Release(vs);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

#define ORDER_SIZE 256

static int check_uav_order(ID3D11Device *device, ID3D11DeviceContext *context)
{
    /* The first draw stores to the elements of the pixels half the target away, which are in other tiles. Each element
       has to keep what the second draw stored to it after that */
    static const UINT draws[2][4] = {{ORDER_SIZE / 2, 7}, {0, 8}};
    const D3D11_VIEWPORT viewport = {0, 0, ORDER_SIZE, ORDER_SIZE, 0.5f, 0.5f};
    const D3D11_BUFFER_DESC desc = {sizeof(draws[0]), D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    const D3D11_TEXTURE2D_DESC target_desc = {ORDER_SIZE, ORDER_SIZE, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                                              D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    const UINT size = ORDER_SIZE * ORDER_SIZE * sizeof(UINT);
    ID3D11Buffer *words = NULL, *copy = NULL, *constants[2] = {NULL};
    ID3D11UnorderedAccessView *uav = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    D3D11_MAPPED_SUBRESOURCE map = {0};
    ID3D11Texture2D *target = NULL;
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    UINT i, bad = 0;
    HRESULT hr;

    if (SUCCEEDED(hr = ID3D11Device_CreateVertexShader(device, corners_vs_code, sizeof(corners_vs_code), NULL, &vs))
        && SUCCEEDED(hr = ID3D11Device_CreatePixelShader(device, order_ps_code, sizeof(order_ps_code), NULL, &ps))
        && SUCCEEDED(hr = ID3D11Device_CreateTexture2D(device, &target_desc, NULL, &target))
        && SUCCEEDED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target, NULL, &rtv)))
        hr = create_uav(device, size, 0, DXGI_FORMAT_R32_UINT, ORDER_SIZE * ORDER_SIZE, 0, &words, &uav);
    for (i = 0; SUCCEEDED(hr) && i < 2; i++)
    {
        const D3D11_SUBRESOURCE_DATA data = {draws[i], 0, 0};

        hr = ID3D11Device_CreateBuffer(device, &desc, &data, &constants[i]);
    }
    if (SUCCEEDED(hr))
    {
        ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
        ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);
        ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
        ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(context, 1, &rtv, NULL, 1, 1, &uav, NULL);
        for (i = 0; i < 2; i++)
        {
            ID3D11DeviceContext_PSSetConstantBuffers(context, 0, 1, &constants[i]);
            ID3D11DeviceContext_Draw(context, 3, 0);
        }
        ID3D11DeviceContext_ClearState(context);
        hr = map_buffer(device, context, words, size, &copy, &map);
    }
    if (FAILED(hr))
    {
        printf(PREFIX "uav-order: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    for (i = 0; i < ORDER_SIZE * ORDER_SIZE; i++)
        bad += ((const UINT *)map.pData)[i] != draws[1][1];
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)copy, 0);
    printf(PREFIX "uav-order: %u of %u elements without the second draw's store\n", bad, ORDER_SIZE * ORDER_SIZE);
    printf(PREFIX "uav-order check %s\n", bad ? "FAILED" : "ok");
    ID3D11Buffer_Release(constants[0]);
    ID3D11Buffer_Release(constants[1]);
    ID3D11Buffer_Release(copy);
    ID3D11UnorderedAccessView_Release(uav);
    ID3D11Buffer_Release(words);
    ID3D11RenderTargetView_Release(rtv);
    ID3D11Texture2D_Release(target);
    ID3D11PixelShader_Release(ps);
    ID3D11VertexShader_Release(vs);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

#define LISTS_SIZE 512
#define LISTS_PIXELS (LISTS_SIZE * LISTS_SIZE)

static int check_pass_sharing(ID3D11Device *device, ID3D11DeviceContext *context)
{
    /* Two draws put a node into the list of each pixel. They cannot meet, so they should share a render pass. The GPU
       then does both draws in the first tiles before it comes to the last ones, and nodes of the second draw are in
       slots before some of the first. With a pass for each draw all nodes of the first come first */
    static const UINT constants_data[3][4] = {{LISTS_SIZE}, {1}, {2}}, counts[2] = {0, 0};
    const D3D11_VIEWPORT viewport = {0, 0, LISTS_SIZE, LISTS_SIZE, 0.5f, 0.5f};
    const D3D11_BUFFER_DESC desc = {sizeof(constants_data[0]), D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    const D3D11_TEXTURE2D_DESC target_desc = {LISTS_SIZE, LISTS_SIZE, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
                                              D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    const UINT sizes[2] = {LISTS_PIXELS * 4, 2 * LISTS_PIXELS * 8};
    ID3D11Buffer *buffers[2] = {NULL}, *copies[2] = {NULL}, *constants[3] = {NULL};
    ID3D11UnorderedAccessView *uavs[2] = {NULL};
    D3D11_MAPPED_SUBRESOURCE maps[2] = {{0}};
    ID3D11RenderTargetView *rtv = NULL;
    ID3D11Texture2D *target = NULL;
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    UINT i, early = 0, bad = 0;
    const UINT *heads;
    const struct
    {
        UINT number, next;
    } *nodes;
    HRESULT hr;

    if (SUCCEEDED(hr = ID3D11Device_CreateVertexShader(device, corners_vs_code, sizeof(corners_vs_code), NULL, &vs))
        && SUCCEEDED(hr = ID3D11Device_CreatePixelShader(device, lists_ps_code, sizeof(lists_ps_code), NULL, &ps))
        && SUCCEEDED(hr = ID3D11Device_CreateTexture2D(device, &target_desc, NULL, &target))
        && SUCCEEDED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target, NULL, &rtv))
        && SUCCEEDED(hr = create_uav(device, sizes[0], 0, DXGI_FORMAT_R32_TYPELESS, LISTS_PIXELS,
                                     D3D11_BUFFER_UAV_FLAG_RAW, &buffers[0], &uavs[0])))
        hr = create_uav(device, sizes[1], 8, DXGI_FORMAT_UNKNOWN, 2 * LISTS_PIXELS, D3D11_BUFFER_UAV_FLAG_COUNTER,
                        &buffers[1], &uavs[1]);
    for (i = 0; SUCCEEDED(hr) && i < ARRAYSIZE(constants); i++)
    {
        const D3D11_SUBRESOURCE_DATA data = {constants_data[i], 0, 0};

        hr = ID3D11Device_CreateBuffer(device, &desc, &data, &constants[i]);
    }
    if (SUCCEEDED(hr))
    {
        ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
        ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);
        ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
        ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(context, 1, &rtv, NULL, 1, 2, uavs, counts);
        ID3D11DeviceContext_PSSetConstantBuffers(context, 0, 1, &constants[0]);
        for (i = 1; i < ARRAYSIZE(constants); i++)
        {
            ID3D11DeviceContext_PSSetConstantBuffers(context, 1, 1, &constants[i]);
            ID3D11DeviceContext_Draw(context, 3, 0);
        }
        ID3D11DeviceContext_ClearState(context);
    }
    for (i = 0; SUCCEEDED(hr) && i < 2; i++)
        hr = map_buffer(device, context, buffers[i], sizes[i], &copies[i], &maps[i]);
    if (FAILED(hr))
    {
        printf(PREFIX "pass-sharing: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    heads = maps[0].pData;
    nodes = maps[1].pData;
    for (i = 0; i < LISTS_PIXELS; i++)
    {
        const UINT head = heads[i], next = head < 2 * LISTS_PIXELS ? nodes[head].next : ~0u;

        early += nodes[i].number == 2;
        bad += next >= 2 * LISTS_PIXELS || nodes[head].number != 2 || nodes[next].number != 1;
    }
    for (i = 0; i < 2; i++)
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)copies[i], 0);
    printf(PREFIX "pass-sharing: %u of %u lists wrong, %u nodes of the second draw before the last of the first\n", bad,
           LISTS_PIXELS, early);
    printf(PREFIX "pass-sharing check %s\n", bad || !early ? "FAILED" : "ok");
    for (i = 0; i < ARRAYSIZE(constants); i++)
        ID3D11Buffer_Release(constants[i]);
    for (i = 0; i < 2; i++)
    {
        ID3D11Buffer_Release(copies[i]);
        ID3D11UnorderedAccessView_Release(uavs[i]);
        ID3D11Buffer_Release(buffers[i]);
    }
    ID3D11RenderTargetView_Release(rtv);
    ID3D11Texture2D_Release(target);
    ID3D11PixelShader_Release(ps);
    ID3D11VertexShader_Release(vs);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad || !early;
}

#define LOCK_SIZE 16
#define LOCK_PIXELS (LOCK_SIZE * LOCK_SIZE)

#define SPIN_SIZE 128
/* A lock for each 32 runs of the shader: 8x4 pixels, or 4x2 at 4 samples. With one for 64x1 pixels the runs of several
   SIMD groups wait for each other, and some do not get it in time in a shader without a discard either */
#define SPIN_LOCKS(samples) ((samples) * SPIN_SIZE * SPIN_SIZE / 32)
#define SPIN_WORDS (3 + SPIN_LOCKS(4))
/* More can restart the GPU where the release of the lock is left behind the loop */
#define SPIN_TURNS 4096
#define SPIN_DRAWS 8

/* Draws over a target of its own */
static HRESULT draw_samples(ID3D11Device *device, ID3D11DeviceContext *context, const DWORD *code, SIZE_T code_size,
                            UINT size, UINT samples, UINT mask, ID3D11UnorderedAccessView *uav)
{
    const D3D11_TEXTURE2D_DESC desc = {size, size, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {samples, 0}, D3D11_USAGE_DEFAULT,
                                       D3D11_BIND_RENDER_TARGET, 0, 0};
    const D3D11_VIEWPORT viewport = {0, 0, size, size, 0.5f, 0.5f};
    ID3D11RenderTargetView *rtv;
    ID3D11Texture2D *target;
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    HRESULT hr;

    if (FAILED(hr = ID3D11Device_CreateVertexShader(device, corners_vs_code, sizeof(corners_vs_code), NULL, &vs))
        || FAILED(hr = ID3D11Device_CreatePixelShader(device, code, code_size, NULL, &ps))
        || FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &target))
        || FAILED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target, NULL, &rtv)))
        return hr;
    ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);
    ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
    ID3D11DeviceContext_OMSetBlendState(context, NULL, NULL, mask);
    ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(context, 1, &rtv, NULL, 1, 1, &uav, NULL);
    ID3D11DeviceContext_Draw(context, 3, 0);
    ID3D11DeviceContext_ClearState(context);
    ID3D11RenderTargetView_Release(rtv);
    ID3D11Texture2D_Release(target);
    ID3D11PixelShader_Release(ps);
    ID3D11VertexShader_Release(vs);
    return S_OK;
}

/* Draws with spin_ps_code and counts the draws in which not each run for a pixel that is drawn got the lock. At 4
   samples there is one for each of them, as in check_discard_lock */
static HRESULT count_locks(ID3D11Device *device, ID3D11DeviceContext *context, UINT *bad)
{
    /* None, every other pixel, every other quad and every other block of 32 columns */
    static const UINT columns[SPIN_DRAWS / 2] = {0, 1, 2, 32};
    ID3D11UnorderedAccessView *uav;
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11Buffer *words, *copy, *constants;
    HRESULT hr;
    UINT i, k, most[2] = {0, 0};

    if (FAILED(hr = create_buffer(device, 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, &constants)))
        return hr;
    for (i = 0; i < SPIN_DRAWS; i++)
    {
        const UINT discarded = columns[i % ARRAYSIZE(columns)], samples = i < ARRAYSIZE(columns) ? 1 : 4;
        const UINT draw[4] = {SPIN_SIZE, discarded, SPIN_TURNS, samples == 1 ? 4 : 2};
        const UINT want = samples * SPIN_SIZE * SPIN_SIZE / (discarded ? 2 : 1);
        const UINT *got;
        UINT held = 0;

        ID3D11DeviceContext_UpdateSubresource(context, (ID3D11Resource *)constants, 0, NULL, draw, 0, 0);
        ID3D11DeviceContext_PSSetConstantBuffers(context, 0, 1, &constants);
        if (FAILED(hr = create_uav(device, SPIN_WORDS * 4, 4, DXGI_FORMAT_UNKNOWN, SPIN_WORDS, 0, &words, &uav))
            || FAILED(hr = draw_samples(device, context, spin_ps_code, sizeof(spin_ps_code), SPIN_SIZE, samples, ~0u, uav))
            || FAILED(hr = map_buffer(device, context, words, SPIN_WORDS * 4, &copy, &map)))
            return hr;
        got = map.pData;
        most[samples != 1] = max(most[samples != 1], got[2] + 1);
        if (got[0] != want || got[1] != want)
        {
            (*bad)++;
            for (k = 0; k < SPIN_LOCKS(samples); k++)
                held += got[3 + k] != 0;
            printf(PREFIX "discard-lock: %u samples, columns %u discarded: %u locks for %u runs, want %u, in %u turns at"
                          " most, %u gave up, %u of %u locks not free after the draw\n", samples, discarded, got[1],
                   got[0], want, got[2] + 1, got[0] - got[1], held, SPIN_LOCKS(samples));
        }
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)copy, 0);
        ID3D11Buffer_Release(copy);
        ID3D11UnorderedAccessView_Release(uav);
        ID3D11Buffer_Release(words);
    }
    printf(PREFIX "discard-lock: a lock took %u turns at most at 1 sample and %u at 4, of %u\n", most[0], most[1],
           SPIN_TURNS);
    ID3D11Buffer_Release(constants);
    return S_OK;
}

static int check_discard_lock(ID3D11Device *device, ID3D11DeviceContext *context)
{
    /* In a shader with a lock DXMT writes for each sample that the mask has, not once per pixel */
    static const struct
    {
        UINT samples, mask, writes;
    } rows[] = {{1, ~0u, 1}, {4, ~0u, 4}, {4, 0x6, 2}};
    const UINT count = 2 * LOCK_PIXELS + LOCK_SIZE / 4;
    UINT row, i, bad = 0;
    HRESULT hr = S_OK;

    for (row = 0; row < ARRAYSIZE(rows); row++)
    {
        UINT before = 0, kept = 0, lost = 0;
        ID3D11UnorderedAccessView *uav;
        D3D11_MAPPED_SUBRESOURCE map;
        ID3D11Buffer *words, *copy;

        if (FAILED(hr = create_uav(device, count * sizeof(UINT), 4, DXGI_FORMAT_UNKNOWN, count, 0, &words, &uav))
            || FAILED(hr = draw_samples(device, context, lock_ps_code, sizeof(lock_ps_code), LOCK_SIZE, rows[row].samples,
                                        rows[row].mask, uav))
            || FAILED(hr = map_buffer(device, context, words, count * sizeof(UINT), &copy, &map)))
            break;
        for (i = 0; i < LOCK_PIXELS; i++)
        {
            const UINT *pixel = (const UINT *)map.pData + i;

            before += pixel[0] != rows[row].writes;
            if (i & 1)
                kept += pixel[LOCK_PIXELS] != 0;
            else
                lost += pixel[LOCK_PIXELS] != rows[row].writes;
        }
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)copy, 0);
        if (before || kept || lost)
        {
            bad++;
            printf(PREFIX "discard-lock: %u samples, mask %#x: %u pixels with wrong writes before the discard, %u"
                          " discarded ones wrote behind it, %u drawn ones with wrong writes there\n", rows[row].samples,
                   rows[row].mask, before, kept, lost);
        }
        ID3D11UnorderedAccessView_Release(uav);
        ID3D11Buffer_Release(copy);
        ID3D11Buffer_Release(words);
    }
    if (SUCCEEDED(hr))
        hr = count_locks(device, context, &bad);
    if (FAILED(hr))
    {
        printf(PREFIX "discard-lock: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    printf(PREFIX "discard-lock: %u of %u draws wrong\n", bad, (UINT)ARRAYSIZE(rows) + SPIN_DRAWS);
    printf(PREFIX "discard-lock check %s\n", bad ? "FAILED" : "ok");
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

/* The shaders of resolve-samples: a triangle over the whole target, and other values in the odd samples than in the even
   ones, so that the pixel shader runs for each sample
   float4 vs(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3 : -1, id == 2 ? 3 : -1, 0.7, 1); }
   struct Out { float4 a : SV_Target0; float4 b : SV_Target1; uint4 c : SV_Target2; float depth : SV_Depth; };
   Out ps(float4 p : SV_Position, uint sample_index : SV_SampleIndex) {
     bool odd = sample_index % 2 != 0;
     float2 u = (odd ? float2(p.y, 0) : float2(0, p.x)) / 80;
     Out o;
     o.a = float4(u.x, u.y, u.x * 0.5, u.y * 0.5) * 0.2;
     o.b = float4(u.y, u.x, u.y, u.x) * 0.2;
     o.c = uint4(u.x * 9000, u.y * 7000, u.x * 5000, u.y * 8000);
     o.depth = odd ? 0.6 : 0.2;
     return o;
   }
*/
static const DWORD resolve_vs_code[] = {
    0x43425844, 0x70c00ba1, 0xa09ac857, 0xb6040d60, 0xbad9450e, 0x00000001, 0x0000016c, 0x00000003,
    0x0000002c, 0x00000060, 0x00000094, 0x4e475349, 0x0000002c, 0x00000001, 0x00000008, 0x00000020,
    0x00000000, 0x00000006, 0x00000001, 0x00000000, 0x00000101, 0x565f5653, 0x65747265, 0x00444978,
    0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000001, 0x00000003,
    0x00000000, 0x0000000f, 0x505f5653, 0x7469736f, 0x006e6f69, 0x58454853, 0x000000d0, 0x00010050,
    0x00000034, 0x0100086a, 0x04000060, 0x00101012, 0x00000000, 0x00000006, 0x04000067, 0x001020f2,
    0x00000000, 0x00000001, 0x02000068, 0x00000001, 0x0a000020, 0x00100032, 0x00000000, 0x00101006,
    0x00000000, 0x00004002, 0x00000001, 0x00000002, 0x00000000, 0x00000000, 0x0f000037, 0x00100032,
    0x00000000, 0x00100046, 0x00000000, 0x00004002, 0x00000003, 0x00000003, 0x00000000, 0x00000000,
    0x00004002, 0xffffffff, 0xffffffff, 0x00000000, 0x00000000, 0x0500002b, 0x00102032, 0x00000000,
    0x00100046, 0x00000000, 0x08000036, 0x001020c2, 0x00000000, 0x00004002, 0x00000000, 0x00000000,
    0x3f333333, 0x3f800000, 0x0100003e,
};

static const DWORD resolve_ps_code[] = {
    0x43425844, 0xee058bfe, 0xaf559062, 0x115eda48, 0xdb724d12, 0x00000001, 0x000002cc, 0x00000003,
    0x0000002c, 0x00000088, 0x0000010c, 0x4e475349, 0x00000054, 0x00000002, 0x00000008, 0x00000038,
    0x00000000, 0x00000001, 0x00000003, 0x00000000, 0x0000030f, 0x00000044, 0x00000000, 0x0000000a,
    0x00000001, 0x00000001, 0x00000101, 0x505f5653, 0x7469736f, 0x006e6f69, 0x535f5653, 0x6c706d61,
    0x646e4965, 0xab007865, 0x4e47534f, 0x0000007c, 0x00000004, 0x00000008, 0x00000068, 0x00000000,
    0x00000000, 0x00000003, 0x00000000, 0x0000000f, 0x00000068, 0x00000001, 0x00000000, 0x00000003,
    0x00000001, 0x0000000f, 0x00000068, 0x00000002, 0x00000000, 0x00000001, 0x00000002, 0x0000000f,
    0x00000072, 0x00000000, 0x00000000, 0x00000003, 0xffffffff, 0x00000e01, 0x545f5653, 0x65677261,
    0x56530074, 0x7065445f, 0xab006874, 0x58454853, 0x000001b8, 0x00000050, 0x0000006e, 0x0100086a,
    0x04002064, 0x00101032, 0x00000000, 0x00000001, 0x04000863, 0x00101012, 0x00000001, 0x0000000a,
    0x03000065, 0x001020f2, 0x00000000, 0x03000065, 0x001020f2, 0x00000001, 0x03000065, 0x001020f2,
    0x00000002, 0x02000065, 0x0000c001, 0x02000068, 0x00000003, 0x05000036, 0x00100052, 0x00000000,
    0x00101556, 0x00000000, 0x08000036, 0x001000a2, 0x00000000, 0x00004002, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x08000036, 0x00100052, 0x00000001, 0x00004002, 0x00000000, 0x00000000,
    0x00000000, 0x00000000, 0x05000036, 0x001000a2, 0x00000001, 0x00101006, 0x00000000, 0x07000001,
    0x00100012, 0x00000002, 0x0010100a, 0x00000001, 0x00004001, 0x00000001, 0x09000037, 0x001000f2,
    0x00000000, 0x00100006, 0x00000002, 0x00100e46, 0x00000000, 0x00100e46, 0x00000001, 0x08000037,
    0x0000c001, 0x0010000a, 0x00000002, 0x00004001, 0x3f19999a, 0x00004001, 0x3e4ccccd, 0x0a000038,
    0x001000f2, 0x00000001, 0x00100ee6, 0x00000000, 0x00004002, 0x3b23d70b, 0x3b23d70b, 0x3aa3d70b,
    0x3aa3d70b, 0x0a000038, 0x001000f2, 0x00000000, 0x00100e46, 0x00000000, 0x00004002, 0x42e10000,
    0x42af0000, 0x427a0000, 0x42c80000, 0x0500001c, 0x001020f2, 0x00000002, 0x00100e46, 0x00000000,
    0x05000036, 0x001020f2, 0x00000000, 0x00100e46, 0x00000001, 0x05000036, 0x001020f2, 0x00000001,
    0x00100116, 0x00000001, 0x0100003e,
};

/* The targets end within a tile and within a block of 4x4 pixels */
#define RESOLVE_WIDTH 74
#define RESOLVE_HEIGHT 63
#define RESOLVE_BYTES (RESOLVE_WIDTH * 8)
#define RESOLVE_ROUNDS 8000
#define RESOLVE_MS 2500

static int check_resolve_samples(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const DXGI_FORMAT formats[3] = {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R8G8B8A8_UNORM,
                                           DXGI_FORMAT_R32G32B32A32_UINT};
    static const float clears[3][4] = {{0.05f, 0.08f, 0.1f, 0.06f}, {0.05f, 0.08f, 0.1f, 0.06f}, {6000, 7000, 8000, 9000}};
    static const D3D11_RECT rects[4] = {{0, 0, 24, 21}, {24, 0, 74, 21}, {0, 21, 24, 63}, {24, 21, 74, 63}};
    static char texels[3][RESOLVE_HEIGHT][RESOLVE_BYTES];
    const D3D11_VIEWPORT viewport = {0, 0, RESOLVE_WIDTH, RESOLVE_HEIGHT, 0, 1};
    const D3D11_RASTERIZER_DESC raster_desc = {.FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE,
                                               .DepthClipEnable = TRUE, .ScissorEnable = TRUE, .MultisampleEnable = TRUE};
    const D3D11_DEPTH_STENCIL_DESC depth_desc = {.DepthEnable = TRUE, .DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL,
                                                 .DepthFunc = D3D11_COMPARISON_ALWAYS};
    D3D11_TEXTURE2D_DESC desc = {RESOLVE_WIDTH, RESOLVE_HEIGHT, 1, 1, DXGI_FORMAT_D16_UNORM, {8, 0}, D3D11_USAGE_DEFAULT,
                                 D3D11_BIND_DEPTH_STENCIL, 0, 0};
    ID3D11Texture2D *targets[3] = {NULL}, *resolved[3] = {NULL}, *depth = NULL, *staging = NULL;
    ID3D11DepthStencilState *depth_state = NULL;
    ID3D11RenderTargetView *rtvs[3] = {NULL};
    ID3D11RasterizerState *raster = NULL;
    ID3D11DepthStencilView *dsv = NULL;
    D3D11_BLEND_DESC blend_desc = {0};
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11VertexShader *vs = NULL;
    ID3D11BlendState *blend = NULL;
    ID3D11PixelShader *ps = NULL;
    UINT i, y, round = 0, bad = 0;
    BOOL known = FALSE, empty = FALSE;
    ULONGLONG start;
    HRESULT hr;

    /* The integer target cannot blend, so its last draw counts */
    blend_desc.IndependentBlendEnable = TRUE;
    for (i = 0; i < 3; i++)
    {
        const D3D11_RENDER_TARGET_BLEND_DESC add = {i < 2, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD,
                                                    D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, 0xf};

        blend_desc.RenderTarget[i] = add;
    }
    if (SUCCEEDED(hr = ID3D11Device_CreateVertexShader(device, resolve_vs_code, sizeof(resolve_vs_code), NULL, &vs))
        && SUCCEEDED(hr = ID3D11Device_CreatePixelShader(device, resolve_ps_code, sizeof(resolve_ps_code), NULL, &ps))
        && SUCCEEDED(hr = ID3D11Device_CreateBlendState(device, &blend_desc, &blend))
        && SUCCEEDED(hr = ID3D11Device_CreateRasterizerState(device, &raster_desc, &raster))
        && SUCCEEDED(hr = ID3D11Device_CreateDepthStencilState(device, &depth_desc, &depth_state))
        && SUCCEEDED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &depth)))
        hr = ID3D11Device_CreateDepthStencilView(device, (ID3D11Resource *)depth, NULL, &dsv);
    for (i = 0; SUCCEEDED(hr) && i < 3; i++)
    {
        desc.Format = formats[i];
        desc.SampleDesc.Count = 8;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &targets[i]))
            || FAILED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)targets[i], NULL, &rtvs[i])))
            break;
        /* The last one takes the first target again */
        desc.Format = formats[i % 2];
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &resolved[i]);
    }
    if (SUCCEEDED(hr))
    {
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &staging);
    }
    if (SUCCEEDED(hr))
    {
        ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
        ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);
        ID3D11DeviceContext_OMSetBlendState(context, blend, NULL, ~0u);
        ID3D11DeviceContext_OMSetDepthStencilState(context, depth_state, 0);
        ID3D11DeviceContext_RSSetState(context, raster);
        ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
        ID3D11DeviceContext_OMSetRenderTargets(context, 3, rtvs, dsv);
    }
    for (start = GetTickCount64(); SUCCEEDED(hr) && round < RESOLVE_ROUNDS
         && (round < 2 || GetTickCount64() - start < RESOLVE_MS); round++)
    {
        for (i = 0; i < 3; i++)
            ID3D11DeviceContext_ClearRenderTargetView(context, rtvs[i], clears[i]);
        ID3D11DeviceContext_ClearDepthStencilView(context, dsv, D3D11_CLEAR_DEPTH, 0.3f, 0);
        /* So that the draws' pass loads the targets, not clears them */
        ID3D11DeviceContext_Flush(context);
        for (i = 0; i < 8; i++)
        {
            ID3D11DeviceContext_RSSetScissorRects(context, 1, &rects[i / 2]);
            ID3D11DeviceContext_Draw(context, 3, 0);
        }
        for (i = 0; i < 3; i++)
            ID3D11DeviceContext_ResolveSubresource(context, (ID3D11Resource *)resolved[i], 0,
                                                   (ID3D11Resource *)targets[i % 2], 0, formats[i % 2]);
        ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)resolved[2]);
        if (FAILED(hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map)))
            break;
        for (y = 0; y < RESOLVE_HEIGHT; y++)
            memcpy(texels[round % 2][y], (const char *)map.pData + y * map.RowPitch, RESOLVE_BYTES);
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
        /* What two rounds in a row have is right */
        if (!known && round && !memcmp(texels[0], texels[1], sizeof(texels[0])))
        {
            known = TRUE;
            memcpy(texels[2], texels[0], sizeof(texels[2]));
            /* The draws add a gradient to the clear, so no two corners are the same */
            empty = !memcmp(texels[2][0], &texels[2][RESOLVE_HEIGHT - 1][RESOLVE_BYTES - 8], 8);
        }
        if (!known || !memcmp(texels[round % 2], texels[2], sizeof(texels[2])))
            continue;
        for (i = 0; !bad && i < RESOLVE_WIDTH * RESOLVE_HEIGHT; i++)
        {
            y = i / RESOLVE_WIDTH;
            if (memcmp(&texels[round % 2][y][i % RESOLVE_WIDTH * 8], &texels[2][y][i % RESOLVE_WIDTH * 8], 8))
                break;
        }
        if (!bad++)
            printf(PREFIX "resolve-samples: round %u differs, first at %u, %u, after %u ms\n", round, i % RESOLVE_WIDTH,
                   i / RESOLVE_WIDTH, (UINT)(GetTickCount64() - start));
    }
    if (FAILED(hr))
    {
        printf(PREFIX "resolve-samples: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    printf(PREFIX "resolve-samples: %u of %u rounds differ%s%s\n", bad, round, known ? "" : ", no two are the same",
           empty ? ", the draws left nothing" : "");
    bad += !known || empty;
    printf(PREFIX "resolve-samples check %s\n", bad ? "FAILED" : "ok");
    ID3D11DeviceContext_ClearState(context);
    for (i = 0; i < 3; i++)
    {
        ID3D11Texture2D_Release(resolved[i]);
        ID3D11RenderTargetView_Release(rtvs[i]);
        ID3D11Texture2D_Release(targets[i]);
    }
    ID3D11Texture2D_Release(staging);
    ID3D11DepthStencilView_Release(dsv);
    ID3D11Texture2D_Release(depth);
    ID3D11DepthStencilState_Release(depth_state);
    ID3D11RasterizerState_Release(raster);
    ID3D11BlendState_Release(blend);
    ID3D11PixelShader_Release(ps);
    ID3D11VertexShader_Release(vs);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

/* The shaders of resolve-read and resolve-clear: a triangle over the whole target; the texel of the opposite pixel plus
   0.25; 0.5; and a compute shader that is slow and writes a corner of a texture. From this source, with Microsoft's
   compiler:

   float4 vs(uint id : SV_VertexID) : SV_Position { return float4(id == 2 ? 3 : -1, id == 1 ? 3 : -1, 0.7, 1); }
   Texture2D<float4> before : register(t0);
   float4 ps_read(float4 p : SV_Position) : SV_Target { return before.Load(int3(2047 - int2(p.xy), 0)) + 0.25; }
   float4 ps_half() : SV_Target { return 0.5; }
   RWTexture2D<float> into : register(u0);
   [numthreads(8, 8, 1)] void cs_slow(uint3 id : SV_DispatchThreadID) {
     float value = id.x * 0.01 + id.y * 0.02;
     [loop] for (uint i = 0; i < 400000; i++) value = frac(value * 1.37 + 0.11);
     into[id.xy] = value;
   } */
static const DWORD destination_vs_code[] = {
    0x43425844, 0x2a2d6293, 0xe8a4d994, 0x125951c9, 0xca43e39c, 0x00000001, 0x0000016c, 0x00000003,
    0x0000002c, 0x00000060, 0x00000094, 0x4e475349, 0x0000002c, 0x00000001, 0x00000008, 0x00000020,
    0x00000000, 0x00000006, 0x00000001, 0x00000000, 0x00000101, 0x565f5653, 0x65747265, 0x00444978,
    0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000001, 0x00000003,
    0x00000000, 0x0000000f, 0x505f5653, 0x7469736f, 0x006e6f69, 0x58454853, 0x000000d0, 0x00010050,
    0x00000034, 0x0100086a, 0x04000060, 0x00101012, 0x00000000, 0x00000006, 0x04000067, 0x001020f2,
    0x00000000, 0x00000001, 0x02000068, 0x00000001, 0x0a000020, 0x00100032, 0x00000000, 0x00101006,
    0x00000000, 0x00004002, 0x00000002, 0x00000001, 0x00000000, 0x00000000, 0x0f000037, 0x00100032,
    0x00000000, 0x00100046, 0x00000000, 0x00004002, 0x00000003, 0x00000003, 0x00000000, 0x00000000,
    0x00004002, 0xffffffff, 0xffffffff, 0x00000000, 0x00000000, 0x0500002b, 0x00102032, 0x00000000,
    0x00100046, 0x00000000, 0x08000036, 0x001020c2, 0x00000000, 0x00004002, 0x00000000, 0x00000000,
    0x3f333333, 0x3f800000, 0x0100003e,
};
static const DWORD destination_read_ps_code[] = {
    0x43425844, 0xe34ea80c, 0x1efe7d71, 0x7ba54ced, 0x16486b0b, 0x00000001, 0x0000018c, 0x00000003,
    0x0000002c, 0x00000060, 0x00000094, 0x4e475349, 0x0000002c, 0x00000001, 0x00000008, 0x00000020,
    0x00000000, 0x00000001, 0x00000003, 0x00000000, 0x0000030f, 0x505f5653, 0x7469736f, 0x006e6f69,
    0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000000, 0x00000003,
    0x00000000, 0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x58454853, 0x000000f0, 0x00000050,
    0x0000003c, 0x0100086a, 0x04001858, 0x00107000, 0x00000000, 0x00005555, 0x04002064, 0x00101032,
    0x00000000, 0x00000001, 0x03000065, 0x001020f2, 0x00000000, 0x02000068, 0x00000001, 0x0500001b,
    0x00100032, 0x00000000, 0x00101046, 0x00000000, 0x0b00001e, 0x00100032, 0x00000000, 0x80100046,
    0x00000041, 0x00000000, 0x00004002, 0x000007ff, 0x000007ff, 0x00000000, 0x00000000, 0x08000036,
    0x001000c2, 0x00000000, 0x00004002, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x8900002d,
    0x800000c2, 0x00155543, 0x001000f2, 0x00000000, 0x00100e46, 0x00000000, 0x00107e46, 0x00000000,
    0x0a000000, 0x001020f2, 0x00000000, 0x00100e46, 0x00000000, 0x00004002, 0x3e800000, 0x3e800000,
    0x3e800000, 0x3e800000, 0x0100003e,
};
static const DWORD destination_half_ps_code[] = {
    0x43425844, 0xd2059d44, 0x39d51f64, 0x62c10834, 0x4ed43de8, 0x00000001, 0x000000b4, 0x00000003,
    0x0000002c, 0x0000003c, 0x00000070, 0x4e475349, 0x00000008, 0x00000000, 0x00000008, 0x4e47534f,
    0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000000, 0x00000003, 0x00000000,
    0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x58454853, 0x0000003c, 0x00000050, 0x0000000f,
    0x0100086a, 0x03000065, 0x001020f2, 0x00000000, 0x08000036, 0x001020f2, 0x00000000, 0x00004002,
    0x3f000000, 0x3f000000, 0x3f000000, 0x3f000000, 0x0100003e,
};
static const DWORD destination_slow_cs_code[] = {
    0x43425844, 0x3fc77b7c, 0x8d45d545, 0x1fbf6dd0, 0x53d981ed, 0x00000001, 0x000001ac, 0x00000003,
    0x0000002c, 0x0000003c, 0x0000004c, 0x4e475349, 0x00000008, 0x00000000, 0x00000008, 0x4e47534f,
    0x00000008, 0x00000000, 0x00000008, 0x58454853, 0x00000158, 0x00050050, 0x00000056, 0x0100086a,
    0x0400189c, 0x0011e000, 0x00000000, 0x00005555, 0x0200005f, 0x00020032, 0x02000068, 0x00000001,
    0x0400009b, 0x00000008, 0x00000008, 0x00000001, 0x04000056, 0x00100032, 0x00000000, 0x00020046,
    0x0a000038, 0x00100032, 0x00000000, 0x00100046, 0x00000000, 0x00004002, 0x3c23d70a, 0x3ca3d70a,
    0x00000000, 0x00000000, 0x07000000, 0x00100012, 0x00000000, 0x0010001a, 0x00000000, 0x0010000a,
    0x00000000, 0x05000036, 0x00100022, 0x00000000, 0x0010000a, 0x00000000, 0x05000036, 0x00100042,
    0x00000000, 0x00004001, 0x00000000, 0x01000030, 0x07000050, 0x00100082, 0x00000000, 0x0010002a,
    0x00000000, 0x00004001, 0x00061a80, 0x03040003, 0x0010003a, 0x00000000, 0x09000032, 0x00100082,
    0x00000000, 0x0010001a, 0x00000000, 0x00004001, 0x3faf5c29, 0x00004001, 0x3de147ae, 0x0500001a,
    0x00100022, 0x00000000, 0x0010003a, 0x00000000, 0x0700001e, 0x00100042, 0x00000000, 0x0010002a,
    0x00000000, 0x00004001, 0x00000001, 0x01000016, 0x060000a4, 0x0011e0f2, 0x00000000, 0x00020546,
    0x00100556, 0x00000000, 0x0100003e,
};

#define DESTINATION_SIZE 2048
#define DESTINATION_ROUNDS 3

/* Draws 0.5 to a target of 4 and of 8 samples and resolves it into a texture. For resolve-read the draw reads that texture,
   without and with another pass of the same target behind it, for resolve-clear the texture is cleared in between. */
static int resolve_destination(ID3D11Device *device, ID3D11DeviceContext *context, const char *name, BOOL clear)
{
    static const float quarter[4] = {0.25f, 0.25f, 0.25f, 0.25f}, other[4] = {0.75f, 0.75f, 0.75f, 0.75f}, zero[4];
    const D3D11_VIEWPORT viewport = {0, 0, DESTINATION_SIZE, DESTINATION_SIZE, 0, 1}, corner = {0, 0, 8, 8, 0, 1};
    const DXGI_FORMAT format = DXGI_FORMAT_R16_FLOAT;
    D3D11_TEXTURE2D_DESC desc = {DESTINATION_SIZE, DESTINATION_SIZE, 1, 1, format, {1, 0}, D3D11_USAGE_DEFAULT,
                                 D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0, 0};
    /* Textures of one sample, the first one to resolve to, and the targets */
    ID3D11Texture2D *textures[3] = {NULL}, *targets[2] = {NULL}, *staging = NULL;
    ID3D11RenderTargetView *texture_rtv = NULL, *rtvs[2] = {NULL};
    ID3D11UnorderedAccessView *uav = NULL, *no_uav = NULL;
    ID3D11ShaderResourceView *srv = NULL, *no_srv = NULL;
    ID3D11PixelShader *read = NULL, *half = NULL;
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11ComputeShader *cs = NULL;
    ID3D11VertexShader *vs = NULL;
    UINT form, round, i, x, y, bad = 0;
    HRESULT hr;

    if (SUCCEEDED(hr = ID3D11Device_CreateVertexShader(device, destination_vs_code, sizeof(destination_vs_code), NULL, &vs))
        && SUCCEEDED(hr = ID3D11Device_CreatePixelShader(device, destination_read_ps_code, sizeof(destination_read_ps_code),
                                                         NULL, &read))
        && SUCCEEDED(hr = ID3D11Device_CreatePixelShader(device, destination_half_ps_code, sizeof(destination_half_ps_code),
                                                         NULL, &half))
        && SUCCEEDED(hr = ID3D11Device_CreateComputeShader(device, destination_slow_cs_code, sizeof(destination_slow_cs_code),
                                                           NULL, &cs))
        && SUCCEEDED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &textures[0]))
        && SUCCEEDED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &textures[1]))
        && SUCCEEDED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &textures[2]))
        && SUCCEEDED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)textures[0], NULL, &texture_rtv))
        && SUCCEEDED(hr = ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)textures[0], NULL, &srv)))
        hr = ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)textures[0], NULL, &uav);
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    for (i = 0; SUCCEEDED(hr) && i < 2; i++)
    {
        desc.SampleDesc.Count = i ? 8 : 4;
        if (SUCCEEDED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &targets[i])))
            hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)targets[i], NULL, &rtvs[i]);
    }
    if (SUCCEEDED(hr))
    {
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &staging);
    }
    if (SUCCEEDED(hr))
    {
        ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
        ID3D11DeviceContext_CSSetShader(context, cs, NULL, 0);
    }
    for (form = 0; SUCCEEDED(hr) && form < (clear ? 2 : 4); form++)
    {
        const UINT samples = form % 2 ? 8 : 4;
        UINT wrong = 0;

        for (round = 0; SUCCEEDED(hr) && round < DESTINATION_ROUNDS; round++)
        {
            ID3D11DeviceContext_ClearRenderTargetView(context, texture_rtv, quarter);
            ID3D11DeviceContext_ClearRenderTargetView(context, rtvs[form % 2], zero);
            ID3D11DeviceContext_OMSetRenderTargets(context, 1, &rtvs[form % 2], NULL);
            ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
            ID3D11DeviceContext_PSSetShader(context, clear ? half : read, NULL, 0);
            if (!clear)
                ID3D11DeviceContext_PSSetShaderResources(context, 0, 1, &srv);
            ID3D11DeviceContext_Draw(context, 3, 0);
            ID3D11DeviceContext_PSSetShaderResources(context, 0, 1, &no_srv);
            if (clear)
            {
                /* The clear waits for the dispatch, so it is late if nothing else makes the resolve wait */
                ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &uav, NULL);
                ID3D11DeviceContext_Dispatch(context, 1, 1, 1);
                ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &no_uav, NULL);
                ID3D11DeviceContext_ClearRenderTargetView(context, texture_rtv, other);
            }
            else if (form >= 2)
            {
                /* The copy ends the pass, and the next one does not read the texture */
                ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)textures[2], (ID3D11Resource *)textures[1]);
                ID3D11DeviceContext_RSSetViewports(context, 1, &corner);
                ID3D11DeviceContext_PSSetShader(context, half, NULL, 0);
                ID3D11DeviceContext_Draw(context, 3, 0);
            }
            ID3D11DeviceContext_ResolveSubresource(context, (ID3D11Resource *)textures[0], 0,
                                                   (ID3D11Resource *)targets[form % 2], 0, format);
            /* The copy of the texture waits for the resolve only, so a late clear has to be over before it */
            ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)textures[1]);
            if (FAILED(hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map)))
                break;
            ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
            ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)textures[0]);
            if (FAILED(hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map)))
                break;
            for (y = 0; y < DESTINATION_SIZE; y += 16)
                for (x = 0; x < DESTINATION_SIZE; x++)
                    wrong += ((const WORD *)((const char *)map.pData + y * map.RowPitch))[x] != 0x3800; /* 0.5 */
            ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
        }
        printf(PREFIX "%s: %u samples%s: %u of %u texels wrong\n", name, samples, form >= 2 ? ", two passes" : "", wrong,
               round * DESTINATION_SIZE * DESTINATION_SIZE / 16);
        bad += wrong;
    }
    if (FAILED(hr))
    {
        printf(PREFIX "%s: a call failed, %#lx\n", name, (unsigned long)hr);
        return 3;
    }
    printf(PREFIX "%s check %s\n", name, bad ? "FAILED" : "ok");
    ID3D11DeviceContext_ClearState(context);
    for (i = 0; i < 2; i++)
    {
        ID3D11RenderTargetView_Release(rtvs[i]);
        ID3D11Texture2D_Release(targets[i]);
    }
    for (i = 0; i < 3; i++)
        ID3D11Texture2D_Release(textures[i]);
    ID3D11Texture2D_Release(staging);
    ID3D11UnorderedAccessView_Release(uav);
    ID3D11ShaderResourceView_Release(srv);
    ID3D11RenderTargetView_Release(texture_rtv);
    ID3D11ComputeShader_Release(cs);
    ID3D11PixelShader_Release(half);
    ID3D11PixelShader_Release(read);
    ID3D11VertexShader_Release(vs);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

static int check_resolve_read(ID3D11Device *device, ID3D11DeviceContext *context)
{
    return resolve_destination(device, context, "resolve-read", FALSE);
}

static int check_resolve_clear(ID3D11Device *device, ID3D11DeviceContext *context)
{
    return resolve_destination(device, context, "resolve-clear", TRUE);
}

static const DWORD readonly_stencil_ps_code[] = {
    0x43425844, 0xeb83b570, 0x3afccdbb, 0xa425e849, 0x9e7a2bbe, 0x00000001, 0x000001b4, 0x00000003,
    0x0000002c, 0x00000060, 0x00000094, 0x4e475349, 0x0000002c, 0x00000001, 0x00000008, 0x00000020,
    0x00000000, 0x00000001, 0x00000003, 0x00000000, 0x0000030f, 0x505f5653, 0x7469736f, 0x006e6f69,
    0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000000, 0x00000003,
    0x00000000, 0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x58454853, 0x00000118, 0x00000050,
    0x00000046, 0x0100086a, 0x04001858, 0x00107000, 0x00000000, 0x00004444, 0x04002064, 0x00101032,
    0x00000000, 0x00000001, 0x03000065, 0x001020f2, 0x00000000, 0x02000068, 0x00000001, 0x0500001b,
    0x00100032, 0x00000000, 0x00101046, 0x00000000, 0x0b00001e, 0x00100032, 0x00000000, 0x80100046,
    0x00000041, 0x00000000, 0x00004002, 0x000007ff, 0x000007ff, 0x00000000, 0x00000000, 0x08000036,
    0x001000c2, 0x00000000, 0x00004002, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x8900002d,
    0x800000c2, 0x00111103, 0x00100012, 0x00000000, 0x00100e46, 0x00000000, 0x00107e16, 0x00000000,
    0x05000056, 0x00100012, 0x00000000, 0x0010000a, 0x00000000, 0x0f000032, 0x001020f2, 0x00000000,
    0x00100006, 0x00000000, 0x00004002, 0x3b800000, 0x3b800000, 0x3b800000, 0x3b800000, 0x00004002,
    0x3e800000, 0x3e800000, 0x3e800000, 0x3e800000, 0x0100003e,
};

/* Counts the texels of every 16th row that do not have the bits */
static HRESULT count_other_texels(ID3D11DeviceContext *context, ID3D11Texture2D *staging, ID3D11Texture2D *texture,
                                  WORD bits, UINT *count)
{
    D3D11_MAPPED_SUBRESOURCE map;
    UINT x, y;
    HRESULT hr;

    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)texture);
    if (FAILED(hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map)))
        return hr;
    for (y = 0; y < DESTINATION_SIZE; y += 16)
        for (x = 0; x < DESTINATION_SIZE; x++)
            *count += ((const WORD *)((const char *)map.pData + y * map.RowPitch))[x] != bits;
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
    return hr;
}

static int check_readonly_clear(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const char *const planes[2] = {"depth", "stencil"};
    const D3D11_VIEWPORT viewport = {0, 0, DESTINATION_SIZE, DESTINATION_SIZE, 0, 1};
    const D3D11_DEPTH_STENCIL_DESC state_desc = {0};
    D3D11_TEXTURE2D_DESC desc = {DESTINATION_SIZE, DESTINATION_SIZE, 1, 1, DXGI_FORMAT_R32G8X24_TYPELESS, {1, 0},
                                 D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc = {.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT,
                                              .ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D};
    D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {0, 1}};
    ID3D11Texture2D *depth = NULL, *target = NULL, *staging = NULL;
    ID3D11DepthStencilView *dsv = NULL, *readonly[2] = {NULL};
    ID3D11ShaderResourceView *srvs[2] = {NULL}, *no_srv = NULL;
    ID3D11DepthStencilState *state = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    ID3D11PixelShader *ps[2] = {NULL};
    ID3D11VertexShader *vs = NULL;
    UINT plane, round, bad = 0;
    HRESULT hr;

    if (SUCCEEDED(hr = ID3D11Device_CreateVertexShader(device, destination_vs_code, sizeof(destination_vs_code), NULL, &vs))
        && SUCCEEDED(hr = ID3D11Device_CreatePixelShader(device, destination_read_ps_code, sizeof(destination_read_ps_code),
                                                         NULL, &ps[0]))
        && SUCCEEDED(hr = ID3D11Device_CreatePixelShader(device, readonly_stencil_ps_code, sizeof(readonly_stencil_ps_code),
                                                         NULL, &ps[1]))
        && SUCCEEDED(hr = ID3D11Device_CreateDepthStencilState(device, &state_desc, &state))
        && SUCCEEDED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &depth)))
        hr = ID3D11Device_CreateDepthStencilView(device, (ID3D11Resource *)depth, &dsv_desc, &dsv);
    for (plane = 0; SUCCEEDED(hr) && plane < 2; plane++)
    {
        dsv_desc.Flags = plane ? D3D11_DSV_READ_ONLY_STENCIL : D3D11_DSV_READ_ONLY_DEPTH;
        srv_desc.Format = plane ? DXGI_FORMAT_X32_TYPELESS_G8X24_UINT : DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        if (SUCCEEDED(hr = ID3D11Device_CreateDepthStencilView(device, (ID3D11Resource *)depth, &dsv_desc, &readonly[plane])))
            hr = ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)depth, &srv_desc, &srvs[plane]);
    }
    desc.Format = DXGI_FORMAT_R16_FLOAT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (SUCCEEDED(hr) && SUCCEEDED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &target)))
        hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target, NULL, &rtv);
    if (SUCCEEDED(hr))
    {
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &staging);
    }
    if (SUCCEEDED(hr))
    {
        ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
        ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
        ID3D11DeviceContext_OMSetDepthStencilState(context, state, 0);
    }
    for (plane = 0; SUCCEEDED(hr) && plane < 2; plane++)
    {
        UINT wrong = 0;

        for (round = 0; SUCCEEDED(hr) && round < DESTINATION_ROUNDS; round++)
        {
            ID3D11DeviceContext_ClearDepthStencilView(context, dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1, 0xff);
            /* So that the texture has these values when the next clear comes */
            ID3D11DeviceContext_Flush(context);
            ID3D11DeviceContext_ClearDepthStencilView(context, dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 0.25f, 0x40);
            ID3D11DeviceContext_OMSetRenderTargets(context, 1, &rtv, readonly[plane]);
            ID3D11DeviceContext_PSSetShader(context, ps[plane], NULL, 0);
            ID3D11DeviceContext_PSSetShaderResources(context, 0, 1, &srvs[plane]);
            ID3D11DeviceContext_Draw(context, 3, 0);
            ID3D11DeviceContext_PSSetShaderResources(context, 0, 1, &no_srv);
            ID3D11DeviceContext_OMSetRenderTargets(context, 0, NULL, NULL);
            hr = count_other_texels(context, staging, target, 0x3800 /* 0.5 */, &wrong);
        }
        printf(PREFIX "readonly-clear: %s: %u of %u texels wrong\n", planes[plane], wrong,
               round * DESTINATION_SIZE * DESTINATION_SIZE / 16);
        bad += wrong;
    }
    if (FAILED(hr))
    {
        printf(PREFIX "readonly-clear: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    printf(PREFIX "readonly-clear check %s\n", bad ? "FAILED" : "ok");
    ID3D11DeviceContext_ClearState(context);
    for (plane = 0; plane < 2; plane++)
    {
        ID3D11ShaderResourceView_Release(srvs[plane]);
        ID3D11DepthStencilView_Release(readonly[plane]);
        ID3D11PixelShader_Release(ps[plane]);
    }
    ID3D11Texture2D_Release(staging);
    ID3D11RenderTargetView_Release(rtv);
    ID3D11Texture2D_Release(target);
    ID3D11DepthStencilView_Release(dsv);
    ID3D11Texture2D_Release(depth);
    ID3D11DepthStencilState_Release(state);
    ID3D11VertexShader_Release(vs);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

static const DWORD sampled_store_ps_code[] = {
    0x43425844, 0x0ade398a, 0xca650691, 0x01a39ac8, 0x61832c94, 0x00000001, 0x00000148, 0x00000003,
    0x0000002c, 0x00000060, 0x00000094, 0x4e475349, 0x0000002c, 0x00000001, 0x00000008, 0x00000020,
    0x00000000, 0x00000001, 0x00000003, 0x00000000, 0x0000030f, 0x505f5653, 0x7469736f, 0x006e6f69,
    0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000000, 0x00000003,
    0x00000000, 0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x58454853, 0x000000ac, 0x00000050,
    0x0000002b, 0x0100086a, 0x0400189c, 0x0011e000, 0x00000001, 0x00005555, 0x04002064, 0x00101032,
    0x00000000, 0x00000001, 0x03000065, 0x001020f2, 0x00000000, 0x02000068, 0x00000001, 0x0500001c,
    0x001000f2, 0x00000000, 0x00101546, 0x00000000, 0x0a0000a4, 0x0011e0f2, 0x00000001, 0x00100e46,
    0x00000000, 0x00004002, 0x3f400000, 0x3f400000, 0x3f400000, 0x3f400000, 0x0304000d, 0x00004001,
    0xffffffff, 0x08000036, 0x001020f2, 0x00000000, 0x00004002, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x0100003e,
};

static int check_sampled_store(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const float quarter[4] = {0.25f, 0.25f, 0.25f, 0.25f}, zero[4];
    const D3D11_VIEWPORT viewport = {0, 0, DESTINATION_SIZE, DESTINATION_SIZE, 0, 1};
    D3D11_TEXTURE2D_DESC desc = {DESTINATION_SIZE, DESTINATION_SIZE, 1, 1, DXGI_FORMAT_R16_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT,
                                 D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0, 0};
    /* The one that is sampled and written, the target, and two for a copy */
    ID3D11Texture2D *textures[4] = {NULL}, *staging = NULL;
    ID3D11PixelShader *read = NULL, *store = NULL;
    ID3D11ShaderResourceView *srv = NULL, *no_srv = NULL;
    ID3D11RenderTargetView *rtvs[2] = {NULL};
    ID3D11UnorderedAccessView *uav = NULL;
    UINT form, round, i, bad = 0;
    ID3D11VertexShader *vs = NULL;
    HRESULT hr;

    if (SUCCEEDED(hr = ID3D11Device_CreateVertexShader(device, destination_vs_code, sizeof(destination_vs_code), NULL, &vs))
        && SUCCEEDED(hr = ID3D11Device_CreatePixelShader(device, destination_read_ps_code, sizeof(destination_read_ps_code),
                                                         NULL, &read)))
        hr = ID3D11Device_CreatePixelShader(device, sampled_store_ps_code, sizeof(sampled_store_ps_code), NULL, &store);
    for (i = 0; SUCCEEDED(hr) && i < 4; i++)
        if (SUCCEEDED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &textures[i])) && i < 2)
            hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)textures[i], NULL, &rtvs[i]);
    if (SUCCEEDED(hr)
        && SUCCEEDED(hr = ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)textures[0], NULL, &srv))
        && SUCCEEDED(hr = ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)textures[0], NULL, &uav)))
    {
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &staging);
    }
    if (SUCCEEDED(hr))
    {
        ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
        ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
    }
    for (form = 0; SUCCEEDED(hr) && form < 2; form++)
    {
        UINT wrong = 0, lost = 0;

        for (round = 0; SUCCEEDED(hr) && round < DESTINATION_ROUNDS; round++)
        {
            ID3D11DeviceContext_ClearRenderTargetView(context, rtvs[0], quarter);
            ID3D11DeviceContext_ClearRenderTargetView(context, rtvs[1], zero);
            ID3D11DeviceContext_OMSetRenderTargets(context, 1, &rtvs[1], NULL);
            ID3D11DeviceContext_PSSetShader(context, read, NULL, 0);
            ID3D11DeviceContext_PSSetShaderResources(context, 0, 1, &srv);
            ID3D11DeviceContext_Draw(context, 3, 0);
            ID3D11DeviceContext_PSSetShaderResources(context, 0, 1, &no_srv);
            /* Ends the pass, and has nothing to do with it, so DXMT could merge the next one into it */
            if (form)
                ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)textures[3], (ID3D11Resource *)textures[2]);
            ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(context, 1, &rtvs[1], NULL, 1, 1, &uav, NULL);
            ID3D11DeviceContext_PSSetShader(context, store, NULL, 0);
            ID3D11DeviceContext_Draw(context, 3, 0);
            ID3D11DeviceContext_OMSetRenderTargets(context, 0, NULL, NULL);
            if (SUCCEEDED(hr = count_other_texels(context, staging, textures[1], 0x3800 /* 0.5 */, &wrong)))
                hr = count_other_texels(context, staging, textures[0], 0x3a00 /* 0.75 */, &lost);
        }
        printf(PREFIX "sampled-store: %s: %u of %u texels wrong, %u not written\n", form ? "two passes" : "one pass", wrong,
               round * DESTINATION_SIZE * DESTINATION_SIZE / 16, lost);
        bad += wrong + lost;
    }
    if (FAILED(hr))
    {
        printf(PREFIX "sampled-store: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    printf(PREFIX "sampled-store check %s\n", bad ? "FAILED" : "ok");
    ID3D11DeviceContext_ClearState(context);
    ID3D11Texture2D_Release(staging);
    ID3D11UnorderedAccessView_Release(uav);
    ID3D11ShaderResourceView_Release(srv);
    for (i = 0; i < 2; i++)
        ID3D11RenderTargetView_Release(rtvs[i]);
    for (i = 0; i < 4; i++)
        ID3D11Texture2D_Release(textures[i]);
    ID3D11PixelShader_Release(store);
    ID3D11PixelShader_Release(read);
    ID3D11VertexShader_Release(vs);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

/*
   float4 vs(uint id : SV_VertexID) : SV_Position {
     const float4 corners[3] = {{-1, 1, 0.1, 1}, {3, 1, 0.7, 1}, {-1, -3, 0.5, 1}};
     const float w[3] = {1, 4, 2};
     return corners[id] * w[id];
   }
   RWStructuredBuffer<float4> shown : register(u1);
   float4 ps(sample float4 at : SV_Position, uint index : SV_SampleIndex) : SV_Target {
     shown[(uint(at.y) * 4 + uint(at.x)) * 8 + index] = at;
     return 1;
   }
*/
static const DWORD sample_vs_code[] = {
    0x43425844, 0x335ee83b, 0xd0c09e0f, 0x8d63a43c, 0x20c4fd19, 0x00000001, 0x00000190, 0x00000003,
    0x0000002c, 0x00000060, 0x00000094, 0x4e475349, 0x0000002c, 0x00000001, 0x00000008, 0x00000020,
    0x00000000, 0x00000006, 0x00000001, 0x00000000, 0x00000101, 0x565f5653, 0x65747265, 0x00444978,
    0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000001, 0x00000003,
    0x00000000, 0x0000000f, 0x505f5653, 0x7469736f, 0x006e6f69, 0x58454853, 0x000000f4, 0x00010050,
    0x0000003d, 0x0100086a, 0x00001835, 0x00000016, 0xbf800000, 0x3f800000, 0x3dcccccd, 0x3f800000,
    0x40400000, 0x3f800000, 0x3f333333, 0x3f800000, 0xbf800000, 0xc0400000, 0x3f000000, 0x3f800000,
    0x00000000, 0x00000000, 0x00000000, 0x40800000, 0x00000000, 0x00000000, 0x00000000, 0x40000000,
    0x04000060, 0x00101012, 0x00000000, 0x00000006, 0x04000067, 0x001020f2, 0x00000000, 0x00000001,
    0x02000068, 0x00000002, 0x05000036, 0x00100082, 0x00000000, 0x00004001, 0x3f800000, 0x05000036,
    0x00100012, 0x00000001, 0x0010100a, 0x00000000, 0x06000036, 0x00100072, 0x00000000, 0x00909246,
    0x0010000a, 0x00000001, 0x09000038, 0x001020f2, 0x00000000, 0x00100e46, 0x00000000, 0x00d09ff6,
    0x00000002, 0x0010000a, 0x00000001, 0x0100003e,
};

static const DWORD sample_ps_code[] = {
    0x43425844, 0x810a8dac, 0xa63ff688, 0x7c989cff, 0xf87a89e4, 0x00000001, 0x000001e0, 0x00000003,
    0x0000002c, 0x00000088, 0x000000bc, 0x4e475349, 0x00000054, 0x00000002, 0x00000008, 0x00000038,
    0x00000000, 0x00000001, 0x00000003, 0x00000000, 0x00000f0f, 0x00000044, 0x00000000, 0x0000000a,
    0x00000001, 0x00000001, 0x00000101, 0x505f5653, 0x7469736f, 0x006e6f69, 0x535f5653, 0x6c706d61,
    0x646e4965, 0xab007865, 0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000,
    0x00000000, 0x00000003, 0x00000000, 0x0000000f, 0x545f5653, 0x65677261, 0xabab0074, 0x58454853,
    0x0000011c, 0x00000050, 0x00000047, 0x0100086a, 0x0400009e, 0x0011e000, 0x00000001, 0x00000010,
    0x04003864, 0x001010f2, 0x00000000, 0x00000001, 0x04000863, 0x00101012, 0x00000001, 0x0000000a,
    0x03000065, 0x001020f2, 0x00000000, 0x02000068, 0x00000001, 0x0500001c, 0x00100032, 0x00000000,
    0x00101516, 0x00000000, 0x07000029, 0x00100012, 0x00000000, 0x0010000a, 0x00000000, 0x00004001,
    0x00000002, 0x0700001e, 0x00100012, 0x00000000, 0x0010001a, 0x00000000, 0x0010000a, 0x00000000,
    0x07000029, 0x00100012, 0x00000000, 0x0010000a, 0x00000000, 0x00004001, 0x00000003, 0x0700001e,
    0x00100012, 0x00000000, 0x0010000a, 0x00000000, 0x0010100a, 0x00000001, 0x090000a8, 0x0011e0f2,
    0x00000001, 0x0010000a, 0x00000000, 0x00004001, 0x00000000, 0x00101e46, 0x00000000, 0x08000036,
    0x001020f2, 0x00000000, 0x00004002, 0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000, 0x0100003e,
};

static int check_sample_position(ID3D11Device *device, ID3D11DeviceContext *context)
{
    /* Where the samples are, in 16ths of a pixel from its center */
    static const signed char places[3][8][2] = {
        {{4, 4}, {-4, -4}},
        {{-2, -6}, {6, -2}, {-6, 2}, {2, 6}},
        {{1, -3}, {-1, 3}, {5, 1}, {-3, -5}, {-5, 5}, {-7, -1}, {3, 7}, {7, -7}},
    };
    static const char *const axes = "xyzw";
    const D3D11_VIEWPORT viewport = {0, 0, 4, 4, 0, 1};
    const D3D11_BUFFER_DESC shown_desc = {16 * 8 * 16, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0,
                                          D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 16};
    const D3D11_BUFFER_DESC staging_desc = {16 * 8 * 16, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
    const UINT none[4] = {0};
    ID3D11Buffer *shown = NULL, *staging = NULL;
    ID3D11UnorderedAccessView *uav = NULL;
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    UINT form, i, sample, bad = 0;
    HRESULT hr;

    if (SUCCEEDED(hr = ID3D11Device_CreateVertexShader(device, sample_vs_code, sizeof(sample_vs_code), NULL, &vs))
        && SUCCEEDED(hr = ID3D11Device_CreatePixelShader(device, sample_ps_code, sizeof(sample_ps_code), NULL, &ps))
        && SUCCEEDED(hr = ID3D11Device_CreateBuffer(device, &shown_desc, NULL, &shown))
        && SUCCEEDED(hr = ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)shown, NULL, &uav)))
        hr = ID3D11Device_CreateBuffer(device, &staging_desc, NULL, &staging);
    for (form = 0; SUCCEEDED(hr) && form < 3; form++)
    {
        const UINT samples = 2 << form;
        const D3D11_TEXTURE2D_DESC desc = {4, 4, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {samples, 0}, D3D11_USAGE_DEFAULT,
                                           D3D11_BIND_RENDER_TARGET, 0, 0};
        ID3D11RenderTargetView *rtv = NULL;
        ID3D11Texture2D *target = NULL;
        UINT wrong = 0;

        if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &target)))
            break;
        if (SUCCEEDED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target, NULL, &rtv)))
        {
            ID3D11DeviceContext_ClearUnorderedAccessViewUint(context, uav, none);
            ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
            ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);
            ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
            ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(context, 1, &rtv, NULL, 1, 1, &uav, NULL);
            ID3D11DeviceContext_Draw(context, 3, 0);
            ID3D11DeviceContext_OMSetRenderTargets(context, 0, NULL, NULL);
            ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)shown);
            hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map);
        }
        for (i = 0; SUCCEEDED(hr) && i < 16; i++)
            for (sample = 0; sample < samples; sample++)
            {
                const float *got = (const float *)map.pData + (i * 8 + sample) * 4;
                const float x = i % 4 + 0.5f + places[form][sample][0] / 16.0f;
                const float y = i / 4 + 0.5f + places[form][sample][1] / 16.0f;
                /* The triangle's corners are at 0, 0 and 8, 0 and 0, 8, with depths 0.1, 0.7 and 0.5 and w 1, 4 and 2 */
                const float want[4] = {x, y, 0.1f + x * 0.075f + y * 0.05f, 1 / (1 - x * 0.09375f - y * 0.0625f)};
                UINT axis;

                for (axis = 0; axis < 4; axis++)
                    if (!(fabsf(got[axis] - want[axis]) <= 1.0f / 1024) && !wrong++)
                        printf(PREFIX "sample-position: %u samples: pixel %u, %u, sample %u: %c is %f, not %f\n", samples,
                               i % 4, i / 4, sample, axes[axis], got[axis], want[axis]);
            }
        if (SUCCEEDED(hr))
        {
            ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
            printf(PREFIX "sample-position: %u samples: %u of %u values wrong\n", samples, wrong, 16 * samples * 4);
        }
        bad += wrong;
        if (rtv)
            ID3D11RenderTargetView_Release(rtv);
        ID3D11Texture2D_Release(target);
    }
    if (FAILED(hr))
    {
        printf(PREFIX "sample-position: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    printf(PREFIX "sample-position check %s\n", bad ? "FAILED" : "ok");
    ID3D11DeviceContext_ClearState(context);
    ID3D11Buffer_Release(staging);
    ID3D11UnorderedAccessView_Release(uav);
    ID3D11Buffer_Release(shown);
    ID3D11PixelShader_Release(ps);
    ID3D11VertexShader_Release(vs);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

/* A mask lets the red triangle into half of the samples, the others stay 0. The format of the resolve says how to average
   them: 128 of 255 as UNORM, 188 as UNORM_SRGB. */
static int check_resolve_format(ID3D11Device *device, ID3D11DeviceContext *context)
{
    static const DXGI_FORMAT formats[2] = {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB};
    static const char *const names[2] = {"UNORM", "UNORM_SRGB"};
    static const float zero[4];
    const D3D11_VIEWPORT viewport = {0, 0, 4, 4, 0, 1};
    const D3D11_BLEND_DESC blend_desc = {.RenderTarget[0] = {.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL}};
    D3D11_TEXTURE2D_DESC desc = {4, 4, 1, 1, DXGI_FORMAT_R8G8B8A8_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT,
                                 D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D *result = NULL, *staging = NULL;
    ID3D11VertexShader *vs = NULL;
    ID3D11BlendState *blend = NULL;
    ID3D11PixelShader *ps = NULL;
    D3D11_MAPPED_SUBRESOURCE map;
    UINT form, bad = 0;
    HRESULT hr;

    if (SUCCEEDED(hr = ID3D11Device_CreateVertexShader(device, destination_vs_code, sizeof(destination_vs_code), NULL, &vs))
        && SUCCEEDED(hr = ID3D11Device_CreatePixelShader(device, red_ps_code, sizeof(red_ps_code), NULL, &ps))
        && SUCCEEDED(hr = ID3D11Device_CreateBlendState(device, &blend_desc, &blend)))
        hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &result);
    if (SUCCEEDED(hr))
    {
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &staging);
    }
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    desc.CPUAccessFlags = 0;
    for (form = 0; SUCCEEDED(hr) && form < 8; form++)
    {
        const UINT samples = form & 4 ? 8 : 4, view = form & 1, resolve = form >> 1 & 1;
        const D3D11_RENDER_TARGET_VIEW_DESC view_desc = {.Format = formats[view],
                                                         .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS};
        const int want = resolve ? 188 : 128;
        ID3D11RenderTargetView *rtv = NULL;
        ID3D11Texture2D *target = NULL;

        desc.SampleDesc.Count = samples;
        if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &target)))
            break;
        if (SUCCEEDED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target, &view_desc, &rtv)))
        {
            ID3D11DeviceContext_IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ID3D11DeviceContext_VSSetShader(context, vs, NULL, 0);
            ID3D11DeviceContext_PSSetShader(context, ps, NULL, 0);
            ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);
            ID3D11DeviceContext_OMSetBlendState(context, blend, NULL, (1u << samples / 2) - 1);
            ID3D11DeviceContext_OMSetRenderTargets(context, 1, &rtv, NULL);
            ID3D11DeviceContext_ClearRenderTargetView(context, rtv, zero);
            ID3D11DeviceContext_Draw(context, 3, 0);
            ID3D11DeviceContext_ResolveSubresource(context, (ID3D11Resource *)result, 0, (ID3D11Resource *)target, 0,
                                                   formats[resolve]);
            ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)result);
            hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map);
        }
        if (SUCCEEDED(hr))
        {
            const int red = *(const BYTE *)map.pData;

            ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
            if (abs(red - want) > 1)
            {
                printf(PREFIX "resolve-format: %u samples, a %s view resolved as %s: %d, not %d\n", samples, names[view],
                       names[resolve], red, want);
                bad++;
            }
        }
        if (rtv)
            ID3D11RenderTargetView_Release(rtv);
        ID3D11Texture2D_Release(target);
    }
    if (FAILED(hr))
    {
        printf(PREFIX "resolve-format: a call failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    printf(PREFIX "resolve-format check %s\n", bad ? "FAILED" : "ok");
    ID3D11DeviceContext_ClearState(context);
    ID3D11Texture2D_Release(staging);
    ID3D11Texture2D_Release(result);
    ID3D11BlendState_Release(blend);
    ID3D11PixelShader_Release(ps);
    ID3D11VertexShader_Release(vs);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return bad != 0;
}

static const struct
{
    const char *name;
    int (*run)(ID3D11Device *device, ID3D11DeviceContext *context);
} cases[] = {
    {"bytecode", check_bytecode},
    {"swap-state", check_swap_state},
    {"deferred", check_deferred},
    {"depth-bias", check_depth_bias},
    {"geometry-index", check_geometry_index},
    {"tessellation-index", check_tessellation_index},
    {"release-after-draw", check_release_after_draw},
    {"pass-through", check_pass_through},
    {"swap-chain-detach", check_swap_chain_detach},
    {"factory7", check_factory7},
    {"cube-layers", check_cube_layers},
    {"query-end", check_query_end},
    {"typed-buffers", check_typed_buffers},
    {"depth-copy", check_depth_copy},
    {"shared-flush", check_shared_flush},
    {"flush-wait", check_flush_wait},
    {"initial-data", check_initial_data},
    {"view-hazard", check_view_hazard},
    {"list-discard", check_list_discard},
    {"textures", check_textures},
    {"scissors", check_scissors},
    {"fence-events", check_fence_events},
    {"depth-toggle", check_depth_toggle},
    {"atomic-bounds", check_atomic_bounds},
    {"uav-usage", check_uav_usage},
    {"data-pitch", check_data_pitch},
    {"staging-copies", check_staging_copies},
    {"srgb-copies", check_srgb_copies},
    {"display-modes", check_display_modes},
    {"failed-resize", check_failed_resize},
    {"held-buffer", check_held_buffer},
    {"frame-latency", check_frame_latency},
    {"vertical-blank", check_vertical_blank},
    {"unset-outputs", check_unset_outputs},
    {"quad-derivatives", check_quad_derivatives},
    {"quad-samples", check_quad_samples},
    {"mip-rounding", check_mip_rounding},
    {"sampler-bias", check_sampler_bias},
    {"packed-inputs", check_packed_inputs},
    {"masked-centroid", check_masked_centroid},
    {"unbound-uavs", check_unbound_uavs},
    {"sample-counts", check_sample_counts},
    {"resource-clamp", check_resource_clamp},
    {"early-stores", check_early_stores},
    {"uint-clears", check_uint_clears},
    {"clear-view", check_clear_view},
    {"clamp-above-max", check_clamp_above_max},
    {"compared-color", check_compared_color},
    {"compared-nothing", check_compared_nothing},
    {"uav-order", check_uav_order},
    {"pass-sharing", check_pass_sharing},
    {"discard-lock", check_discard_lock},
    {"resolve-samples", check_resolve_samples},
    {"resolve-read", check_resolve_read},
    {"resolve-clear", check_resolve_clear},
    {"readonly-clear", check_readonly_clear},
    {"sampled-store", check_sampled_store},
    {"sample-position", check_sample_position},
    {"resolve-format", check_resolve_format},
};

int main(int argc, char **argv)
{
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    ID3D11DeviceContext *context;
    ID3D11Device *device;
    unsigned int i;
    HRESULT hr;

    for (i = 0; i < ARRAYSIZE(cases); i++)
        if (argc == 2 && !strcmp(argv[1], cases[i].name))
            break;
    if (i == ARRAYSIZE(cases))
    {
        printf(PREFIX "usage: dxmt.exe bytecode|swap-state|deferred|depth-bias|geometry-index|tessellation-index"
                      "|release-after-draw|pass-through|swap-chain-detach|factory7|cube-layers|query-end"
                      "|typed-buffers|depth-copy|shared-flush|flush-wait|initial-data|view-hazard|list-discard"
                      "|textures|scissors|fence-events|depth-toggle|atomic-bounds|uav-usage|data-pitch"
                      "|staging-copies|srgb-copies|display-modes|failed-resize|held-buffer"
                      "|frame-latency|vertical-blank|unset-outputs|quad-derivatives|quad-samples|mip-rounding"
                      "|sampler-bias|packed-inputs|masked-centroid|unbound-uavs"
                      "|sample-counts|resource-clamp|early-stores|uint-clears|clear-view"
                      "|clamp-above-max|compared-color|compared-nothing|uav-order|pass-sharing"
                      "|discard-lock|resolve-samples"
                      "|resolve-read|resolve-clear|readonly-clear|sampled-store|sample-position"
                      "|resolve-format\n");
        return 4;
    }

    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &level, 1, D3D11_SDK_VERSION, &device,
                           NULL, &context);
    if (hr == DXGI_ERROR_UNSUPPORTED || hr == DXGI_ERROR_NOT_FOUND)
    {
        printf(PREFIX "no D3D11 device, %#lx\n", (unsigned long)hr);
        return 2;
    }
    if (FAILED(hr))
    {
        printf(PREFIX "D3D11CreateDevice failed, %#lx\n", (unsigned long)hr);
        return 3;
    }
    return cases[i].run(device, context);
}
