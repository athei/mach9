/* The console program bundle-wine.sh runs, for x86_64 and aarch64, to test
 * DXMT's NVIDIA extensions, which the compatdb key nvext turns on. Its
 * argument says whether the run's rule turned them on ("on") or the process
 * has no rule for them ("off"), and it checks what DXMT does in either case:
 *
 *   - the vendor ID of DXGI's first adapter: NVIDIA's (0x10de) on, Apple's
 *     (0x106b) off;
 *   - HKLM\SOFTWARE\NVIDIA Corporation\Global\NGXCore's FullPath, where the
 *     DLSS SDK looks for nvngx.dll: C:\Windows\System32 on, and still there
 *     off, after an "on" run in the same prefix wrote it, since a process
 *     without the extensions leaves it to the games that have them;
 *   - nvngx.dll: loads from that directory with every NVSDK_NGX_ entry point
 *     DXMT implements on, fails its initialisation (ERROR_DLL_INIT_FAILED)
 *     off;
 *   - nvapi64.dll: loads on, and NvAPI_Initialize, which a game reaches
 *     through nvapi_QueryInterface, returns NVAPI_OK; fails its
 *     initialisation off;
 *   - the Authenticode signature of system32's nvngx.dll: accepted by
 *     WinVerifyTrust and made by a certificate the prefix trusts, in either
 *     mode, while a copy without it or with a changed byte is rejected.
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

typedef void *(__cdecl *query_interface_fn)(unsigned int id);
typedef int (__cdecl *nvapi_initialize_fn)(void);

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

/* Load nvngx.dll as the DLSS SDK does when on, by name when off; TRUE when
 * the result is what the mode expects. */
static BOOL check_ngx(BOOL on, const char *dir)
{
    char path[MAX_PATH];
    HMODULE module;
    unsigned int i, missing = 0;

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
    for (i = 0; i < sizeof(ngx_exports) / sizeof(ngx_exports[0]); i++)
    {
        if (GetProcAddress(module, ngx_exports[i])) continue;
        printf("wine-build smoke test: %s nvngx.dll lacks %s\n", ARCH, ngx_exports[i]);
        missing++;
    }
    if (!missing)
        printf("wine-build smoke test: %s %s loads with its %u NGX entry points\n", ARCH, path,
               i);
    return !missing;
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

/* The Authenticode chain policy for the certificate that signed path, built
 * with the default chain engine, which trusts the prefix's Root store: 0 when
 * the signer chains to a trusted root. WinVerifyTrust alone does not show
 * that in Wine, which accepts a signature by an untrusted certificate
 * (athei/mach9#330). */
static LONG chain_policy(const WCHAR *path)
{
    CERT_CHAIN_POLICY_STATUS status = { sizeof(status) };
    CERT_CHAIN_POLICY_PARA policy = { sizeof(policy) };
    CERT_CHAIN_PARA para = { sizeof(para) };
    PCCERT_CHAIN_CONTEXT chain;
    CMSG_SIGNER_INFO *signer;
    PCCERT_CONTEXT cert;
    HCERTSTORE store;
    HCRYPTMSG msg;
    CERT_INFO info;
    DWORD size = 0;
    LONG error;

    if (!CryptQueryObject(CERT_QUERY_OBJECT_FILE, path, CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED,
                          CERT_QUERY_FORMAT_FLAG_BINARY, 0, NULL, NULL, NULL, &store, &msg, NULL))
        return GetLastError();
    CryptMsgGetParam(msg, CMSG_SIGNER_INFO_PARAM, 0, NULL, &size);
    signer = HeapAlloc(GetProcessHeap(), 0, size);
    if (!signer || !CryptMsgGetParam(msg, CMSG_SIGNER_INFO_PARAM, 0, signer, &size))
        return GetLastError();
    info.Issuer = signer->Issuer;
    info.SerialNumber = signer->SerialNumber;
    cert = CertFindCertificateInStore(store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, 0,
                                      CERT_FIND_SUBJECT_CERT, &info, NULL);
    if (!cert) return GetLastError();
    if (!CertGetCertificateChain(NULL, cert, NULL, store, &para, 0, NULL, &chain))
        return GetLastError();
    error = CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_AUTHENTICODE, chain, &policy, &status)
        ? (LONG)status.dwError : (LONG)GetLastError();
    CertFreeCertificateChain(chain);
    CertFreeCertificateContext(cert);
    HeapFree(GetProcessHeap(), 0, signer);
    CryptMsgClose(msg);
    CertCloseStore(store, 0);
    return error;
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
 * signature that WinVerifyTrust accepts in either mode, by a certificate the
 * prefix trusts whether or not the process asked for the NVIDIA extensions
 * (chain_policy). A copy without the certificate table and one with a byte
 * changed must fail, so the pass comes from the signature. TRUE when all four
 * are as expected. */
static BOOL check_signature(void)
{
    WCHAR path[MAX_PATH], unsigned_copy[MAX_PATH], modified_copy[MAX_PATH], tmp[MAX_PATH];
    IMAGE_DATA_DIRECTORY *security;
    IMAGE_NT_HEADERS64 *nt;
    LONG signed_status, unsigned_status, modified_status, policy_status;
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
    policy_status = chain_policy(path);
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
           "modified copy 0x%08lx; signer chain policy 0x%08lx\n", ARCH, path, signed_status,
           unsigned_status, modified_status, policy_status);
    return ok && signed_status == ERROR_SUCCESS && unsigned_status == TRUST_E_NOSIGNATURE
        && modified_status == TRUST_E_BAD_DIGEST && policy_status == ERROR_SUCCESS;
}

int main(int argc, char **argv)
{
    char dir[MAX_PATH];
    BOOL on, has_path, ok = TRUE;
    UINT vendor;

    if (argc != 2 || (strcmp(argv[1], "on") && strcmp(argv[1], "off")))
    {
        printf("usage: nvext.exe on|off\n");
        return 2;
    }
    on = !strcmp(argv[1], "on");

    vendor = adapter_vendor();
    printf("wine-build smoke test: %s adapter vendor 0x%04x\n", ARCH, vendor);
    ok &= vendor == (on ? NVIDIA_VENDOR : APPLE_VENDOR);

    has_path = ngx_full_path(dir, sizeof(dir));
    printf("wine-build smoke test: %s NGXCore FullPath %s\n", ARCH, has_path ? dir : "absent");
    ok &= has_path && !_stricmp(dir, "C:\\Windows\\System32");

    ok &= check_ngx(on, has_path ? dir : "");
    ok &= check_nvapi(on);
    ok &= check_signature();
    if (!ok) return 1;
    printf("wine-build smoke test: %s nvext %s ok\n", ARCH, argv[1]);
    return 0;
}
