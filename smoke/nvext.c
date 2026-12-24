/* The console program bundle-wine.sh runs, for x86_64 and aarch64, to test
 * the NVIDIA extensions of DXMT, and of Mullion on the dxmt-mullion tree,
 * which the compatdb key nvext turns on. Its arguments are the mode, the
 * untrusted copy and the APIs below. The mode says whether the run's rule
 * turned the extensions on ("on") or the process has no rule for them
 * ("off"), and it checks what the tree does in either case:
 *
 *   - the vendor ID of DXGI's first adapter: NVIDIA's (0x10de) on,
 *     Apple's (0x106b) off;
 *   - HKLM\SOFTWARE\NVIDIA Corporation\Global\NGXCore's FullPath, where the
 *     DLSS SDK looks for nvngx.dll: C:\Windows\System32 on, and still there
 *     off, after an "on" run in the same prefix wrote it, since a process
 *     without the extensions leaves it to the games that have them;
 *   - nvngx.dll: loads from that directory on with the entry points of
 *     ngx_exports, the NVSDK_NGX_D3D11_ ones DXMT implements and
 *     NVSDK_NGX_UpdateFeature, fails its initialisation
 *     (ERROR_DLL_INIT_FAILED) off;
 *   - with the APIs argument, the APIs whose devices the run can create
 *     ("d3d11" or "d3d11,d3d12"), on: NVSDK_NGX_D3D11_Init, and with d3d12
 *     NVSDK_NGX_D3D12_Init and the D3D12 entry points Mullion has as well,
 *     accept a device of that API (NVSDK_NGX_Result_Success), as a game's
 *     DLSS SDK calls them once it has loaded nvngx.dll. Then DLSS Super
 *     Resolution with each: the feature is offered and created, and frames of
 *     two colors side by side come out at twice the size with each color on
 *     its side;
 *   - with d3d12 in that argument, the vendor ID of the adapter a D3D12
 *     device is on, found by the device's LUID: as the first one, in either
 *     mode;
 *   - nvapi64.dll: loads on, and NvAPI_Initialize, which a game reaches
 *     through nvapi_QueryInterface, returns NVAPI_OK; fails its
 *     initialisation off;
 *   - the Authenticode signature of system32's nvngx.dll: accepted by
 *     WinVerifyTrust, which needs a certificate the prefix trusts, in either
 *     mode, while a copy without it or with a changed byte is rejected;
 *   - the untrusted copy argument, a copy of nvngx.dll signed with a key
 *     whose certificate the prefix does not trust: rejected with
 *     CERT_E_UNTRUSTEDROOT;
 *   - Microsoft's root and disallowed lists that the bundle ships: Wine
 *     verifies and applies both.
 *
 * It prints a line for each, then "<arch> nvext <mode> ok" when each was as
 * expected, and exits with 1 otherwise. */

#define COBJMACROS
#define WIDL_C_INLINE_WRAPPERS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>
#include <initguid.h>
#include <dxgi1_4.h>
#include <d3d11.h>
#include <d3d12.h>
#include <wintrust.h>
#include <softpub.h>

#if defined(__aarch64__) && !defined(__arm64ec__)
#define ARCH "aarch64"
#elif defined(__x86_64__)
#define ARCH "x86_64"
#else
#error "nvngx.dll and nvapi64.dll are 64-bit only"
#endif

#define NVIDIA_VENDOR 0x10de
#define APPLE_VENDOR 0x106b
#define NVAPI_OK 0
#define NVAPI_INITIALIZE_ID 0x0150e828u

/* NVSDK_NGX_Result_Success; failures have the high bit set. */
#define NGX_SUCCESS 0x1
#define NGX_APP_ID 0x4d38ull
/* NVSDK_NGX_Version_API of the DLSS SDK 3.x headers. */
#define NGX_SDK_VERSION 0x15

typedef void *(__cdecl *query_interface_fn)(unsigned int id);
typedef int (__cdecl *nvapi_initialize_fn)(void);
typedef int (__cdecl *ngx_d3d11_init_fn)(unsigned long long id, const WCHAR *path,
                                         ID3D11Device *device, const void *feature_info,
                                         unsigned int sdk_version);
typedef int (__cdecl *ngx_d3d12_init_fn)(unsigned long long id, const WCHAR *path,
                                         ID3D12Device *device, const void *feature_info,
                                         unsigned int sdk_version);

/* The size of a frame DLSS gets, and of the picture it makes. */
#define RENDER_WIDTH 256
#define RENDER_HEIGHT 144
#define OUT_WIDTH (2 * RENDER_WIDTH)
#define OUT_HEIGHT (2 * RENDER_HEIGHT)
#define DLSS_FRAMES 8

#define NGX_FEATURE_SUPERSAMPLING 1
#define NGX_DLSS_FLAG_MV_LOWRES 2

/* NVSDK_NGX_Parameter, in the order of its functions in both nvngx.dll. */
typedef struct ngx_parameters ngx_parameters;
struct ngx_parameters_vtbl
{
    void (__cdecl *set_pointer)(ngx_parameters *, const char *, void *);
    void (__cdecl *set_d3d12)(ngx_parameters *, const char *, ID3D12Resource *);
    void (__cdecl *set_d3d11)(ngx_parameters *, const char *, ID3D11Resource *);
    void (__cdecl *set_int)(ngx_parameters *, const char *, int);
    void (__cdecl *set_uint)(ngx_parameters *, const char *, unsigned int);
    void (__cdecl *set_double)(ngx_parameters *, const char *, double);
    void (__cdecl *set_float)(ngx_parameters *, const char *, float);
    void (__cdecl *set_uint64)(ngx_parameters *, const char *, unsigned long long);
    int (__cdecl *get_pointer)(const ngx_parameters *, const char *, void **);
    int (__cdecl *get_d3d12)(const ngx_parameters *, const char *, ID3D12Resource **);
    int (__cdecl *get_double)(const ngx_parameters *, const char *, double *);
    int (__cdecl *get_uint)(const ngx_parameters *, const char *, unsigned int *);
};
struct ngx_parameters
{
    const struct ngx_parameters_vtbl *vtbl;
};

