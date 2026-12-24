# shellcheck shell=bash
# Checks of the logs of smoke test runs that bundle-wine.sh sources, kept
# apart so that bin/ci/test-smoke-logs.sh can run them on sample logs.

# complete_lines <log>: print the lines of the log that end with a newline, for
# a check that polls the log of a program that still runs: grep also matches a
# last line the program has not finished writing.
complete_lines() {
    local line
    while IFS= read -r line; do
        printf '%s\n' "$line"
    done < "$1"
}

# loaddll_line <dll>: print the extended regular expression of the +loaddll
# line of Wine's loader that says <dll> loaded, under any directory.
loaddll_line() {
    printf '%s' "trace:loaddll:.* Loaded L\"[^\"]*[\\\\/]${1//./\\.}\" at "
}

# mullion_d3d12_log_problems <log>: print one line for each way the log of
# a d3d12.exe run on the dxmt-mullion tree, with +loaddll in its WINEDEBUG, fails
# to show that the run got its D3D12 from that tree, and return 1 when it
# printed one. The log must have
#   - compatdb.so's line that gives the program the tree under
#     lib/wine/d3d12/mullion, and the one under lib/wine/dxgi/dxmt after it,
#     through its WINE_COMPATDB rule;
#   - the +loaddll lines of d3d12.dll, d3d12core.dll and mullionmetal.dll;
#   - no +loaddll line of winevulkan.dll or vulkan-1.dll, which
#     vkd3d-proton loads to reach Vulkan and Mullion does not.
# No line names the tree a DLL came from: Wine's loader prints a builtin's
# FullDllName, which is its placeholder in system32 or syswow64
# (dlls/ntdll/loader.c, the TRACE_(loaddll) of build_module), and the tree is
# only a directory compatdb.so puts first in the unix loader's search. So the
# compatdb line says which tree the process searches first, and the DLLs
# that load, and those that do not, say whose D3D12 it found there.
mullion_d3d12_log_problems() {
    local log="$1" dll found=0
    if ! grep -q "compatdb: .*dxgi = dxmt-mullion (from [^)]*/d3d12/mullion and [^)]*/dxgi/dxmt), WINE_COMPATDB line 1" "$log"; then
        echo "no compatdb line that gives it lib/wine/d3d12/mullion through its WINE_COMPATDB rule"
        found=1
    fi
    for dll in d3d12.dll d3d12core.dll mullionmetal.dll; do
        if ! grep -iqE "$(loaddll_line "$dll")" "$log"; then
            echo "no +loaddll line of $dll"
            found=1
        fi
    done
    for dll in winevulkan.dll vulkan-1.dll; do
        if grep -iqE "$(loaddll_line "$dll")" "$log"; then
            echo "a +loaddll line of $dll, which only vkd3d-proton loads: $(grep -iE -m 1 "$(loaddll_line "$dll")" "$log")"
            found=1
        fi
    done
    return "$found"
}
