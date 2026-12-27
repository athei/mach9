#!/bin/bash
set -e

# Builds vkd3d-proton, the Direct3D 12 implementation on Vulkan, for the
# bundle from athei/vkd3d-proton (upstream vkd3d-proton with our commits on
# top; VKD3D_PROTON_REPO names another repository) at the ref in
# vkd3d-proton-src.ref (a branch, tag or commit; VKD3D_PROTON_REF names
# another one) and stages it in VKD3D_PROTON_DIST, in the layout of a Wine
# install's lib/wine:
#
#   aarch64-windows/{d3d12,d3d12core}.dll   ARM64X
#   share/licenses/vkd3d-proton/
#                the licences of vkd3d-proton and of the submodules it
#                compiles in (LICENSES below), which the bundle step installs
#   KEY          what the dist was built from (dist_key in profile.sh)
#   COMMIT       the source commit, without PATCHES
#   PATCHES      the patches on top (vkd3d_proton_patches in vkd3d-patches.sh)
#   PATCHED_COMMIT
#                the commit of the patched tree, which no repository has;
#                COMMIT when there are no patches
#   DESCRIBE     the `git describe --tags` of the patched tree, the version
#                vkd3d-proton's build records for itself
#   WINE_COMMIT  the commit WINE_SRC was at (wine_src_commit) when the DLLs
#                were marked
#
# Called by build-wine.sh, after build-dxmt.sh. bundle-wine.sh installs from
# VKD3D_PROTON_DIST into the dxmt tree, next to DXMT's dxgi.dll, which
# presents vkd3d-proton's swapchains.
#
# The 64-bit DLLs are ARM64X, built with vkd3d-proton's own build-arm64x.txt
# cross file, whose -marm64x has the arm64ec llvm-mingw compile every source
# for ARM64EC and for ARM64 and link both halves into one image, as DXMT's
# build-arm64ec.txt does. An x64 game runs as ARM64EC and loads the ARM64EC
# half, so vkd3d-proton runs natively in it; a native ARM64 program loads the
# ARM64 half. Wine looks up both kinds of 64-bit builtin in aarch64-windows,
# where they are staged. There is no i386 build: D3D12 is 64-bit only in
# the bundle, and a 32-bit process gets no d3d12.dll on any tree.
#
# Unlike DXMT, vkd3d-proton links nothing of Wine: it is plain PE code on the
# mingw runtime, and it reaches Vulkan by loading winevulkan.dll or
# vulkan-1.dll at run time. It needs Wine only for winebuild. Wine ignores a
# DLL in its lib/wine directories that is not marked as a builtin, and
# vkd3d-proton's build has no step for that, so the staged copies are marked
# with `winebuild --builtin` of the Wine build tree, as DXMT's 64-bit DLLs
# are. The mark does not depend on the Wine version, so a new Wine commit
# does not need a new vkd3d-proton build. WINE_COMMIT only records which
# commit WINE_SRC was at; the winebuild may come from an older build.
#
# vkd3d-proton compiles its internal shaders with glslang, from Homebrew
# (pins/brew-formulae).
#
# Fixes to the shader translators, which are submodules of vkd3d-proton from
# repositories of their own, are the patches in
# pins/vkd3d-proton-patches/<submodule>/, one per fault, made with
# `git format-patch`. They are applied to this script's scratch clone, never
# to a checkout VKD3D_PROTON_REPO names. A patch that does not apply, or
# whose change the submodule already has, stops the build.
#
# Nothing is built when VKD3D_PROTON_DIST is complete and has the KEY this
# run would write (skip_current_dist in profile.sh). --clean wipes the
# vkd3d-proton checkout, trees and VKD3D_PROTON_DIST first. --print-key
# prints that KEY and exits (print_dist_key).

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"

CLEAN=0
PRINT_KEY=0
while [ $# -gt 0 ]; do
    case "$1" in
        --clean) CLEAN=1; shift ;;
        --print-key) PRINT_KEY=1; shift ;;
        *) echo "Usage: $0 [--clean | --print-key]"; exit 1 ;;
    esac
done

# profile.sh names VKD3D_PROTON_REPO, VKD3D_PROTON_REF,
# VKD3D_PROTON_BUILD_DIR, VKD3D_PROTON_DIST, and the Wine build tree whose
# winebuild marks the DLLs.
# shellcheck source=lib/profile.sh
. "$SCRIPT_DIR/lib/profile.sh"
path_setting MINGW_DIR /opt/llvm-mingw
# shellcheck source=lib/licenses.sh
. "$SCRIPT_DIR/lib/licenses.sh"
# shellcheck source=lib/vkd3d-patches.sh
. "$SCRIPT_DIR/lib/vkd3d-patches.sh"