typedef int (__cdecl *ngx_get_parameters_fn)(ngx_parameters **parameters);
typedef int (__cdecl *ngx_destroy_parameters_fn)(ngx_parameters *parameters);
/* The context is an ID3D11DeviceContext or an ID3D12GraphicsCommandList. */
typedef int (__cdecl *ngx_create_fn)(void *context, unsigned int feature, ngx_parameters *parameters,
                                     unsigned int **handle);
typedef int (__cdecl *ngx_evaluate_fn)(void *context, const unsigned int *handle,
                                       ngx_parameters *parameters, void *callback);
typedef int (__cdecl *ngx_release_fn)(unsigned int *handle);

/* A frame's left and right half, R8G8B8A8. */
static const BYTE halves[2][4] = { { 200, 100, 50, 255 }, { 40, 80, 160, 255 } };

static const char *const ngx_exports[] = {
    "NVSDK_NGX_D3D11_Init",
    "NVSDK_NGX_D3D11_Init_Ext",
    "NVSDK_NGX_D3D11_Init_ProjectID",
    "NVSDK_NGX_D3D11_Init_with_ProjectID",
    "NVSDK_NGX_D3D11_CreateFeature",
    "NVSDK_NGX_D3D11_EvaluateFeature",
    "NVSDK_NGX_D3D11_ReleaseFeature",
    "NVSDK_NGX_D3D11_Shutdown",
    "NVSDK_NGX_D3D11_Shutdown1",
    "NVSDK_NGX_D3D11_GetScratchBufferSize",
    "NVSDK_NGX_D3D11_AllocateParameters",
    "NVSDK_NGX_D3D11_DestroyParameters",
    "NVSDK_NGX_D3D11_GetCapabilityParameters",
    "NVSDK_NGX_D3D11_GetParameters",
    "NVSDK_NGX_D3D11_GetFeatureRequirements",
    "NVSDK_NGX_UpdateFeature",
};

/* The D3D12 entry points of Mullion's nvngx.dll, which DXMT's lacks. */
static const char *const ngx_d3d12_exports[] = {
    "NVSDK_NGX_D3D12_Init",
    "NVSDK_NGX_D3D12_Init_Ext",
    "NVSDK_NGX_D3D12_Init_ProjectID",
    "NVSDK_NGX_D3D12_Init_with_ProjectID",
    "NVSDK_NGX_D3D12_CreateFeature",
    "NVSDK_NGX_D3D12_EvaluateFeature",
    "NVSDK_NGX_D3D12_ReleaseFeature",
    "NVSDK_NGX_D3D12_Shutdown",
    "NVSDK_NGX_D3D12_Shutdown1",
    "NVSDK_NGX_D3D12_GetScratchBufferSize",
    "NVSDK_NGX_D3D12_AllocateParameters",
    "NVSDK_NGX_D3D12_DestroyParameters",
    "NVSDK_NGX_D3D12_GetCapabilityParameters",
    "NVSDK_NGX_D3D12_GetParameters",
    "NVSDK_NGX_D3D12_GetFeatureRequirements",
};

/* The vendor ID of DXGI's first adapter, or 0 when there is none. */
static UINT adapter_vendor(void)
{
    IDXGIFactory1 *factory;
    IDXGIAdapter1 *adapter;
    DXGI_ADAPTER_DESC1 desc;
    UINT vendor = 0;

    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory))) return 0;
    if (SUCCEEDED(IDXGIFactory1_EnumAdapters1(factory, 0, &adapter)))
    {
        if (SUCCEEDED(IDXGIAdapter1_GetDesc1(adapter, &desc))) vendor = desc.VendorId;
        IDXGIAdapter1_Release(adapter);
    }
    IDXGIFactory1_Release(factory);
    return vendor;
}

/* The NGX FullPath into path; FALSE when the value is absent. */
static BOOL ngx_full_path(char *path, DWORD size)
{
    return !RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\NVIDIA Corporation\\Global\\NGXCore",
                         "FullPath", RRF_RT_REG_SZ, NULL, path, &size);
}

/* Each entry point of names that module lacks gets a line; TRUE when it has
 * them all. */
static BOOL has_exports(HMODULE module, const char *const *names, unsigned int count)
{
    unsigned int i, missing = 0;

    for (i = 0; i < count; i++)
    {
        if (GetProcAddress(module, names[i])) continue;
        printf("wine-build smoke test: %s nvngx.dll lacks %s\n", ARCH, names[i]);
        missing++;
    }
    return !missing;
}

/* Load nvngx.dll as the DLSS SDK does when on, by name when off; TRUE when
 * the result is what the mode expects. */
