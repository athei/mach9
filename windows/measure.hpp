// What the Direct3D programs of this directory share: the lines that name
// what a run measured on, the HLSL compiler and tallies.
//
// Lines that start with # describe the machine. All others are results, so
//
//   diff -I '^#' results/<program>.txt <output of a run on the bundle>
//
// shows where the bundle differs from Windows.
#pragma once
#define WIN32_LEAN_AND_MEAN
// COM methods that return a structure do it through a pointer, as MSVC does.
#define WIDL_EXPLICIT_AGGREGATE_RETURNS
#include <windows.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <fcntl.h>
#include <io.h>
#include <wrl/client.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

// Exit codes: 0 the controls hold, 1 a control failed, so the other values
// prove nothing, 2 the run could not measure.
enum { CONTROLS_HOLD = 0, CONTROL_FAILED = 1, NOT_MEASURED = 2 };

[[noreturn]] inline void stop(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    printf("not run: ");
    vprintf(format, args);
    printf("\n");
    va_end(args);
    fflush(stdout);
    exit(NOT_MEASURED);
}

#define CHECK(call)                                                                                \
    do {                                                                                           \
        const HRESULT hr_ = (call);                                                                \
        if (FAILED(hr_)) stop("%s failed, %#lx", #call, hr_);                                      \
    } while (0)

// The version of a loaded DLL, from its version resource. Only the build and
// the revision: Windows gives a program without a manifest 6.2 for the 10.0
// before them.
inline void print_version(const char *name)
{
    const HMODULE module = GetModuleHandleA(name);
    char path[MAX_PATH];
    DWORD ignored;
    if (!module || !GetModuleFileNameA(module, path, sizeof(path))) {
        printf("# %s: not loaded\n", name);
        return;
    }
    std::vector<char> data(GetFileVersionInfoSizeA(path, &ignored));
    VS_FIXEDFILEINFO *info;
    UINT size;
    if (data.empty() || !GetFileVersionInfoA(path, 0, data.size(), data.data()) ||
        !VerQueryValueA(data.data(), "\\", reinterpret_cast<void **>(&info), &size)) {
        printf("# %s: no version\n", name);
        return;
    }
    printf("# %s build %u.%u\n", name, HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS));
}

// The Windows build, with the revision that an update raises.
inline void print_windows()
{
    DWORD revision = 0, size = sizeof(revision);
    char build[32] = "?";
    DWORD build_size = sizeof(build);
    const char key[] = "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    _setmode(_fileno(stdout), _O_BINARY);
    RegGetValueA(HKEY_LOCAL_MACHINE, key, "CurrentBuild", RRF_RT_REG_SZ, nullptr, build, &build_size);
    RegGetValueA(HKEY_LOCAL_MACHINE, key, "UBR", RRF_RT_REG_DWORD, nullptr, &revision, &size);
    printf("# Windows build %s.%lu\n", build, revision);
}

// Names the adapter, and stops when WARP was asked for and is not there.
inline void print_adapter(IDXGIAdapter *adapter, bool warp)
{
    ComPtr<IDXGIAdapter1> adapter1;
    DXGI_ADAPTER_DESC1 desc;
    CHECK(adapter->QueryInterface(IID_PPV_ARGS(&adapter1)));
    CHECK(adapter1->GetDesc1(&desc));
    printf("# adapter %ls, vendor %#x, device %#x, software %s\n", desc.Description, desc.VendorId, desc.DeviceId,
           desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE ? "yes" : "no");
    if (warp && !(desc.VendorId == 0x1414 && desc.DeviceId == 0x8c)) stop("the adapter is not WARP");
}

// A D3D11 device, on WARP or on the default adapter.
struct Device11 {
    ComPtr<ID3D11Device1> device;
    ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL level{};

    explicit Device11(bool warp)
    {
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        ComPtr<ID3D11Device> base;
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        D3D11_FEATURE_DATA_D3D11_OPTIONS options{};
        CHECK(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
                                D3D11_SDK_VERSION, &base, &level, &context));
        CHECK(base.As(&device));
        CHECK(base.As(&dxgi));
        CHECK(dxgi->GetAdapter(&adapter));
        print_adapter(adapter.Get(), warp);
        device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options));
        printf("# D3D11 feature level %#x, output-merger logic operations %d\n", level, options.OutputMergerLogicOp);
        print_version("d3d11.dll");
        if (warp) print_version("d3d10warp.dll");
    }
};

// Microsoft's compiler: Wine's d3dcompiler_47.dll lacks methods of shader
// model 5, so a run on the bundle needs a native one beside the program.
inline ComPtr<ID3DBlob> compile(const char *hlsl, const char *entry, const char *profile,
                                const std::map<std::string, std::string> &defines = {})
{
    std::vector<D3D_SHADER_MACRO> macros;
    ComPtr<ID3DBlob> code, errors;
    for (const auto &[name, value] : defines) macros.push_back({name.c_str(), value.c_str()});
    macros.push_back({});
    if (FAILED(D3DCompile(hlsl, strlen(hlsl), nullptr, macros.data(), nullptr, entry, profile, 0, 0, &code, &errors)))
        stop("%s does not compile: %s", entry,
             errors ? static_cast<const char *>(errors->GetBufferPointer()) : "no message");
    return code;
}

// How often each value was seen, printed in the order of the names.
struct Tally {
    std::map<std::string, unsigned> counts;

    void add(const std::string &name) { counts[name]++; }
    std::string text() const
    {
        std::string out;
        unsigned shown = 0;
        for (const auto &[name, count] : counts) {
            if (++shown > 8) return out + ", " + std::to_string(counts.size() - 8) + " more";
            out += (out.empty() ? "" : ", ") + name + " " + std::to_string(count);
        }
        return out.empty() ? "none" : out;
    }
};