# The licence texts of what the DLLs are built from, as <staged
# name>=<source in the checkout> (stage_licenses in licenses.sh):
# vkd3d-proton's own, dxil-spirv and its dxbc-spirv, the two files of
# third_party that dxil-spirv's meson.build compiles, whose licences are in
# their headers (glslang's SpvBuilder and the LLVM bitcode decoder), and the
# Khronos headers the shaders and converters compile in.
LICENSES="LICENSE=LICENSE
COPYING=COPYING
dxil-spirv.txt=subprojects/dxil-spirv/LICENSE.MIT
dxbc-spirv.txt=subprojects/dxil-spirv/subprojects/dxbc-spirv/LICENSE
glslang-spvbuilder.txt=notice:subprojects/dxil-spirv/third_party/glslang-spirv/SpvBuilder.cpp
bc-decoder.txt=notice:subprojects/dxil-spirv/third_party/bc-decoder/llvm_decoder.cpp
spirv-headers.txt=khronos/SPIRV-Headers/LICENSE
dxil-spirv-spirv-headers.txt=subprojects/dxil-spirv/third_party/spirv-headers/LICENSE
dxbc-spirv-spirv-headers.txt=subprojects/dxil-spirv/subprojects/dxbc-spirv/submodules/spirv_headers/LICENSE
vulkan-headers.md=khronos/Vulkan-Headers/LICENSE.md
vulkan-headers-LICENSES=khronos/Vulkan-Headers/LICENSES"

if [ -z "$VKD3D_PROTON_REF" ]; then
    echo "Error: $PINS_DIR/vkd3d-proton-src.ref is empty"
    exit 1
fi