static BOOL check_ngx(BOOL on, const char *dir)
{
    char path[MAX_PATH];
    HMODULE module;
    unsigned int count = sizeof(ngx_exports) / sizeof(ngx_exports[0]);

    if (on)
        snprintf(path, sizeof(path), "%s\\nvngx.dll", dir);
    else
        strcpy(path, "nvngx.dll");
    module = LoadLibraryA(path);
    if (!on)
    {
        DWORD error = GetLastError();
        printf("wine-build smoke test: %s nvngx.dll %s, error %lu\n", ARCH,
               module ? "loads" : "does not load", module ? 0 : error);
        return !module && error == ERROR_DLL_INIT_FAILED;
    }
    if (!module)
    {
        printf("wine-build smoke test: %s cannot load %s, error %lu\n", ARCH, path,
               GetLastError());
        return FALSE;
    }
    if (!has_exports(module, ngx_exports, count)) return FALSE;
    printf("wine-build smoke test: %s %s loads with its %u NGX entry points\n", ARCH, path, count);
    return TRUE;
}

/* NvAPI_Initialize through nvapi_QueryInterface, as a game calls it, when
 * on, and the failed load when off; TRUE when the result is what the mode
 * expects. */
static BOOL check_nvapi(BOOL on)
{
    HMODULE module = LoadLibraryA("nvapi64.dll");
    query_interface_fn query;
    nvapi_initialize_fn initialize;
    int status;

    if (!on)
    {
        DWORD error = GetLastError();
        printf("wine-build smoke test: %s nvapi64.dll %s, error %lu\n", ARCH,
               module ? "loads" : "does not load", module ? 0 : error);
        return !module && error == ERROR_DLL_INIT_FAILED;
    }
    if (!module)
    {
        printf("wine-build smoke test: %s cannot load nvapi64.dll, error %lu\n", ARCH,
               GetLastError());
        return FALSE;
    }
    query = (query_interface_fn)GetProcAddress(module, "nvapi_QueryInterface");
    initialize = query ? (nvapi_initialize_fn)query(NVAPI_INITIALIZE_ID) : NULL;
    if (!initialize)
    {
        printf("wine-build smoke test: %s nvapi64.dll has no NvAPI_Initialize\n", ARCH);
        return FALSE;
    }
    status = initialize();
    printf("wine-build smoke test: %s NvAPI_Initialize returns %d\n", ARCH, status);
    return status == NVAPI_OK;
}

/* WinVerifyTrust with the Authenticode policy, as the DLSS SDK checks
 * nvngx.dll before it loads it. */
static LONG verify_trust(const WCHAR *path)
{
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    WINTRUST_FILE_INFO file = { sizeof(file), path, NULL, NULL };
    WINTRUST_DATA data = { 0 };

    data.cbStruct = sizeof(data);
    data.dwUIChoice = WTD_UI_NONE;
    data.fdwRevocationChecks = WTD_REVOKE_NONE;
    data.dwUnionChoice = WTD_CHOICE_FILE;
    data.pFile = &file;
    return WinVerifyTrust(INVALID_HANDLE_VALUE, &action, &data);
}

/* Writes size bytes of data to path; FALSE when that fails. */
static BOOL write_copy(const WCHAR *path, const BYTE *data, DWORD size)
{
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD written = 0;
    BOOL ok;

    if (file == INVALID_HANDLE_VALUE) return FALSE;
    ok = WriteFile(file, data, size, &written, NULL) && written == size;
    CloseHandle(file);
    return ok;
}

/* The placeholder nvngx.dll in system32, the file the DLSS SDK checks, has a
 * signature that WinVerifyTrust accepts in either mode, so the prefix trusts
 * its certificate whether or not the process asked for the NVIDIA extensions.
 * A copy without the certificate table and one with a byte changed must fail,
 * so the pass comes from the signature. TRUE when all three are as
 * expected. */
static BOOL check_signature(void)
{
    WCHAR path[MAX_PATH], unsigned_copy[MAX_PATH], modified_copy[MAX_PATH], tmp[MAX_PATH];
    IMAGE_DATA_DIRECTORY *security;
    IMAGE_NT_HEADERS64 *nt;
    LONG signed_status, unsigned_status, modified_status;
    HANDLE file;
    DWORD size, read = 0;
    BYTE *data;
    BOOL ok;

    GetSystemDirectoryW(path, MAX_PATH);
    wcscat(path, L"\\nvngx.dll");
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE)
    {
        printf("wine-build smoke test: %s cannot open %ls, error %lu\n", ARCH, path,
               GetLastError());
        return FALSE;
    }
    size = GetFileSize(file, NULL);
    data = HeapAlloc(GetProcessHeap(), 0, size);
    ok = data && ReadFile(file, data, size, &read, NULL) && read == size;
    CloseHandle(file);
    if (!ok) return FALSE;
    nt = (IMAGE_NT_HEADERS64 *)(data + ((IMAGE_DOS_HEADER *)data)->e_lfanew);
    security = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_SECURITY];
    if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || !security->VirtualAddress
        || security->VirtualAddress + security->Size != size)
    {
        printf("wine-build smoke test: %s %ls has no certificate table at its end\n", ARCH, path);
        return FALSE;
    }

    GetTempPathW(MAX_PATH, tmp);
    swprintf(unsigned_copy, MAX_PATH, L"%snvngx-unsigned.dll", tmp);
    swprintf(modified_copy, MAX_PATH, L"%snvngx-modified.dll", tmp);
    signed_status = verify_trust(path);
    data[security->VirtualAddress - 1] ^= 1;
    ok = write_copy(modified_copy, data, size);
    data[security->VirtualAddress - 1] ^= 1;
    size = security->VirtualAddress;
    security->VirtualAddress = security->Size = 0;
    ok &= write_copy(unsigned_copy, data, size);
    unsigned_status = verify_trust(unsigned_copy);
    modified_status = verify_trust(modified_copy);
    DeleteFileW(unsigned_copy);
    DeleteFileW(modified_copy);
    HeapFree(GetProcessHeap(), 0, data);

    printf("wine-build smoke test: %s WinVerifyTrust of %ls 0x%08lx, unsigned copy 0x%08lx, "
           "modified copy 0x%08lx\n", ARCH, path, signed_status, unsigned_status, modified_status);
    return ok && signed_status == ERROR_SUCCESS && unsigned_status == TRUST_E_NOSIGNATURE
        && modified_status == TRUST_E_BAD_DIGEST;
}

