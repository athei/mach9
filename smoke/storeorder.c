/* The program bundle-wine.sh builds for each PE architecture and runs under
 * the bundled wine on DXMT, to check that the last of a thread's stores to
 * a texel stays. Direct3D promises that; Metal can keep an earlier one
 * unless texture.fence() stands between the two, which DXMT's shader
 * converter adds after a store that a later store or atomic of the same
 * thread can hit. After an atomic that does not help: there the store has
 * to be an atomic store, or have a fence over device memory before it. A
 * read after an atomic can return the value from before it unless it has
 * that fence and the texture fence. The shaders, one per case, are in
 * storeorder.hlsl:
 *
 *   store-atomic  a store, then an atomic on the same texel
 *   loops         a loop over 8 texels, then a second one over the same texels
 *   after-loop    a store in each turn of a loop to the texel that the next
 *                 turn's first store writes, with the coordinates used again
 *                 after the loop
 *   apart         a loop whose stores are all to different texels
 *   once          one store
 *   atomic-store  an atomic, then a store to the same texel
 *   atomic-branch atomic-store with the atomic in a branch
 *   atomic-chain  an atomic and a store in a branch, then a store that the
 *                 first store can hit but the atomic cannot
 *   atomic-read   an atomic, a read of the texel, then an atomic that adds the
 *                 value read
 *   clear         a loop that stores one value to texels the converter cannot
 *                 tell apart, which needs no fence
 *   turns         a loop of 8 turns, each to a texel of its own, in no fixed step
 *   turns-meet    turns to 4 texels, each stored to twice
 *   buffer        loops on a typed buffer
 *   buffer-apart  apart on a typed buffer
 *   vertex        store-atomic in a vertex shader, a loop over a row of texels
 *   vertex-loops  loops in a vertex shader, then two stores in a row
 *   domain        store-atomic in a domain shader
 *   hull-loops    vertex-loops in a hull shader
 *   domain-loops  vertex-loops in a domain shader
 *
 * storeorder.exe run: runs each shader 8 times over a cleared 256x2304
 * R32_UINT texture, or a typed buffer of as many texels, 65536 compute
 * threads or 256 rows of texels each time, and counts on the GPU the texels
 * that do not hold the last value. Without the fences store-atomic leaves
 * about a third of its texels wrong, vertex some 5 % and domain and
 * atomic-read nearly all, so one run finds a DXMT that has none. loops leaves
 * only some 40 to 200 texels in a million wrong, and after-loop and the loops
 * of the other stages none that a run this short has shown: for these the
 * converted shader tells more. For buffer only the converted shader tells:
 * without the fence a typed buffer kept every store in 9 of 10 runs, each of
 * 512 or 1024 dispatches of 65536 threads with other work on the GPU.
 *
 * storeorder.exe convert: has winemetal.dll's converter, the one DXMT's
 * d3d11.dll calls, turn each shader into a Metal library, written to the
 * working directory as <case>.metallib. bundle-wine.sh counts the stores and
 * the fences in them. aarch64 only: the converter is native code and the same
 * for every architecture, and hands out its result by a 64-bit address.
 *
 * Exits 0 when every case passed, 1 when one failed, 2 when D3D11CreateDevice
 * finds no adapter, 3 when it or another call the program needs fails, and 4
 * without a known mode. */

#define COBJMACROS
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <d3d11.h>
#include "storeorder.hlsl.h"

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

#define ROUNDS 8
#define WIDTH 256
#define HEIGHT 2304

enum stage { COMPUTE, VERTEX, HULL, DOMAIN };

static const struct {
    const char *name;
    const DWORD *code;
    SIZE_T size;
    /* the texels of each thread to count, at y + 256 * stride * i */
    UINT texels, stride;
    enum stage stage;
    BOOL buffer;
} cases[] = {
    {"store-atomic", store_atomic_code, sizeof(store_atomic_code), 1, 1},
    {"loops", loops_code, sizeof(loops_code), 8, 1},
    {"after-loop", after_loop_code, sizeof(after_loop_code), 4, 2},
    {"apart", apart_code, sizeof(apart_code), 8, 1},
    {"once", once_code, sizeof(once_code), 1, 1},
    {"atomic-store", atomic_store_code, sizeof(atomic_store_code), 1, 1},
    {"atomic-branch", atomic_branch_code, sizeof(atomic_branch_code), 1, 1},
    {"atomic-chain", atomic_chain_code, sizeof(atomic_chain_code), 1, 1},
    {"atomic-read", atomic_read_code, sizeof(atomic_read_code), 1, 1},
    {"clear", clear_code, sizeof(clear_code), 8, 1},
    {"turns", turns_code, sizeof(turns_code), 8, 1},
    {"turns-meet", turns_meet_code, sizeof(turns_meet_code), 4, 1},
    {"buffer", buffer_code, sizeof(buffer_code), 8, 1, COMPUTE, TRUE},
    {"buffer-apart", buffer_apart_code, sizeof(buffer_apart_code), 8, 1, COMPUTE, TRUE},
    {"vertex", vertex_code, sizeof(vertex_code), 1, 1, VERTEX},
    {"vertex-loops", vertex_loops_code, sizeof(vertex_loops_code), 1, 1, VERTEX},
    {"domain", domain_code, sizeof(domain_code), 1, 1, DOMAIN},
    {"hull-loops", hull_loops_code, sizeof(hull_loops_code), 1, 1, HULL},
    {"domain-loops", domain_loops_code, sizeof(domain_loops_code), 1, 1, DOMAIN},
};