VKD3D_PROTON_SRC="$VKD3D_PROTON_BUILD_DIR/src"
PE_DLLS="d3d12 d3d12core"
# The patches, and the submodules they are for as <directory in
# PATCHES_DIR>=<path in the checkout>, a submodule before the one that
# contains it.
PATCHES_DIR="$PINS_DIR/vkd3d-proton-patches"
PATCHED="dxbc-spirv=subprojects/dxil-spirv/subprojects/dxbc-spirv
dxil-spirv=subprojects/dxil-spirv"
shopt -s nullglob
PATCHES=("$PATCHES_DIR"/*/*.patch)
shopt -u nullglob
WINEBUILD64="$BUILD_DIR/tools/winebuild/winebuild"

# ── Preflight ───────────────────────────────────────────────────────────
for tool in git meson ninja; do
    if ! command -v "$tool" >/dev/null; then
        echo "Error: $tool not found (brew install $tool)"
        exit 1
    fi
done
# vkd3d-proton's meson.build takes either name, glslang first.
GLSLANG=$(command -v glslang || command -v glslangValidator || true)
if [ -z "$GLSLANG" ]; then
    echo "Error: glslang not found (brew install glslang)"
    exit 1
fi

# ── Dist ────────────────────────────────────────────────────────────────
# vkd3d_proton_key <commit>: the KEY of a VKD3D_PROTON_DIST built from
# <commit>, which fixes the submodules too, and PATCHES, with what
# vkd3d_setup below configures a tree again for, llvm-mingw's clang and
# glslang, and llvm-mingw's release, whose headers and runtime the DLLs are
# built with. As there, the Wine commit is not part of it: the DLLs link
# nothing of Wine.
vkd3d_proton_key() {
    local p hashes=()
    for p in "${PATCHES[@]}"; do
        hashes+=(--hash "$p")
    done
    dist_key --hash "$SCRIPT_DIR/lib/licenses.sh" --hash "$SCRIPT_DIR/lib/vkd3d-patches.sh" \
        "${hashes[@]}" "$SCRIPT_DIR/build-vkd3d-proton.sh" \
        "vkd3d-proton=$1" "$(mingw_key)" "glslang=$(cc_version "$GLSLANG")"
}
VKD3D_PROTON_WANT=$(src_ref_commit "$VKD3D_PROTON_REF" "$VKD3D_PROTON_REPO")
print_dist_key "$VKD3D_PROTON_WANT" "$(ref_source VKD3D_PROTON_REF vkd3d-proton-src.ref) ($VKD3D_PROTON_REF) in $VKD3D_PROTON_REPO" vkd3d_proton_key

# The checkout and meson trees this script deletes and recreates are fixed
# paths in VKD3D_PROTON_BUILD_DIR. VKD3D_PROTON_DIST is inside it unless
# overridden, so it is claimed on its own, and so is VKD3D_PROTON_DIST.part
# below.
claim_tree "$VKD3D_PROTON_BUILD_DIR" vkd3d-proton
if [ "$CLEAN" -eq 1 ]; then
    echo "==> Cleaning the vkd3d-proton trees..."
    # win32 is the tree of the i386 DLLs this script no longer builds.
    remove_tree "$VKD3D_PROTON_SRC" "$VKD3D_PROTON_BUILD_DIR/arm64x" "$VKD3D_PROTON_BUILD_DIR/win32"
fi
claim_tree "$VKD3D_PROTON_DIST" vkd3d-proton-dist "$CLEAN"
skip_current_dist "$VKD3D_PROTON_DIST" vkd3d-proton "$VKD3D_PROTON_WANT" vkd3d_proton_key

if [ ! -x "$WINEBUILD64" ]; then
    echo "Error: $WINEBUILD64 not found (run build-wine.sh first)"
    exit 1
fi

# Appended, never prepended: llvm-mingw's bin/ has an unprefixed clang that
# would otherwise replace Apple's as the native compiler, which meson also
# looks for. vkd3d-proton's cross files name the tools without a path, so
# check that each resolves into llvm-mingw and not to some other mingw
# earlier in PATH. windres compiles the DLLs' version resources. widl
# compiles vkd3d-proton's IDL files; meson prefers an unprefixed widl, which
# llvm-mingw does not have, over the prefixed one the cross files name, so
# one elsewhere in PATH is refused too.
export PATH="$PATH:$MINGW_DIR/bin"
for tool in gcc g++ ar strip widl windres; do
    if [ "$(command -v "arm64ec-w64-mingw32-$tool")" != "$MINGW_DIR/bin/arm64ec-w64-mingw32-$tool" ]; then
        echo "Error: arm64ec-w64-mingw32-$tool does not resolve to $MINGW_DIR/bin"
        echo "  (found: $(command -v "arm64ec-w64-mingw32-$tool" || echo nothing))"
        exit 1
    fi
done
if command -v widl >/dev/null; then
    echo "Error: $(command -v widl) would take the place of llvm-mingw's widl; remove it from PATH"
    exit 1
fi
# The checks of the staged DLLs read them with it (pe_is_arm64x, exports).
if [ ! -x "$MINGW_DIR/bin/llvm-readobj" ]; then
    echo "Error: no llvm-readobj in $MINGW_DIR/bin"
    exit 1
fi

# ── Source ──────────────────────────────────────────────────────────────
# As in build-dxmt.sh: VKD3D_PROTON_SRC is this script's own scratch clone,
# forced to the ref fetched from VKD3D_PROTON_REPO by URL on every run that
# builds, with every tag, since vkd3d-proton's build runs `git describe
# --tags` for its version. Every tag but the mach9-* ones bin/tag-forks.sh
# puts on the commit of a release: they are lightweight, so `git describe
# --tags` would name such a commit by one of them instead of by
# vkd3d-proton's release tag. The negative refspec keeps them out of the
# fetch (git 2.29 or later); the clone, or a fetch by an older version of
# this script, brought them in, so they are deleted after it. The
# submodules (dxil-spirv, with its own, and the Khronos headers) are
# fetched shallow at the commits the ref records; nothing describes them.
# git is kept from asking for credentials.
echo "==> vkd3d-proton source: $VKD3D_PROTON_REPO $VKD3D_PROTON_REF"
if [ ! -e "$VKD3D_PROTON_SRC/.git" ]; then
    GIT_TERMINAL_PROMPT=0 git clone --quiet --no-checkout "$VKD3D_PROTON_REPO" "$VKD3D_PROTON_SRC"
fi
check_own_repo "$VKD3D_PROTON_SRC"
GIT_TERMINAL_PROMPT=0 git -C "$VKD3D_PROTON_SRC" fetch --quiet --force --tags "$VKD3D_PROTON_REPO" '^refs/tags/mach9-*'
GIT_TERMINAL_PROMPT=0 git -C "$VKD3D_PROTON_SRC" fetch --quiet "$VKD3D_PROTON_REPO" "$VKD3D_PROTON_REF"
git -C "$VKD3D_PROTON_SRC" for-each-ref --format='delete %(refname)' 'refs/tags/mach9-*' |
    git -C "$VKD3D_PROTON_SRC" update-ref --stdin
git -C "$VKD3D_PROTON_SRC" -c advice.detachedHead=false checkout --quiet --force --detach FETCH_HEAD
GIT_TERMINAL_PROMPT=0 git -C "$VKD3D_PROTON_SRC" submodule update --quiet --init --recursive --force --depth 1
# A leading '+', '-' or 'U' marks a submodule that is not at the recorded
# commit, not checked out, or in conflict.
if git -C "$VKD3D_PROTON_SRC" submodule status --recursive | grep '^[-+U]' >/dev/null; then
    echo "Error: vkd3d-proton submodules do not match $VKD3D_PROTON_REF:"
    git -C "$VKD3D_PROTON_SRC" submodule status --recursive | grep '^[-+U]'
    exit 1
fi
VKD3D_PROTON_COMMIT=$(git -C "$VKD3D_PROTON_SRC" rev-parse HEAD)
echo "    at $VKD3D_PROTON_COMMIT ($(git -C "$VKD3D_PROTON_SRC" describe --always --tags))"

# commit_patched <dir>: commit the changed files and submodules of <dir>, if
# any, with a fixed author and time, so that the same source and patches
# always give the same commit.
commit_patched() {
    git -C "$1" add --update
    if git -C "$1" diff --cached --quiet; then
        return 0
    fi
    GIT_AUTHOR_DATE="2000-01-01T00:00:00Z" GIT_COMMITTER_DATE="2000-01-01T00:00:00Z" \
        git -C "$1" -c user.name=mach9 -c user.email=mach9@localhost -c commit.gpgSign=false \
        -c core.hooksPath=/dev/null commit --quiet --message "Mach9's patches"
}

# apply_patch <patch> <dir>: apply <patch> in the submodule <dir>.
apply_patch() {
    local name="${1#"$PATCHES_DIR"/}"
    if git -C "$2" apply --check --reverse "$1" 2>/dev/null; then
        echo "Error: $name: the submodule at $(git -C "$2" rev-parse HEAD) already has this change;"
        echo "delete the patch"
        exit 1
    fi
    if ! git -C "$2" apply --index "$1"; then
        echo "Error: $name does not apply to the submodule at $(git -C "$2" rev-parse HEAD);"
        echo "delete the patch if upstream fixed the fault in another way, else update it"
        exit 1
    fi
    echo "    patch: $name"
}

# The checkout and the submodule update above have taken an earlier run's
# patches out again. The patches are committed in the clone, up to
# vkd3d-proton itself: vkd3d-proton accepts the translated shaders in a
# game's cache when they come from the same `git describe` as its own, where
# changed files only add a fixed mark, so a changed patch would leave the
# shaders of the old one in use.
applied=0
while IFS='=' read -r name path; do
    dir="$VKD3D_PROTON_SRC/$path"
    for patch in "${PATCHES[@]}"; do
        if [ "$(dirname "$patch")" = "$PATCHES_DIR/$name" ]; then
            apply_patch "$patch" "$dir"
            applied=$((applied + 1))
        fi
    done
    commit_patched "$dir"
done <<< "$PATCHED"
if [ "$applied" -ne "${#PATCHES[@]}" ]; then
    echo "Error: $PATCHES_DIR has ${#PATCHES[@]} patches, but $applied are in a directory PATCHED names"
    exit 1
fi
commit_patched "$VKD3D_PROTON_SRC"
VKD3D_PROTON_DESCRIBE=$(git -C "$VKD3D_PROTON_SRC" describe --always --tags)
echo "    $applied patches, builds as $VKD3D_PROTON_DESCRIBE"

# ── Meson trees ─────────────────────────────────────────────────────────
# vkd3d_setup <dir> <cross-file> <option>...: configure a vkd3d-proton tree,
# again from scratch whenever the commit, the patches, the options,
# llvm-mingw's clang or glslang differ from what it was configured with, as
# build-dxmt.sh does: a new compiler changes the code without a change ninja
# would see. Nothing in it links against Wine, so the Wine commit is not
# part of the key. The tests are not built.
CLANG_VERSION=$("$MINGW_DIR/bin/clang" --version | head -n 1)
GLSLANG_VERSION=$("$GLSLANG" --version | head -n 1)
vkd3d_setup() {
    local dir="$1" cross="$2" key
    shift 2
    set -- --buildtype release -Denable_tests=false "$@"
    key="$(git -C "$VKD3D_PROTON_SRC" rev-parse HEAD) $cross $* clang=$CLANG_VERSION glslang=$GLSLANG_VERSION"
    if [ "$(cat "$dir/.setup-key" 2>/dev/null)" != "$key" ]; then
        remove_tree "$dir"
        meson setup "$dir" "$VKD3D_PROTON_SRC" --cross-file "$VKD3D_PROTON_SRC/$cross" "$@" >/dev/null
        echo "$key" > "$dir/.setup-key"
    fi
}

# Only the two DLLs; the default targets add nothing the bundle needs.
PE_TARGETS=(libs/d3d12/d3d12.dll libs/d3d12core/d3d12core.dll)

echo "==> Building vkd3d-proton's ARM64X PE DLLs..."
vkd3d_setup "$VKD3D_PROTON_BUILD_DIR/arm64x" build-arm64x.txt
ninja -C "$VKD3D_PROTON_BUILD_DIR/arm64x" "${PE_TARGETS[@]}"

# ── Stage ───────────────────────────────────────────────────────────────
# Staged next to VKD3D_PROTON_DIST and renamed into place once complete and
# checked, so an interrupted or failed run never leaves a VKD3D_PROTON_DIST
# that looks finished. The marks go on the staged copies, not the build
# trees' files, so ninja never sees its outputs changed.
echo "==> Staging vkd3d-proton into $VKD3D_PROTON_DIST..."
part="$VKD3D_PROTON_DIST.part"
claim_tree "$part" vkd3d-proton-dist 1
mkdir -p "$part/$PE64_DIR"
for dll in $PE_DLLS; do
    cp "$VKD3D_PROTON_BUILD_DIR/arm64x/libs/$dll/$dll.dll" "$part/$PE64_DIR/"
    "$WINEBUILD64" --builtin "$part/$PE64_DIR/$dll.dll"
done

# pe_export_views <file> <symbol>: print how many export tables of the PE
# image <file> name <symbol>: one per view, so 2 when both halves of an
# ARM64X image export it, and 1 for a plain image.
pe_export_views() {
    "$MINGW_DIR/bin/llvm-readobj" --coff-exports "$1" | grep -cxE " *Name: $2" || true
}

# A cross file that silently fell back to another compiler would still
# produce DLLs, only of the wrong machine, and one linked without -marm64x
# would carry the x86_64 or plain ARM64 machine and no second half. So each
# DLL must be ARM64X (pe_is_arm64x), carry Wine's builtin marker, and export
# the entry points Wine's d3d12 has in both views: d3d12.dll
# D3D12CreateDevice, which games call, and d3d12core.dll D3D12GetInterface
# and D3D12SDKVersion, through which d3d12.dll finds it.
for dll in $PE_DLLS; do
    f="$part/$PE64_DIR/$dll.dll"
    if ! pe_is_arm64x "$f"; then
        echo "Error: $PE64_DIR/$dll.dll is not ARM64X (PE machine $(pe_machine "$f"))"
        exit 1
    fi
    head -c 128 "$f" | grep -qa "Wine builtin DLL" \
        || { echo "Error: $PE64_DIR/$dll.dll is not marked as a Wine builtin"; exit 1; }
    case $dll in
        d3d12) syms="D3D12CreateDevice" ;;
        d3d12core) syms="D3D12GetInterface D3D12SDKVersion" ;;
    esac
    for sym in $syms; do
        n=$(pe_export_views "$f" "$sym")
        if [ "$n" != 2 ]; then
            echo "Error: $PE64_DIR/$dll.dll exports $sym in $n of its 2 views"
            exit 1
        fi
    done
    echo "    $dll.dll: ARM64X, a Wine builtin, exports $syms"
done

stage_licenses "$VKD3D_PROTON_SRC" "$part/share/licenses/vkd3d-proton" "$LICENSES"
echo "    licences: $(cd "$part/share/licenses/vkd3d-proton" && echo *)"

echo "$VKD3D_PROTON_DESCRIBE" > "$part/DESCRIBE"
vkd3d_proton_patches > "$part/PATCHES"
git -C "$VKD3D_PROTON_SRC" rev-parse HEAD > "$part/PATCHED_COMMIT"
wine_src_commit > "$part/WINE_COMMIT"
vkd3d_proton_key "$VKD3D_PROTON_COMMIT" > "$part/KEY"
# Written last, so a staged directory without it is an incomplete one.
echo "$VKD3D_PROTON_COMMIT" > "$part/COMMIT"
remove_tree "$VKD3D_PROTON_DIST"
mv "$part" "$VKD3D_PROTON_DIST"
echo "==> vkd3d-proton $VKD3D_PROTON_DESCRIBE staged."