/* Microsoft's lists in the certs folder of Wine's data directory, which
 * crypt32 takes only when they verify: TRUE when the local machine's
 * Disallowed store holds a CTL, the disallowed list, and a chain to a root of
 * authroot.p7c that the Root store lacks adds that root to the local
 * machine's AuthRoot store, which takes the root list. */
static BOOL check_trust_lists(void)
{
    WCHAR path[MAX_PATH + 32];
    HCERTSTORE disallowed, roots, root, auth_root;
    PCCERT_CONTEXT cert = NULL, found;
    PCCERT_CHAIN_CONTEXT chain;
    CERT_CHAIN_PARA para = { 0 };
    PCCTL_CONTEXT ctl = NULL;
    unsigned int ctls = 0;
    char name[256] = "none";
    BOOL added = FALSE;
    DWORD len;

    para.cbSize = sizeof(para);
    disallowed = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, CERT_SYSTEM_STORE_LOCAL_MACHINE,
                               L"Disallowed");
    while (disallowed && (ctl = CertEnumCTLsInStore(disallowed, ctl))) ctls++;
    if (disallowed) CertCloseStore(disallowed, 0);

    /* WINEDATADIR is an NT path, \??\<dir>. */
    len = GetEnvironmentVariableW(L"WINEDATADIR", path, MAX_PATH);
    if (!len || len >= MAX_PATH || wcsncmp(path, L"\\??\\", 4))
    {
        printf("wine-build smoke test: %s WINEDATADIR is not an NT path\n", ARCH);
        return FALSE;
    }
    path[1] = '\\';
    wcscat(path, L"\\certs\\authroot.p7c");
    roots = CertOpenStore(CERT_STORE_PROV_FILENAME_W, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, 0,
                          CERT_STORE_OPEN_EXISTING_FLAG | CERT_STORE_READONLY_FLAG, path);
    root = CertOpenSystemStoreW(0, L"Root");
    auth_root = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, CERT_SYSTEM_STORE_LOCAL_MACHINE,
                              L"AuthRoot");
    while (roots && root && auth_root && (cert = CertEnumCertificatesInStore(roots, cert)))
    {
        if ((found = CertFindCertificateInStore(root, X509_ASN_ENCODING, 0, CERT_FIND_EXISTING, cert,
                                                NULL)))
        {
            CertFreeCertificateContext(found);
            continue;
        }
        CertGetNameStringA(cert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, NULL, name, sizeof(name));
        if (CertGetCertificateChain(NULL, cert, NULL, NULL, &para, 0, NULL, &chain))
            CertFreeCertificateChain(chain);
        CertControlStore(auth_root, 0, CERT_STORE_CTRL_RESYNC, NULL);
        if ((found = CertFindCertificateInStore(auth_root, X509_ASN_ENCODING, 0, CERT_FIND_EXISTING,
                                                cert, NULL)))
        {
            CertFreeCertificateContext(found);
            added = TRUE;
        }
        CertFreeCertificateContext(cert);
        break;
    }
    if (auth_root) CertCloseStore(auth_root, 0);
    if (root) CertCloseStore(root, 0);
    if (roots) CertCloseStore(roots, 0);
    printf("wine-build smoke test: %s %u CTLs in the Disallowed store, root list root \"%s\" %s\n",
           ARCH, ctls, name, added ? "added to AuthRoot" : "not added to AuthRoot");
    return ctls && added;
}

/* A signature by a certificate that no trusted root vouches for: TRUE when
 * WinVerifyTrust rejects the file at path with CERT_E_UNTRUSTEDROOT. */
static BOOL check_untrusted_signer(const char *path)
{
    WCHAR pathW[MAX_PATH];
    LONG status;

    MultiByteToWideChar(CP_ACP, 0, path, -1, pathW, MAX_PATH);
    status = verify_trust(pathW);
    printf("wine-build smoke test: %s WinVerifyTrust of %s, signed by an untrusted key, "
           "0x%08lx\n", ARCH, path, status);
    return status == CERT_E_UNTRUSTEDROOT;
}

/* A feature of module's DLSS Super Resolution for an API ("D3D11" or
 * "D3D12") and its parameters without the textures; FALSE when it is not
 * offered or not created. */
struct dlss
{
    ngx_parameters *parameters;
    unsigned int *handle;
    ngx_evaluate_fn evaluate;
    ngx_release_fn release;
    ngx_destroy_parameters_fn destroy;
};

static FARPROC ngx_proc(HMODULE module, const char *api, const char *name)
{
    char full[64];

    snprintf(full, sizeof(full), "NVSDK_NGX_%s_%s", api, name);
    return GetProcAddress(module, full);
}