#define CASES (sizeof(cases) / sizeof(cases[0]))

static void
need(HRESULT hr, const char *what) {
    if (SUCCEEDED(hr))
        return;
    printf(PREFIX "%s failed: 0x%08lx\n", what, (unsigned long)hr);
    ExitProcess(3);
}

static ID3D11Buffer *
make_buffer(ID3D11Device *device, UINT size, D3D11_USAGE usage, UINT bind, UINT access, UINT stride) {
    D3D11_BUFFER_DESC desc = {size, usage, bind, access, stride ? D3D11_RESOURCE_MISC_BUFFER_STRUCTURED : 0, stride};
    ID3D11Buffer *buffer;

    need(ID3D11Device_CreateBuffer(device, &desc, NULL, &buffer), "CreateBuffer");
    return buffer;
}

/* Draws a vertex or a patch for each of 256 rows, or a patch for each 3 of them
   for the corners of a domain shader, with the case's shader and the image in
   slot 1. */
static void
draw(ID3D11Device *device, ID3D11DeviceContext *context, UINT i, ID3D11RenderTargetView *target,
     ID3D11UnorderedAccessView *image) {
    const BOOL patches = cases[i].stage != VERTEX, corners = cases[i].stage == DOMAIN;
    ID3D11VertexShader *vertex;
    ID3D11HullShader *hull = NULL;
    ID3D11DomainShader *domain = NULL;

    need(ID3D11Device_CreateVertexShader(device, patches ? plain_vertex_code : cases[i].code,
                                         patches ? sizeof(plain_vertex_code) : cases[i].size, NULL, &vertex),
         "CreateVertexShader");
    if (patches) {
        need(ID3D11Device_CreateHullShader(device, corners ? plain_hull_code : cases[i].code,
                                           corners ? sizeof(plain_hull_code) : cases[i].size, NULL, &hull),
             "CreateHullShader");
        need(ID3D11Device_CreateDomainShader(device, corners ? cases[i].code : plain_domain_code,
                                             corners ? cases[i].size : sizeof(plain_domain_code), NULL, &domain),
             "CreateDomainShader");
    }
    ID3D11DeviceContext_VSSetShader(context, vertex, NULL, 0);
    ID3D11DeviceContext_HSSetShader(context, hull, NULL, 0);
    ID3D11DeviceContext_DSSetShader(context, domain, NULL, 0);
    ID3D11DeviceContext_IASetPrimitiveTopology(context, patches ? D3D11_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST
                                                                : D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(context, 1, &target, NULL, 1, 1, &image, NULL);
    ID3D11DeviceContext_Draw(context, corners ? 256 / 3 + 1 : 256, 0);
    ID3D11DeviceContext_OMSetRenderTargets(context, 0, NULL, NULL);
    ID3D11VertexShader_Release(vertex);
    if (patches) {
        ID3D11HullShader_Release(hull);
        ID3D11DomainShader_Release(domain);
    }
}

static int
run(void) {
    /* UAVs outside pixel and compute shaders need 11.1. */
    static const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_1;
    static const D3D11_VIEWPORT viewport = {0, 0, 1, 1, 0, 1};
    static const UINT zeros[4];
    D3D11_TEXTURE2D_DESC desc = {
        .Width = WIDTH, .Height = HEIGHT, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_R32_UINT,
        .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
    };
    D3D11_TEXTURE2D_DESC target_desc = {
        .Width = 1, .Height = 1, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
        .SampleDesc = {1, 0}, .BindFlags = D3D11_BIND_RENDER_TARGET,
    };
    static const D3D11_UNORDERED_ACCESS_VIEW_DESC elements_uav_desc = {
        .Format = DXGI_FORMAT_R32_UINT, .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
        .Buffer = {0, WIDTH * HEIGHT, 0},
    };
    static const D3D11_SHADER_RESOURCE_VIEW_DESC elements_srv_desc = {
        .Format = DXGI_FORMAT_R32_UINT, .ViewDimension = D3D11_SRV_DIMENSION_BUFFER,
        .Buffer = {{0}, {WIDTH * HEIGHT}},
    };
    ID3D11UnorderedAccessView *image_uav, *elements_uav, *wrong_uav;
    ID3D11RenderTargetView *target_view;
    ID3D11Buffer *constants, *elements, *wrong, *staging;
    ID3D11ShaderResourceView *image_srv, *elements_srv;
    ID3D11DeviceContext *context;
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11ComputeShader *count, *count_buffer;
    ID3D11Texture2D *image, *target;
    ID3D11Device *device;
    int failed = 0;
    HRESULT hr;

    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &level, 1, D3D11_SDK_VERSION, &device, NULL,
                           &context);
    if (hr == DXGI_ERROR_NOT_FOUND || hr == DXGI_ERROR_UNSUPPORTED) {
        printf(PREFIX "D3D11CreateDevice found no adapter: 0x%08lx\n", (unsigned long)hr);
        return 2;
    }
    need(hr, "D3D11CreateDevice");
    need(ID3D11Device_CreateTexture2D(device, &desc, NULL, &image), "CreateTexture2D");
    need(ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)image, NULL, &image_uav),
         "CreateUnorderedAccessView");
    need(ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)image, NULL, &image_srv),
         "CreateShaderResourceView");
    elements = make_buffer(device, WIDTH * HEIGHT * 4, D3D11_USAGE_DEFAULT,
                           D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, 0, 0);
    need(ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)elements, &elements_uav_desc, &elements_uav),
         "CreateUnorderedAccessView of the buffer");
    need(ID3D11Device_CreateShaderResourceView(device, (ID3D11Resource *)elements, &elements_srv_desc, &elements_srv),
         "CreateShaderResourceView of the buffer");
    need(ID3D11Device_CreateTexture2D(device, &target_desc, NULL, &target), "CreateTexture2D of the target");
    need(ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target, NULL, &target_view),
         "CreateRenderTargetView");
    constants = make_buffer(device, 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0);
    wrong = make_buffer(device, 4, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, 4);
    staging = make_buffer(device, 4, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0);
    need(ID3D11Device_CreateUnorderedAccessView(device, (ID3D11Resource *)wrong, NULL, &wrong_uav),
         "CreateUnorderedAccessView of the count");
    need(ID3D11Device_CreateComputeShader(device, count_code, sizeof(count_code), NULL, &count),
         "CreateComputeShader of the count");
    need(ID3D11Device_CreateComputeShader(device, count_buffer_code, sizeof(count_buffer_code), NULL, &count_buffer),
         "CreateComputeShader of the buffer's count");
    ID3D11DeviceContext_CSSetConstantBuffers(context, 0, 1, &constants);
    ID3D11DeviceContext_VSSetConstantBuffers(context, 0, 1, &constants);
    ID3D11DeviceContext_HSSetConstantBuffers(context, 0, 1, &constants);
    ID3D11DeviceContext_DSSetConstantBuffers(context, 0, 1, &constants);
    ID3D11DeviceContext_RSSetViewports(context, 1, &viewport);

    for (UINT i = 0; i < CASES; i++) {
        /* zero, texels and stride of storeorder.hlsl */
        const UINT values[4] = {0, cases[i].texels, cases[i].stride, 0};
        const UINT texels = WIDTH * 256 * ROUNDS * cases[i].texels;
        ID3D11UnorderedAccessView *const uav = cases[i].buffer ? elements_uav : image_uav;
        ID3D11ShaderResourceView *const srv = cases[i].buffer ? elements_srv : image_srv;
        ID3D11UnorderedAccessView *none = NULL;
        ID3D11ShaderResourceView *no_srv = NULL;
        ID3D11ComputeShader *store = NULL;
        UINT got;

        if (cases[i].stage == COMPUTE)
            need(ID3D11Device_CreateComputeShader(device, cases[i].code, cases[i].size, NULL, &store),
                 "CreateComputeShader");
        ID3D11DeviceContext_UpdateSubresource(context, (ID3D11Resource *)constants, 0, NULL, values, 0, 0);
        ID3D11DeviceContext_ClearUnorderedAccessViewUint(context, wrong_uav, zeros);
        for (UINT round = 0; round < ROUNDS; round++) {
            ID3D11DeviceContext_ClearUnorderedAccessViewUint(context, uav, zeros);
            ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 1, 1, &wrong_uav, NULL);
            if (store) {
                ID3D11DeviceContext_CSSetShader(context, store, NULL, 0);
                ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &uav, NULL);
                ID3D11DeviceContext_Dispatch(context, WIDTH / 8, 256 / 8, 1);
                ID3D11DeviceContext_CSSetUnorderedAccessViews(context, 0, 1, &none, NULL);
            } else {
                draw(device, context, i, target_view, image_uav);
            }
            ID3D11DeviceContext_CSSetShaderResources(context, 0, 1, &srv);
            ID3D11DeviceContext_CSSetShader(context, cases[i].buffer ? count_buffer : count, NULL, 0);
            ID3D11DeviceContext_Dispatch(context, WIDTH / 8, 256 / 8, 1);
            ID3D11DeviceContext_CSSetShaderResources(context, 0, 1, &no_srv);
        }
        ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)wrong);
        need(ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map), "Map");
        got = *(const UINT *)map.pData;
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
        if (store)
            ID3D11ComputeShader_Release(store);
        printf(PREFIX "store order %s: %u of %u texels wrong\n", cases[i].name, got, texels);
        failed |= got != 0;
    }
    printf(PREFIX "store order check %s\n", failed ? "FAILED" : "ok");
    return failed;
}

