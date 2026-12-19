/* The console program bundle-wine.sh runs, for x86_64 and aarch64, to test
 * the NVIDIA extensions of DXMT and of Mullion, which the compatdb key nvext
 * turns on. An optional first argument names the dxgi tree the run got,
 * "dxmt" (the default) or "mullion"; the arguments after it are the mode,
 * the untrusted copy and the APIs below. The mode says whether the run's
 * rule turned the extensions on ("on") or the process has no rule for them
 * ("off"), and it checks what the tree does in either case:
 *
 *   - the vendor ID of DXGI's first adapter: NVIDIA's (0x10de) on; off,
 *     Apple's (0x106b) on DXMT and AMD's (0x1002) on Mullion, whose default
 *     is a PC vendor because some games exit on any other;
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
 *     DLSS SDK calls them once it has loaded nvngx.dll;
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
 *     verifies and applies both;
 *   - the Root stores of the user and of the machine: neither holds a
 *     certificate named after Mullion, whose own dxgi.dll would add its
 *     signing certificate there, where it would be trusted for everything.
 *
 * It prints a line for each, then "<arch> nvext <mode> ok" when each was as
 * expected, and exits with 1 otherwise. */

#define COBJMACROS
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>
#include <initguid.h>
#include <dxgi.h>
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
#define AMD_VENDOR 0x1002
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

/* NVSDK_NGX_D3D11_Init of module with a hardware D3D11 device on the
 * default adapter; TRUE when it succeeds. */
static BOOL check_ngx_d3d11(HMODULE module, const WCHAR *data_path)
{
    ngx_d3d11_init_fn init = (ngx_d3d11_init_fn)(void *)GetProcAddress(module, "NVSDK_NGX_D3D11_Init");
    ID3D11Device *device;
    HRESULT hr;
    int result;

    if (!init) return FALSE;
    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION,
                           &device, NULL, NULL);
    if (FAILED(hr))
    {
        printf("wine-build smoke test: %s D3D11CreateDevice failed, %#lx\n", ARCH, hr);
        return FALSE;
    }
    result = init(NGX_APP_ID, data_path, device, NULL, NGX_SDK_VERSION);
    printf("wine-build smoke test: %s NVSDK_NGX_D3D11_Init with a D3D11 device returns %#x\n", ARCH,
           result);
    ID3D11Device_Release(device);
    return result == NGX_SUCCESS;
}

/* The D3D12 entry points of module, and NVSDK_NGX_D3D12_Init with a D3D12
 * device on the default adapter; TRUE when it has them all and that
 * succeeds. */
static BOOL check_ngx_d3d12(HMODULE module, const WCHAR *data_path)
{
    PFN_D3D12_CREATE_DEVICE create_device;
    ngx_d3d12_init_fn init;
    ID3D12Device *device;
    HMODULE d3d12;
    HRESULT hr;
    int result;

    if (!has_exports(module, ngx_d3d12_exports,
                     sizeof(ngx_d3d12_exports) / sizeof(ngx_d3d12_exports[0])))
        return FALSE;
    init = (ngx_d3d12_init_fn)(void *)GetProcAddress(module, "NVSDK_NGX_D3D12_Init");
    if (!(d3d12 = LoadLibraryA("d3d12.dll"))
        || !(create_device = (PFN_D3D12_CREATE_DEVICE)(void *)GetProcAddress(d3d12, "D3D12CreateDevice")))
    {
        printf("wine-build smoke test: %s cannot load d3d12.dll, error %lu\n", ARCH, GetLastError());
        return FALSE;
    }
    if (FAILED(hr = create_device(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&device)))
    {
        printf("wine-build smoke test: %s D3D12CreateDevice failed, %#lx\n", ARCH, hr);
        return FALSE;
    }
    result = init(NGX_APP_ID, data_path, device, NULL, NGX_SDK_VERSION);
    printf("wine-build smoke test: %s NVSDK_NGX_D3D12_Init with a D3D12 device returns %#x\n", ARCH,
           result);
    ID3D12Device_Release(device);
    return result == NGX_SUCCESS;
}

/* NGX's initialisation with a device of each API in apis ("d3d11" or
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

/* The certificates in the Root store at location whose subject or issuer
 * names Mullion; each gets a line. Returns how many there are, or -1 when the
 * store does not open. */
static int mullion_roots(DWORD location, const char *label)
{
    PCCERT_CONTEXT cert = NULL;
    HCERTSTORE store;
    char subject[256], issuer[256];
    int found = 0, total = 0;

    if (!(store = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, location | CERT_STORE_READONLY_FLAG,
                                L"Root")))
    {
        printf("wine-build smoke test: %s cannot open the %s Root store, error %lu\n", ARCH, label,
               GetLastError());
        return -1;
    }
    while ((cert = CertEnumCertificatesInStore(store, cert)))
    {
        total++;
        CertGetNameStringA(cert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, NULL, subject, sizeof(subject));
        CertGetNameStringA(cert, CERT_NAME_SIMPLE_DISPLAY_TYPE, CERT_NAME_ISSUER_FLAG, NULL, issuer,
                           sizeof(issuer));
        if (!strstr(subject, "Mullion") && !strstr(issuer, "Mullion")) continue;
        printf("wine-build smoke test: %s the %s Root store holds \"%s\"\n", ARCH, label, subject);
        found++;
    }
    CertCloseStore(store, 0);
    printf("wine-build smoke test: %s %d certificates in the %s Root store, %d of Mullion\n", ARCH,
           total, label, found);
    return found;
}

int main(int argc, char **argv)
{
    char dir[MAX_PATH];
    BOOL on, on_mullion = FALSE, has_path, ngx_loaded, ok = TRUE;
    UINT vendor;

    if (argc > 1 && (!strcmp(argv[1], "dxmt") || !strcmp(argv[1], "mullion")))
    {
        on_mullion = !strcmp(argv[1], "mullion");
        argc--;
        argv++;
    }
    if ((argc != 3 && argc != 4) || (strcmp(argv[1], "on") && strcmp(argv[1], "off")))
    {
        printf("usage: nvext.exe [dxmt|mullion] on|off <nvngx.dll signed by an untrusted key> [d3d11|d3d11,d3d12]\n");
        return 2;
    }
    on = !strcmp(argv[1], "on");

    vendor = adapter_vendor();
    printf("wine-build smoke test: %s adapter vendor 0x%04x\n", ARCH, vendor);
    ok &= vendor == (on ? NVIDIA_VENDOR : on_mullion ? AMD_VENDOR : APPLE_VENDOR);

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
    ok &= !mullion_roots(CERT_SYSTEM_STORE_CURRENT_USER, "user's");
    ok &= !mullion_roots(CERT_SYSTEM_STORE_LOCAL_MACHINE, "machine's");
    if (!ok) return 1;
    printf("wine-build smoke test: %s nvext %s ok\n", ARCH, argv[1]);
    return 0;
}