static BOOL create_dlss(HMODULE module, const char *api, void *context, struct dlss *dlss)
{
    ngx_get_parameters_fn capabilities, allocate;
    ngx_create_fn create;
    ngx_parameters *offered = NULL;
    unsigned int available = 0;
    int result;

    capabilities = (ngx_get_parameters_fn)(void *)ngx_proc(module, api, "GetCapabilityParameters");
    allocate = (ngx_get_parameters_fn)(void *)ngx_proc(module, api, "AllocateParameters");
    create = (ngx_create_fn)(void *)ngx_proc(module, api, "CreateFeature");
    dlss->evaluate = (ngx_evaluate_fn)(void *)ngx_proc(module, api, "EvaluateFeature");
    dlss->release = (ngx_release_fn)(void *)ngx_proc(module, api, "ReleaseFeature");
    dlss->destroy = (ngx_destroy_parameters_fn)(void *)ngx_proc(module, api, "DestroyParameters");

    if (capabilities(&offered) != NGX_SUCCESS || !offered) return FALSE;
    offered->vtbl->get_uint(offered, "SuperSampling.Available", &available);
    dlss->destroy(offered);
    if (!available)
    {
        printf("wine-build smoke test: %s %s DLSS is not offered\n", ARCH, api);
        return FALSE;
    }
    if (allocate(&dlss->parameters) != NGX_SUCCESS || !dlss->parameters) return FALSE;
    dlss->parameters->vtbl->set_uint(dlss->parameters, "Width", RENDER_WIDTH);
    dlss->parameters->vtbl->set_uint(dlss->parameters, "Height", RENDER_HEIGHT);
    dlss->parameters->vtbl->set_uint(dlss->parameters, "OutWidth", OUT_WIDTH);
    dlss->parameters->vtbl->set_uint(dlss->parameters, "OutHeight", OUT_HEIGHT);
    dlss->parameters->vtbl->set_uint(dlss->parameters, "DLSS.Render.Subrect.Dimensions.Width", RENDER_WIDTH);
    dlss->parameters->vtbl->set_uint(dlss->parameters, "DLSS.Render.Subrect.Dimensions.Height", RENDER_HEIGHT);
    dlss->parameters->vtbl->set_int(dlss->parameters, "DLSS.Feature.Create.Flags", NGX_DLSS_FLAG_MV_LOWRES);
    result = create(context, NGX_FEATURE_SUPERSAMPLING, dlss->parameters, &dlss->handle);
    if (result == NGX_SUCCESS && dlss->handle) return TRUE;
    printf("wine-build smoke test: %s NVSDK_NGX_%s_CreateFeature returns %#x\n", ARCH, api, result);
    dlss->destroy(dlss->parameters);
    return FALSE;
}

/* TRUE when the outer quarters of a picture of OUT_WIDTH by OUT_HEIGHT have
 * the color of their half of the frame. */
static BOOL check_picture(const char *api, const BYTE *bits, UINT pitch)
{
    unsigned int x, y, c, wrong = 0;

    for (y = 0; y < OUT_HEIGHT; y++)
        for (x = 0; x < OUT_WIDTH; x++)
        {
            const BYTE *texel = bits + y * pitch + 4 * x;
            if (x >= OUT_WIDTH / 4 && x < OUT_WIDTH - OUT_WIDTH / 4) continue;
            for (c = 0; c < 3; c++)
                if (abs(texel[c] - halves[x >= OUT_WIDTH / 2][c]) > 2)
                {
                    if (!wrong++)
                        printf("wine-build smoke test: %s %s DLSS texel %u,%u is %u,%u,%u\n", ARCH, api,
                               x, y, texel[0], texel[1], texel[2]);
                    break;
                }
        }
    printf("wine-build smoke test: %s %s DLSS of %ux%u to %ux%u, %u wrong texels\n", ARCH, api,
           RENDER_WIDTH, RENDER_HEIGHT, OUT_WIDTH, OUT_HEIGHT, wrong);
    return !wrong;
}

static ID3D11Texture2D *texture11(ID3D11Device *device, DXGI_FORMAT format, UINT width, UINT height,
                                  UINT bind, const void *data, UINT pitch)
{
    D3D11_TEXTURE2D_DESC desc = { width, height, 1, 1, format, { 1, 0 }, D3D11_USAGE_DEFAULT, bind };
    D3D11_SUBRESOURCE_DATA initial = { data, pitch };
    ID3D11Texture2D *texture = NULL;

    if (!bind)
    {
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    }
    ID3D11Device_CreateTexture2D(device, &desc, data ? &initial : NULL, &texture);
    return texture;
}