#ifdef __aarch64__

/* What the program uses of src/airconv/airconv_public.h in DXMT, as a 64-bit
   program sees it. */
struct common_arguments {
    void *next;
    int type;          /* SM50_SHADER_COMMON */
    int metal_version; /* SM50_SHADER_METAL_320 */
    int flags;
};
struct compiled_bitcode {
    const void *data;
    uint64_t size;
};
typedef int (*initialize_fn)(const void *, size_t, void **, void *, void **);
typedef int (*compile_fn)(void *, struct common_arguments *, const char *, void **, void **);
/* The hull shader's takes its vertex shader first, the domain shader's its hull
   shader. */
typedef int (*compile_tessellation_fn)(void *, void *, struct common_arguments *, const char *, void **, void **);
typedef void (*get_bitcode_fn)(void *, struct compiled_bitcode *);

static int
convert(void) {
    HMODULE winemetal = LoadLibraryA("winemetal.dll");
    initialize_fn initialize = winemetal ? (initialize_fn)(void *)GetProcAddress(winemetal, "SM50Initialize") : NULL;
    compile_fn compile = winemetal ? (compile_fn)(void *)GetProcAddress(winemetal, "SM50Compile") : NULL;
    compile_tessellation_fn compile_hull =
        winemetal ? (compile_tessellation_fn)(void *)GetProcAddress(winemetal, "SM50CompileTessellationPipelineHull")
                  : NULL;
    compile_tessellation_fn compile_domain =
        winemetal ? (compile_tessellation_fn)(void *)GetProcAddress(winemetal, "SM50CompileTessellationPipelineDomain")
                  : NULL;
    get_bitcode_fn get_bitcode =
        winemetal ? (get_bitcode_fn)(void *)GetProcAddress(winemetal, "SM50GetCompiledBitcode") : NULL;
    void *vertex = NULL, *hull = NULL, *unused = NULL;

    if (!initialize || !compile || !compile_hull || !compile_domain || !get_bitcode) {
        printf(PREFIX "no shader converter in winemetal.dll\n");
        return 3;
    }
    if (initialize(plain_vertex_code, sizeof(plain_vertex_code), &vertex, NULL, &unused)
        || initialize(plain_hull_code, sizeof(plain_hull_code), &hull, NULL, &unused)) {
        printf(PREFIX "DXMT does not take the shaders beside those of a patch\n");
        return 3;
    }
    for (UINT i = 0; i < CASES; i++) {
        struct common_arguments arguments = {NULL, 2, 320, 0};
        void *shader = NULL, *bitcode = NULL, *error = NULL;
        struct compiled_bitcode compiled = {NULL, 0};
        char path[MAX_PATH];
        FILE *out;
        int failed, ok;

        failed = initialize(cases[i].code, cases[i].size, &shader, NULL, &error);
        if (!failed && cases[i].stage == HULL)
            failed = compile_hull(vertex, shader, &arguments, "store", &bitcode, &error);
        else if (!failed && cases[i].stage == DOMAIN)
            failed = compile_domain(hull, shader, &arguments, "store", &bitcode, &error);
        else if (!failed)
            failed = compile(shader, &arguments, "store", &bitcode, &error);
        if (failed) {
            printf(PREFIX "DXMT does not convert %s\n", cases[i].name);
            return 3;
        }
        get_bitcode(bitcode, &compiled);
        snprintf(path, sizeof(path), "%s.metallib", cases[i].name);
        out = fopen(path, "wb");
        ok = out && fwrite(compiled.data, 1, compiled.size, out) == compiled.size;
        if (!out || fclose(out) || !ok) {
            printf(PREFIX "cannot write %s\n", path);
            return 3;
        }
    }
    printf(PREFIX "store order shaders converted\n");
    return 0;
}

#endif

int
main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc == 2 && !strcmp(argv[1], "run"))
        return run();
#ifdef __aarch64__
    if (argc == 2 && !strcmp(argv[1], "convert"))
        return convert();
#endif
    printf(PREFIX "storeorder.exe takes a mode: run, or on aarch64 convert\n");
    return 4;
}
