# Building

How to build the bundle locally, where the scripts put things, and what
the bundle holds. How each step works and what the bundle step checks is
in [internals.md](internals.md); what the build needs is in its
[requirements](internals.md#requirements).

## Commands

```bash
bin/build-wine.sh                        # Mesa and the Vulkan loader, GStreamer, Wine, the SDK, then FEX, DXMT, vkd3d-proton and Mullion
bin/build-vulkan-validation-layers.sh    # on a Mac with a Metal 4 GPU, once per pin: the bundle step's checks run under them
bin/bundle-wine.sh                       # assemble the bundle (see Bundle layout)
```

On a Mac with a Metal 4 GPU, `bundle-wine.sh` stops in its preflight,
before it changes anything, until `build-vulkan-validation-layers.sh` has
staged the pinned validation layers, unless `--skip-smoke` leaves out the
smoke test, part of which runs under them; the bundle does not carry them
([what the bundle step checks](internals.md#what-the-bundle-step-checks)).
Like every component it checks, `bundle-wine.sh` does not build them
itself.

| Script | Flag | Effect |
|--------|------|--------|
| `build-wine.sh` | none | Incremental build; configure runs only when the build directory has no Makefile or one that names another file for the [loader's `Info.plist`](internals.md#loader-app), and from scratch when the directory was built with another llvm-mingw than the one at `MINGW_DIR`; the build stops when its Makefile is for another Wine source than `WINE_SRC` ([commands](internals.md#commands)) |
| `build-wine.sh` | `--clean` | Wipes the build directories and what they staged first; needed for changed configure flags or deployment target |
| `bundle-wine.sh` | `--dest <dir>` | Writes `<dir>/wine` instead of the bundle in the [layout](#layout) |
| `bundle-wine.sh` | `--yes` | Deletes an existing bundle without asking; a directory without `bin/wine` that holds anything but a `.DS_Store` is still refused |
| `bundle-wine.sh` | `--runtime-only` | No development files; the flavor to put into an application |
| `bundle-wine.sh` | `--runtime-dest <dir>` | Also writes the `--runtime-only` bundle to `<dir>/wine`, copied from the full bundle after its checks (Step 5 and the smoke test), with its `wine.app` sealed again; the copy gets no `wine-symbols`, even with `--symbols`; excludes `--runtime-only` |
| `bundle-wine.sh` | `--strict-floor` | A Mach-O above the floor is an error, not a warning ([Homebrew libraries and the floor](internals.md#homebrew-libraries-and-the-floor)), and so is a source the source notice names at a commit no public repository has ([licences](internals.md#licences)) |
| `bundle-wine.sh` | `--symbols` | Also keeps the unstripped PE files in `wine-symbols` next to the bundle |
| `bundle-wine.sh` | `--keep-symbols` | Skips the stripping in Step 4e, so the PE files keep their DWARF and COFF symbols; for local bundles that get debugged or profiled, and excludes `--symbols` |
| `bundle-wine.sh` | `--skip-smoke` | Leaves out the smoke test and the preflight checks only it needs (validation layers, llvm-mingw compilers); Step 5 and Step 6 still run; for local deploys of a build that was already tested |

`usage()` and the argument parsing in
[`build-wine.sh`](../bin/build-wine.sh) and
[`bundle-wine.sh`](../bin/bundle-wine.sh) are authoritative. The component
scripts also run alone ([commands](internals.md#commands)).

## Repository

| Path | What it holds |
|------|---------------|
| [`bin/`](../bin) | The build and bundle scripts; [`bin/lib/profile.sh`](../bin/lib/profile.sh) holds the settings and helpers they share, [`bin/ci/`](../bin/ci) what the workflows run besides them; [`bin/fmt.sh`](../bin/fmt.sh) formats the Rust code with the rustfmt the workflows check it with ([Rust toolchains](maintenance.md#rust-toolchains)) |
| [`pins/`](../pins) | The pinned inputs: [`redist.env`](../pins/redist.env), the refs of the sources the build checks out, the Homebrew formulae a CI build installs, and the Rust toolchains of the workflows in [`rust.env`](../pins/rust.env) |
| [`.github/workflows/`](../.github/workflows) | The CI workflows ([releases](maintenance.md#releases)) |
| [`compatdb/`](../compatdb) | The crates of `compatdb.so` and `compatdb-core` ([compatdb.md](compatdb.md)); the Cargo workspace is the repository root, so run cargo there |
| [`conformance/`](../conformance) | The runner of Wine's graphics tests ([conformance runner](internals.md#conformance-runner)) and of the [deqp-vk suite](internals.md#deqp-vk-suite): the tests and units it knows in [`wine-tests.toml`](../conformance/wine-tests.toml), the deqp-vk groups in [`deqp-vk.toml`](../conformance/deqp-vk.toml), and in `baselines/` the baselines and expected results it records and the triage files people keep |
| [`launcher/`](../launcher) | The source of [Mach9.app](app.md)'s launcher (`app`), its Dock tile plug-in (`docktile`) and the code both share (`core`), and the Makefile and scripts that assemble, sign and release the app ([Mach9.app](#mach9app)); nothing the bundle step builds depends on it |
| [`smoke/`](../smoke) | The programs the bundle step builds and runs to check the bundle |
| [`windows/`](../windows) | Programs that measure on Windows what tests of ours expect, and the recorded results ([measurements on Windows](internals.md#measurements-on-windows)) |
| [`bench/`](../bench) | Benchmarks run by hand: [`engine.sh`](../bench/engine.sh) compares the speed of a new bundle with the last release ([engine comparison](internals.md#engine-comparison)), [`kk.sh`](../bench/kk.sh) times KosmicKrisp ([Vulkan](internals.md#vulkan)), [`zink.sh`](../bench/zink.sh) a shadow map pass on Zink ([OpenGL](internals.md#opengl)), [`gfxr-replay.sh`](../bench/gfxr-replay.sh) the frames of a Vulkan capture, or writes them as images ([Vulkan capture](internals.md#vulkan-capture)), [`d3d.sh`](../bench/d3d.sh) a Direct3D program on two `dxgi` trees or two bundles in turns, and [`tps-demo.sh`](../bench/tps-demo.sh) exports one of its programs ([Frame rates](maintenance.md#frame-rates)) |
| [`licenses/`](../licenses) | The licence texts the bundle step and Mach9.app install that no pinned tree or package carries |
| [`signing/`](../signing) | The loader's provisioning profile |
| [`docs/`](.) | The documentation the README links to |

## Layout

Everything lives beside this repository, in the directory that holds it
(the root; `WINE_BUILD_ROOT` names another, for a checkout kept elsewhere):

| Path | What it is |
|------|------------|
| `scripts/` | The checkout of this repository, [mach9](https://github.com/athei/mach9), named `scripts` locally |
| `src/` | The Wine source, a checkout of athei/wine |
| `src-fex/` | The FEX checkout |
| `src-mesa/` | The Mesa checkout, for the Vulkan driver |
| `cache/` | Downloaded redistributables |
| `build/<component>/` | One tree per component, some with their own source clones ([paths](internals.md#paths)) |
| `dist/wine` | The bundle |
| `dist/wine-symbols` | With `--symbols`, the unstripped PE files; not part of the bundle |

The name of each tree is set in [`profile.sh`](../bin/lib/profile.sh),
with the variable that overrides it ([paths](internals.md#paths)). The
scripts mark each tree they make and refuse to fill or delete a directory
that has no marker and holds anything but a `.DS_Store`, so an override
cannot point them at something else (`claim_tree` in `profile.sh`).

## Configure policy

Every optional dependency is `--without-*` unless re-enabled with
`--with-*` in [`build-wine.sh`](../bin/build-wine.sh), so a missing
package fails configure instead of silently changing the feature set.
The libraries built here that configure finds are described with them:
[OpenGL](internals.md#opengl), [Vulkan](internals.md#vulkan) and
[GStreamer](internals.md#gstreamer). Smart cards use Apple's PCSC
framework, which `PCSCLITE_LIBS` names, so configure never takes a
pcsc-lite.

## Bundle layout

The root of the bundle holds `wine.app` and links into it, nothing else.
The Wine tree lies in `wine.app/Contents/SharedSupport/wine`, so the
app's signature covers all of it ([loader app](internals.md#loader-app)).
The paths below other than `wine.app/` are those of the links at the root.

| Path | Contents |
|------|----------|
| `wine.app/` | The loader app: the loader in `Contents/MacOS`, the `realloc` interposer it links in `Contents/Frameworks`, its `Info.plist`, the embedded provisioning profile, and the Wine tree in `Contents/SharedSupport/wine` ([loader app](internals.md#loader-app)) |
| `bin`, `lib`, `share`, `include` | Symlinks to the directories of the same name in the Wine tree; `include` in the full bundle only |
| `bin/` | What `make install` creates; `bin/wine` is a symlink to the loader in `wine.app` |
| `include/` | Full bundle only: Wine's headers |
| `lib/wine/aarch64-windows/`, `lib/wine/i386-windows/` | Wine's PE modules, FEX's emulator DLLs (also as `xtajit.dll` and `xtajit64.dll`, the names Wine loads), and fake-module markers for the Direct3D DLLs |
| `lib/wine/aarch64-unix/` | Wine's unix modules, `compatdb.so`, DXMT's `winemetal.so` and FEX's unix halves; `wine` is a symlink to the loader in `wine.app` |
| `lib/wine/dxgi/<impl>/`, `lib/wine/d3d12/<impl>/`, `lib/wine/d3d9/<impl>/`, `lib/wine/d3d8/<impl>/` | One tree per Direct3D implementation ([Direct3D backends](compatdb.md#direct3d-backends)) |
| `lib/wine/x86_64-windows/` | Full bundle only: the x86_64 link libraries of the [Wine SDK](internals.md#wine-sdk). Nothing reads the directory at run time |
| `lib/wine/tests/<pe-dir>/` | Full bundle only: Wine's graphics, DirectInput, user32 and ws2_32 conformance tests as `<name>_test.exe` ([graphics tests](internals.md#graphics-tests)) |
| `lib/wine/tests/VERSION` | Full bundle only: the Wine version the tests were built from ([graphics tests](internals.md#graphics-tests)) |
| `lib/wine/tests/COMPONENTS` | Full bundle only: the source commits of the components besides Wine that these scripts build and the tests run on ([graphics tests](internals.md#graphics-tests)) |
| `lib/external/` | Bundled dylibs, the Vulkan loader, KosmicKrisp, Mesa's EGL with Zink ([OpenGL](internals.md#opengl)), and GStreamer with glib and FFmpeg, which `winegstreamer.so` links ([GStreamer](internals.md#gstreamer)) |
| `lib/external/gstreamer-1.0/` | GStreamer's plugins, gst-libav with FFmpeg's decoders among them ([GStreamer](internals.md#gstreamer)) |
| `share/vulkan/icd.d/` | KosmicKrisp's manifest, naming the driver by a path relative to the manifest |
| `share/vulkan/explicit_layer.d/` | GFXReconstruct's layer manifest, naming the layer in `lib/external/` the same way; the loader reads it only for a process compatdb.so gives `vulkan_capture` ([Vulkan capture](internals.md#vulkan-capture)) |
| `share/wine/fonts/` | Wine's fonts and the [icon font](internals.md#icon-font) |
| `share/wine/mono/` | [Wine Mono](internals.md#wine-mono), Wine's .NET Framework runtime, as its release has it |
| `share/wine/certs/` | The certificate of the build's signature on `nvngx.dll`, which every prefix trusts ([DXMT](internals.md#dxmt)), and Microsoft's root and disallowed lists with the roots, fetched when the bundle is built ([trusted roots](internals.md#trusted-roots)) |
| `share/wine/TRUST_LISTS` | The sequence number of each of Microsoft's lists in `share/wine/certs/` and when it took effect ([trusted roots](internals.md#trusted-roots)) |
| `share/licenses/` | The licence texts of what the bundle ships, most in a directory per component, and `SOURCES.md`, the source each component under a GNU licence was built from ([licences](internals.md#licences)) |

What the Direct3D trees and the default directories hold, and why, is in
[Direct3D trees](maintenance.md#direct3d-trees).

## Mach9.app

```bash
bin/bundle-wine.sh --runtime-only --dest <dir>
make -C launcher app WINE_RUNTIME=<dir>/wine   # a complete Mach9.app, unsigned
make -C launcher install                       # the launcher's parts into an installed Mach9.app, signed
```

- `app` assembles the bundle from nothing: the Wine runtime, the launcher,
  the Dock tile plug-in, Sparkle, the icon, the Info.plist and, in
  `Contents/Resources/licenses`, the licence texts of the launcher's parts
  with links to the runtime's ([licences](internals.md#licences)). It
  refuses a Wine tree with development files or without the source notice.
- `install` is for development. It replaces the launcher's parts in an
  existing bundle (`APP=` names another than the one in `/Applications`)
  and signs it with the Developer ID identity in the keychain.
- Both stamp a version into the bundle: that of the newest release tag,
  `vX.Y.Z` or a release candidate's `vX.Y.Z-rc.N`, that HEAD descends
  from on its first-parent line (`git describe`), with the commit unless
  HEAD is the tagged one. A clone without its tags fails here;
  `git fetch --tags origin` fetches them. `VERSION=` overrides it
  ([`version.sh`](../launcher/scripts/version.sh)).
- Both link the launcher against the pinned Sparkle release that
  [`fetch-sparkle.sh`](../launcher/scripts/fetch-sparkle.sh) downloads. A
  plain `cargo build` has no updater
  ([`build.rs`](../launcher/app/build.rs)).
- [`codesign-bundle.sh`](../launcher/scripts/codesign-bundle.sh) signs a
  bundle `app` made: `sign --adhoc` for a local test, `sign` with a
  Developer ID identity for one to give away. It leaves `wine.app` as it is
  ([loader app](internals.md#loader-app)).
- The [`Makefile`](../launcher/Makefile) documents every target and
  variable; releasing the app is in
  [releases](maintenance.md#releases).