/* DLSS Super Resolution on a D3D11 device; TRUE when the picture is right. */
static BOOL check_dlss_d3d11(HMODULE module, ID3D11Device *device, ID3D11DeviceContext *context)
{
    static BYTE color[RENDER_HEIGHT][RENDER_WIDTH][4];
    static float depth[RENDER_HEIGHT][RENDER_WIDTH];
    static const float motion[RENDER_HEIGHT][RENDER_WIDTH];
    ID3D11Texture2D *inputs[3], *output, *staging;
    D3D11_MAPPED_SUBRESOURCE mapped;
    struct dlss dlss;
    unsigned int x, y, i;
    BOOL ok = TRUE;

    for (y = 0; y < RENDER_HEIGHT; y++)
        for (x = 0; x < RENDER_WIDTH; x++)
        {
            memcpy(color[y][x], halves[x >= RENDER_WIDTH / 2], 4);
            depth[y][x] = 0.5f;
        }
    inputs[0] = texture11(device, DXGI_FORMAT_R8G8B8A8_UNORM, RENDER_WIDTH, RENDER_HEIGHT,
                          D3D11_BIND_SHADER_RESOURCE, color, sizeof(color[0]));
    inputs[1] = texture11(device, DXGI_FORMAT_R32_FLOAT, RENDER_WIDTH, RENDER_HEIGHT,
                          D3D11_BIND_SHADER_RESOURCE, depth, sizeof(depth[0]));
    inputs[2] = texture11(device, DXGI_FORMAT_R16G16_FLOAT, RENDER_WIDTH, RENDER_HEIGHT,
                          D3D11_BIND_SHADER_RESOURCE, motion, sizeof(motion[0]));
    output = texture11(device, DXGI_FORMAT_R8G8B8A8_UNORM, OUT_WIDTH, OUT_HEIGHT,
                       D3D11_BIND_UNORDERED_ACCESS, NULL, 0);
    staging = texture11(device, DXGI_FORMAT_R8G8B8A8_UNORM, OUT_WIDTH, OUT_HEIGHT, 0, NULL, 0);
    if (!inputs[0] || !inputs[1] || !inputs[2] || !output || !staging)
    {
        printf("wine-build smoke test: %s no D3D11 textures for DLSS\n", ARCH);
        return FALSE;
    }
    if (!create_dlss(module, "D3D11", context, &dlss)) return FALSE;
    dlss.parameters->vtbl->set_d3d11(dlss.parameters, "Color", (ID3D11Resource *)inputs[0]);
    dlss.parameters->vtbl->set_d3d11(dlss.parameters, "Depth", (ID3D11Resource *)inputs[1]);
    dlss.parameters->vtbl->set_d3d11(dlss.parameters, "MotionVectors", (ID3D11Resource *)inputs[2]);
    dlss.parameters->vtbl->set_d3d11(dlss.parameters, "Output", (ID3D11Resource *)output);
    for (i = 0; i < DLSS_FRAMES; i++)
    {
        dlss.parameters->vtbl->set_int(dlss.parameters, "Reset", !i);
        ok &= dlss.evaluate(context, dlss.handle, dlss.parameters, NULL) == NGX_SUCCESS;
    }
    if (!ok) printf("wine-build smoke test: %s NVSDK_NGX_D3D11_EvaluateFeature failed\n", ARCH);
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)output);
    if (SUCCEEDED(ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &mapped)))
    {
        ok &= check_picture("D3D11", mapped.pData, mapped.RowPitch);
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
    }
    else
        ok = FALSE;
    ok &= dlss.release(dlss.handle) == NGX_SUCCESS;
    dlss.destroy(dlss.parameters);
    for (i = 0; i < 3; i++) ID3D11Texture2D_Release(inputs[i]);
    ID3D11Texture2D_Release(output);
    ID3D11Texture2D_Release(staging);
    return ok;
}

static void transition(ID3D12GraphicsCommandList *list, ID3D12Resource *resource,
                       D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier = { D3D12_RESOURCE_BARRIER_TYPE_TRANSITION };

    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
}

/* DLSS Super Resolution on a D3D12 device; TRUE when the picture is right. The
 * inputs are cleared to their contents, the colors each in its half. */
static BOOL check_dlss_d3d12(HMODULE module, ID3D12Device *device)
{
    static const DXGI_FORMAT formats[4] = { DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R32_FLOAT,
                                            DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R8G8B8A8_UNORM };
    static const char *const names[4] = { "Color", "Depth", "MotionVectors", "Output" };
    static const float clears[3][4] = { { 0 }, { 0.5f, 0.5f, 0.5f, 0.5f }, { 0 } };
    const D3D12_RESOURCE_STATES input = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const UINT pitch = OUT_WIDTH * 4;
    D3D12_COMMAND_QUEUE_DESC queue_desc = { D3D12_COMMAND_LIST_TYPE_DIRECT };
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = { D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 3 };
    D3D12_HEAP_PROPERTIES heap = { D3D12_HEAP_TYPE_DEFAULT }, readback_heap = { D3D12_HEAP_TYPE_READBACK };
    D3D12_RESOURCE_DESC desc = { D3D12_RESOURCE_DIMENSION_TEXTURE2D };
    D3D12_TEXTURE_COPY_LOCATION from = { 0 }, to = { 0 };
    D3D12_CPU_DESCRIPTOR_HANDLE rtv;
    ID3D12Resource *textures[4] = { NULL }, *readback = NULL;
    ID3D12GraphicsCommandList *list = NULL;
    ID3D12CommandAllocator *allocator = NULL;
    ID3D12DescriptorHeap *rtvs = NULL;
    ID3D12CommandQueue *queue = NULL;
    ID3D12Fence *fence = NULL;
    struct dlss dlss;
    unsigned int i, c;
    HANDLE event;
    void *bits;
    UINT step;
    BOOL ok = TRUE;

    ID3D12Device_CreateCommandQueue(device, &queue_desc, &IID_ID3D12CommandQueue, (void **)&queue);
    ID3D12Device_CreateCommandAllocator(device, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator,
                                        (void **)&allocator);
    if (allocator)
        ID3D12Device_CreateCommandList(device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, NULL,
                                       &IID_ID3D12GraphicsCommandList, (void **)&list);
    ID3D12Device_CreateFence(device, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&fence);
    ID3D12Device_CreateDescriptorHeap(device, &heap_desc, &IID_ID3D12DescriptorHeap, (void **)&rtvs);
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    for (i = 0; i < 4; i++)
    {
        desc.Width = i == 3 ? OUT_WIDTH : RENDER_WIDTH;
        desc.Height = i == 3 ? OUT_HEIGHT : RENDER_HEIGHT;
        desc.Format = formats[i];
        desc.Flags = i == 3 ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        ID3D12Device_CreateCommittedResource(device, &heap, D3D12_HEAP_FLAG_NONE, &desc,
                                             i == 3 ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS
                                                    : D3D12_RESOURCE_STATE_RENDER_TARGET,
                                             NULL, &IID_ID3D12Resource, (void **)&textures[i]);
    }
    memset(&desc, 0, sizeof(desc));
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = pitch * OUT_HEIGHT;
    desc.Height = desc.DepthOrArraySize = desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Device_CreateCommittedResource(device, &readback_heap, D3D12_HEAP_FLAG_NONE, &desc,
                                         D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                         (void **)&readback);
    if (!queue || !list || !fence || !rtvs || !textures[0] || !textures[1] || !textures[2] || !textures[3]
        || !readback)
    {
        printf("wine-build smoke test: %s no D3D12 objects for DLSS\n", ARCH);
        return FALSE;
    }

    step = ID3D12Device_GetDescriptorHandleIncrementSize(device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    rtv = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(rtvs);
    for (i = 0; i < 3; i++, rtv.ptr += step)
    {
        ID3D12Device_CreateRenderTargetView(device, textures[i], NULL, rtv);
        if (!i)
            for (c = 0; c < 2; c++)
            {
                const float color[4] = { halves[c][0] / 255.0f, halves[c][1] / 255.0f, halves[c][2] / 255.0f, 1 };
                const D3D12_RECT half = { c * RENDER_WIDTH / 2, 0, (c + 1) * RENDER_WIDTH / 2, RENDER_HEIGHT };
                ID3D12GraphicsCommandList_ClearRenderTargetView(list, rtv, color, 1, &half);
            }
        else
            ID3D12GraphicsCommandList_ClearRenderTargetView(list, rtv, clears[i], 0, NULL);
        transition(list, textures[i], D3D12_RESOURCE_STATE_RENDER_TARGET, input);
    }

    if (!create_dlss(module, "D3D12", list, &dlss)) return FALSE;
    for (i = 0; i < 4; i++) dlss.parameters->vtbl->set_d3d12(dlss.parameters, names[i], textures[i]);
    for (i = 0; i < DLSS_FRAMES; i++)
    {
        dlss.parameters->vtbl->set_int(dlss.parameters, "Reset", !i);
        ok &= dlss.evaluate(list, dlss.handle, dlss.parameters, NULL) == NGX_SUCCESS;
    }
    if (!ok) printf("wine-build smoke test: %s NVSDK_NGX_D3D12_EvaluateFeature failed\n", ARCH);

    transition(list, textures[3], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    from.pResource = textures[3];
    to.pResource = readback;
    to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    to.PlacedFootprint.Footprint.Format = formats[3];
    to.PlacedFootprint.Footprint.Width = OUT_WIDTH;
    to.PlacedFootprint.Footprint.Height = OUT_HEIGHT;
    to.PlacedFootprint.Footprint.Depth = 1;
    to.PlacedFootprint.Footprint.RowPitch = pitch;
    ID3D12GraphicsCommandList_CopyTextureRegion(list, &to, 0, 0, 0, &from, NULL);
    ok &= SUCCEEDED(ID3D12GraphicsCommandList_Close(list));
    ID3D12CommandQueue_ExecuteCommandLists(queue, 1, (ID3D12CommandList **)&list);
    ID3D12CommandQueue_Signal(queue, fence, 1);
    event = CreateEventA(NULL, FALSE, FALSE, NULL);
    ID3D12Fence_SetEventOnCompletion(fence, 1, event);
    if (WaitForSingleObject(event, 10000) != WAIT_OBJECT_0)
    {
        printf("wine-build smoke test: %s the D3D12 DLSS frames did not finish within 10 seconds\n", ARCH);
        return FALSE;
    }
    CloseHandle(event);
    if (SUCCEEDED(ID3D12Resource_Map(readback, 0, NULL, &bits)))
    {
        ok &= check_picture("D3D12", bits, pitch);
        ID3D12Resource_Unmap(readback, 0, NULL);
    }
    else
        ok = FALSE;
    ok &= dlss.release(dlss.handle) == NGX_SUCCESS;
    dlss.destroy(dlss.parameters);
    for (i = 0; i < 4; i++) ID3D12Resource_Release(textures[i]);
    ID3D12Resource_Release(readback);
    ID3D12DescriptorHeap_Release(rtvs);
    ID3D12Fence_Release(fence);
    ID3D12GraphicsCommandList_Release(list);
    ID3D12CommandAllocator_Release(allocator);
    ID3D12CommandQueue_Release(queue);
    return ok;
}

/* NVSDK_NGX_D3D11_Init of module with a hardware D3D11 device on the
 * default adapter, and DLSS on it; TRUE when both succeed. */
static BOOL check_ngx_d3d11(HMODULE module, const WCHAR *data_path)
{
    ngx_d3d11_init_fn init = (ngx_d3d11_init_fn)(void *)GetProcAddress(module, "NVSDK_NGX_D3D11_Init");
    ID3D11DeviceContext *context;
    ID3D11Device *device;
    HRESULT hr;
    int result;
    BOOL ok;

    if (!init) return FALSE;
    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION,
                           &device, NULL, &context);
    if (FAILED(hr))
    {
        printf("wine-build smoke test: %s D3D11CreateDevice failed, %#lx\n", ARCH, hr);
        return FALSE;
    }
    result = init(NGX_APP_ID, data_path, device, NULL, NGX_SDK_VERSION);
    printf("wine-build smoke test: %s NVSDK_NGX_D3D11_Init with a D3D11 device returns %#x\n", ARCH,
           result);
    ok = result == NGX_SUCCESS && check_dlss_d3d11(module, device, context);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    return ok;
}

/* A D3D12 device on the default adapter, or NULL. */
static ID3D12Device *create_d3d12_device(void)
{
    PFN_D3D12_CREATE_DEVICE create_device;
    ID3D12Device *device;
    HMODULE d3d12;
    HRESULT hr;

    if (!(d3d12 = LoadLibraryA("d3d12.dll"))
        || !(create_device = (PFN_D3D12_CREATE_DEVICE)(void *)GetProcAddress(d3d12, "D3D12CreateDevice")))
    {
        printf("wine-build smoke test: %s cannot load d3d12.dll, error %lu\n", ARCH, GetLastError());
        return NULL;
    }
    if (SUCCEEDED(hr = create_device(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&device)))
        return device;
    printf("wine-build smoke test: %s D3D12CreateDevice failed, %#lx\n", ARCH, hr);
    return NULL;
}

/* The D3D12 entry points of module, and NVSDK_NGX_D3D12_Init with a D3D12
 * device on the default adapter, and DLSS on it; TRUE when it has them all
 * and both succeed. */
static BOOL check_ngx_d3d12(HMODULE module, const WCHAR *data_path)
{
    ngx_d3d12_init_fn init;
    ID3D12Device *device;
    int result;
    BOOL ok;

    if (!has_exports(module, ngx_d3d12_exports,
                     sizeof(ngx_d3d12_exports) / sizeof(ngx_d3d12_exports[0])))
        return FALSE;
    init = (ngx_d3d12_init_fn)(void *)GetProcAddress(module, "NVSDK_NGX_D3D12_Init");
    if (!(device = create_d3d12_device())) return FALSE;
    result = init(NGX_APP_ID, data_path, device, NULL, NGX_SDK_VERSION);
    printf("wine-build smoke test: %s NVSDK_NGX_D3D12_Init with a D3D12 device returns %#x\n", ARCH,
           result);
    ok = result == NGX_SUCCESS && check_dlss_d3d12(module, device);
    ID3D12Device_Release(device);
    return ok;
}

/* The vendor ID of the adapter that has the LUID of a D3D12 device, or 0. */
static UINT d3d12_adapter_vendor(void)
{
    ID3D12Device *device = create_d3d12_device();
    IDXGIFactory4 *factory;
    IDXGIAdapter1 *adapter;
    DXGI_ADAPTER_DESC1 desc;
    UINT vendor = 0;

    if (!device) return 0;
    if (SUCCEEDED(CreateDXGIFactory1(&IID_IDXGIFactory4, (void **)&factory)))
    {
        if (SUCCEEDED(IDXGIFactory4_EnumAdapterByLuid(factory, ID3D12Device_GetAdapterLuid(device),
                                                      &IID_IDXGIAdapter1, (void **)&adapter)))
        {
            if (SUCCEEDED(IDXGIAdapter1_GetDesc1(adapter, &desc))) vendor = desc.VendorId;
            IDXGIAdapter1_Release(adapter);
        }
        IDXGIFactory4_Release(factory);
    }
    ID3D12Device_Release(device);
    return vendor;
}

/* NGX's initialisation and DLSS with a device of each API in apis ("d3d11" or
 * "d3d11,d3d12"), through the nvngx.dll in dir that check_ngx loaded; TRUE
 * when each succeeds. */
static BOOL check_ngx_devices(const char *apis, const char *dir)
{
    char path[MAX_PATH];
    WCHAR data_path[MAX_PATH];
    HMODULE module;
    BOOL ok = TRUE;

    snprintf(path, sizeof(path), "%s\\nvngx.dll", dir);
    if (!(module = GetModuleHandleA(path))) return FALSE;
    GetTempPathW(MAX_PATH, data_path);
    if (strstr(apis, "d3d11")) ok &= check_ngx_d3d11(module, data_path);
    if (strstr(apis, "d3d12")) ok &= check_ngx_d3d12(module, data_path);
    return ok;
}

int main(int argc, char **argv)
{
    char dir[MAX_PATH];
    BOOL on, has_path, ngx_loaded, ok = TRUE;
    UINT vendor;

    if ((argc != 3 && argc != 4) || (strcmp(argv[1], "on") && strcmp(argv[1], "off")))
    {
        printf("usage: nvext.exe on|off <nvngx.dll signed by an untrusted key> [d3d11|d3d11,d3d12]\n");
        return 2;
    }
    on = !strcmp(argv[1], "on");

    vendor = adapter_vendor();
    printf("wine-build smoke test: %s adapter vendor 0x%04x\n", ARCH, vendor);
    ok &= vendor == (on ? NVIDIA_VENDOR : APPLE_VENDOR);
    if (argc == 4 && strstr(argv[3], "d3d12"))
    {
        vendor = d3d12_adapter_vendor();
        printf("wine-build smoke test: %s vendor 0x%04x of the D3D12 device's adapter\n", ARCH, vendor);
        ok &= vendor == (on ? NVIDIA_VENDOR : APPLE_VENDOR);
    }

    has_path = ngx_full_path(dir, sizeof(dir));
    printf("wine-build smoke test: %s NGXCore FullPath %s\n", ARCH, has_path ? dir : "absent");
    ok &= has_path && !_stricmp(dir, "C:\\Windows\\System32");

    ngx_loaded = check_ngx(on, has_path ? dir : "");
    ok &= ngx_loaded;
    if (on && ngx_loaded && argc == 4) ok &= check_ngx_devices(argv[3], dir);
    ok &= check_nvapi(on);
    ok &= check_signature();
    ok &= check_untrusted_signer(argv[2]);
    ok &= check_trust_lists();
    if (!ok) return 1;
    printf("wine-build smoke test: %s nvext %s ok\n", ARCH, argv[1]);
    return 0;
}
