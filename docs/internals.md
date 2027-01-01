# How the build works

`build-wine.sh` and `bundle-wine.sh` build and bundle a native arm64 Wine
that runs x86 programs through [FEX](https://github.com/FEX-Emu/FEX). The
settings they share are in [`profile.sh`](../bin/lib/profile.sh), and each
script's header says what it builds and stages.

- Wine is upstream Wine with our series on top, the branch
  [`arm64-patched`](https://github.com/athei/wine/tree/arm64-patched) of
  athei/wine, some of it from Hadron. It is configured against Homebrew
  with the allowlist in [`build-wine.sh`](../bin/build-wine.sh), plus the
  floor overrides ([macOS floors](maintenance.md#macos-floors)).
- `WINE_ARCHS` pairs aarch64 with arm64ec, so x64 code runs as ARM64EC,
  and adds i386 for WoW64.
- FEX is our fork ([FEX](#fex)). Built-in compatdb rules keep no-execute
  on in 32-bit processes
  ([`builtin::force_nx`](https://mach9.app/compatdb_core/builtin/fn.force_nx.html))
  and turn on FEX's reduced x87 precision
  ([`builtin::fex_reduced_x87_precision`](https://mach9.app/compatdb_core/builtin/fn.fex_reduced_x87_precision.html)).
- Direct3D comes from [DXMT](#dxmt), [vkd3d-proton](#vkd3d-proton) and
  [mtld3d](#mtld3d), and D3D12 from [Mullion](#mullion) where a rule says
  so, in the trees `DXGI_IMPLS`, `D3D12_IMPLS`, `D3D9_IMPLS` and
  `D3D8_IMPLS` name.
  Their 64-bit DLLs are ARM64X: an x64 game loads the ARM64EC half, so
  they run natively and only the game's own code goes through FEX, and a
  native ARM64 program loads the ARM64 half.
- Vulkan runs on KosmicKrisp ([Vulkan](#vulkan)), OpenGL on Zink
  ([OpenGL](#opengl)).
- Media decoding runs on a GStreamer built here ([GStreamer](#gstreamer)).
- A [Wine SDK](#wine-sdk) is staged for the PE code built outside Wine.
- The loader runs from a signed app bundle with 4K pages
  ([Loader app](#loader-app)).

## Requirements

- An Apple silicon Mac and a macOS SDK at least as new as `MACOS_FLOOR`.
- Homebrew at `DEPS_PREFIX` with the formulae in
  [`brew-formulae`](../pins/brew-formulae), which a CI build installs.
  Their bottles can be above the floor, also on the floor's major macOS
  version; a CI build replaces those
  ([Homebrew libraries and the floor](#homebrew-libraries-and-the-floor)).
- Xcode's Metal toolchain (`xcrun metal`), for the shaders of DXMT and
  Mullion, and for `metal-objdump` in the bundle step.
- [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) at `MINGW_DIR`,
  with its arm64ec toolchain. The scripts append its `bin/` to `PATH`;
  never prepend it, since its unprefixed `clang` breaks configure's host
  compiler detection.
- Rust with the `RUST_TARGET` target, for `compatdb.so` and for the check
  of the Wine source's test selection that `build-wine.sh` runs before it
  builds.
- A code signing identity in the keychain whose certificate
  [`signing/loader.provisionprofile`](../signing/loader.provisionprofile)
  lists.
- Network access:
  - The bundle step resolves each fork's ref (`*_REF` or its `*-src.ref`,
    [paths](#paths)), gets the loader's secure timestamp and fetches
    Microsoft's root and disallowed lists
    ([trusted roots](#trusted-roots)).
  - `build-fex.sh`, `build-mesa.sh`, `build-dxmt.sh`,
    `build-vkd3d-proton.sh` and `build-mullion.sh` resolve their ref
    against `*_REPO` on every run, which needs the network unless `*_REPO`
    is a local clone.
  - When they build: `build-vkd3d-proton.sh` and `build-mullion.sh` for
    the submodules,
    `build-mesa.sh` for a new Vulkan loader or Python environment,
    `build-gstreamer.sh` unless its clone and wraps are already there, and
    `build-gfxreconstruct.sh` unless its clone is, and for a configure
    without the build tree's `_deps` (a first build or `--clean`), which
    fetches LZ4, Zstandard and zlib.
- For the [deqp-vk suite](#deqp-vk-suite) only, which no CI build runs:
  `build-vk-gl-cts.sh` needs git, CMake, Ninja and Python 3, all of them
  build tools of `brew-formulae` or macOS, and the network for its clone
  and the sources VK-GL-CTS's `external/fetch_sources.py` fetches.
- For the [vkd3d-proton suite](#vkd3d-proton-suite) only, which no CI
  build runs: `build-vkd3d-proton-tests.sh` needs what
  `build-vkd3d-proton.sh` needs (git, Meson, Ninja, glslang, llvm-mingw)
  and the network for its clone.
- For the [Mullion suite](#mullion-suite) only, which no CI build runs:
  `build-mullion-tests.sh` needs what `build-mullion.sh` needs and Python
  3, and the network for its clone; the runner needs Python 3, and the
  network once for Microsoft's shader compilers.
- For the bundle step on a Mac with a Metal 4 GPU, and for the
  conformance runner's `--validation`: Khronos' validation layers, which
  `build-vulkan-validation-layers.sh` builds with the same tools, and the
  network for its clone and the sources the layers'
  `scripts/update_deps.py` fetches
  ([what the bundle step checks](#what-the-bundle-step-checks),
  [validation layers](#validation-layers)).

## Commands

| Script | What it does |
|--------|--------------|
| [`build-wine.sh`](../bin/build-wine.sh) | Runs `build-mesa.sh`, `build-gstreamer.sh` and `build-gfxreconstruct.sh`, builds Wine and the [Wine SDK](#wine-sdk), then runs `build-fex.sh`, `build-dxmt.sh`, `build-vkd3d-proton.sh` and `build-mullion.sh`; passes `--clean` on to each of them |
| [`build-mesa.sh`](../bin/build-mesa.sh) | The Vulkan loader, KosmicKrisp, and EGL with Zink ([Vulkan](#vulkan), [OpenGL](#opengl)) |
| [`build-gstreamer.sh`](../bin/build-gstreamer.sh) | GStreamer with glib and FFmpeg ([GStreamer](#gstreamer)) |
| [`build-gfxreconstruct.sh`](../bin/build-gfxreconstruct.sh) | GFXReconstruct's capture layer and tools ([Vulkan capture](#vulkan-capture)) |
| [`build-fex.sh`](../bin/build-fex.sh) | FEX's emulator DLLs and their unix halves ([FEX](#fex)) |
| [`build-dxmt.sh`](../bin/build-dxmt.sh) | DXMT, after a Wine build ([DXMT](#dxmt)) |
| [`build-vkd3d-proton.sh`](../bin/build-vkd3d-proton.sh) | vkd3d-proton's D3D12 DLLs, after a Wine build ([vkd3d-proton](#vkd3d-proton)) |
| [`build-mullion.sh`](../bin/build-mullion.sh) | Mullion, after a Wine build ([Mullion](#mullion)) |
| [`bundle-wine.sh`](../bin/bundle-wine.sh) | Assembles the bundle, signs the loader and checks the result ([what the bundle step checks](#what-the-bundle-step-checks)) |
| [`build-vk-gl-cts.sh`](../bin/build-vk-gl-cts.sh) | `deqp-vk` for the [deqp-vk suite](#deqp-vk-suite); not run by `build-wine.sh` |
| [`build-vkd3d-proton-tests.sh`](../bin/build-vkd3d-proton-tests.sh) | vkd3d-proton's d3d12 test program for the [vkd3d-proton suite](#vkd3d-proton-suite); not run by `build-wine.sh`, and not in the bundle |
| [`build-mullion-tests.sh`](../bin/build-mullion-tests.sh) | Mullion's own tests for the [Mullion suite](#mullion-suite), after a bundle; not run by `build-wine.sh`, and not in the bundle |
| [`build-vulkan-validation-layers.sh`](../bin/build-vulkan-validation-layers.sh) | Khronos' Vulkan validation layers, for the bundle step's checks that run under them ([what the bundle step checks](#what-the-bundle-step-checks)) and the runner's `--validation` ([validation layers](#validation-layers)); not run by `build-wine.sh`, and not in the bundle |

The flags are in [building.md](building.md#commands). The component
scripts also run alone.

- FEX, Mesa, DXMT, vkd3d-proton and Mullion are fetched from their
  `*_REPO` at the ref their `*-src.ref` names, or their `*_REF` when it is
  set ([paths](#paths)). A commit that is only in a local clone is built
  only with `*_REPO` set to that clone.
- Each staged directory (`*_DIST`) holds a `KEY` line naming what it was
  built from: the source commit, the hashes of the scripts, the tool
  versions (`dist_key` in `profile.sh`, and each script's key function).
- A script builds nothing when its directory is complete and has the
  `KEY` it would write now (`skip_current_dist`); `--clean` deletes the
  directory. DXMT and Mullion also build whenever the Wine source has
  uncommitted changes. A build tree copied from another build root is
  refused (`check_copied_trees`); copy only the staged directories.
- `--print-key` prints that `KEY` and exits; the release workflow keys
  its caches on it ([other caches](maintenance.md#other-caches)).
- `WINE_BUILD_CCACHE`, the absolute path of a ccache, runs the compilers
  of Wine, Mesa and FEX through it (`profile.sh`). It changes neither
  configure results nor what is built, and needs no `--clean`. DXMT and
  vkd3d-proton do not use it.

## Paths

Every tree lives under `build/` and the bundle in `dist/wine`, in the
[layout](building.md#layout). Each variable below overrides the default of
the same name, set in [`profile.sh`](../bin/lib/profile.sh) or, for
`MINGW_DIR`, `CACHE_DIR` and the `VK_GL_CTS_*`, `VKD3D_PROTON_TESTS_*`,
`MULLION_TESTS_*`, `VULKAN_VALIDATION_LAYERS_*` and `GFXRECONSTRUCT_*`
ones, at the top of the scripts that use them. Each override is read
through `path_setting` in
`profile.sh`, which makes a relative one absolute, from the directory the
script was started in, and drops a trailing slash; a `*_REPO` that names a
directory relative to it is made absolute the same way. A
`MACOSX_DEPLOYMENT_TARGET` may raise the floor but not lower it.

| Variable | What it is |
|----------|------------|
| `WINE_SRC` | The Wine source, a checkout of athei/wine |
| `BUILD_DIR` | The Wine build tree; also holds cargo's target directories for `compatdb.so` and for the test selection check, one per checkout of this repository (`COMPATDB_TARGET` in [`bundle-wine.sh`](../bin/bundle-wine.sh), `CONFORMANCE_TARGET` in [`build-wine.sh`](../bin/build-wine.sh)) |
| `X86LIBS_BUILD_DIR` | The x86 tree for the SDK's x86_64 archives and [graphics tests](#graphics-tests) |
| `WINE_SDK_DIR` | The [Wine SDK](#wine-sdk) |
| `FEX_REPO`, `MESA_REPO`, `DXMT_REPO`, `VKD3D_PROTON_REPO`, `MULLION_REPO` | The repositories the forks are fetched from |
| `FEX_REF`, `MESA_REF`, `DXMT_REF`, `VKD3D_PROTON_REF`, `MULLION_REF` | The branch, tag or commit of that repository to build instead of the one its `*-src.ref` names, such as a candidate branch in a worktree of the fork's checkout (point `FEX_SRC` and `MESA_SRC` at other clones then: by default they are those checkouts, which the build would move to the candidate); the bundle step checks the staged commit against the same ref, so it needs the same variables |
| `FEX_SRC`, `MESA_SRC` | The local clones `build-fex.sh` and `build-mesa.sh` check out |
| `FEX_BUILD_DIR`, `MESA_BUILD_DIR`, `DXMT_BUILD_DIR`, `VKD3D_PROTON_BUILD_DIR`, `MULLION_BUILD_DIR`, `GSTREAMER_BUILD_DIR` | Each component's trees, and the clones its script keeps there |
| `DXMT_LLVM`, `MULLION_LLVM` | The LLVM static libraries the `winemetal.so` of DXMT (LLVM 15) and of Mullion (LLVM 23) link |
| `FEX_DIST`, `MESA_DIST`, `DXMT_DIST`, `VKD3D_PROTON_DIST`, `MULLION_DIST`, `GSTREAMER_DIST` | What the bundle installs from each component, with the commits it was built from; by default inside the component's build directory |
| `LOADER_PROFILE` | The provisioning profile the loader is signed for |
| `VK_GL_CTS_BUILD_DIR`, `VK_GL_CTS_DIST` | The tree of [`build-vk-gl-cts.sh`](../bin/build-vk-gl-cts.sh), with its VK-GL-CTS clone, and the `deqp-vk` it stages |
| `VKD3D_PROTON_TESTS_BUILD_DIR`, `VKD3D_PROTON_TESTS_DIST` | The tree of [`build-vkd3d-proton-tests.sh`](../bin/build-vkd3d-proton-tests.sh), with its vkd3d-proton clone, and the test program it stages; the conformance runner takes another directory with `--vkd3d-proton-tests` |
| `MULLION_TESTS_BUILD_DIR` | The tree of [`build-mullion-tests.sh`](../bin/build-mullion-tests.sh), with its Mullion clone and the meson tree of the tests; the conformance runner takes another directory with `--mullion-tests` |
| `MULLION_TESTS_WINE` | The installed Wine `build-mullion-tests.sh` links the tests against, `dist/wine` by default: a full bundle carries the Wine SDK |
| `VULKAN_VALIDATION_LAYERS_BUILD_DIR`, `VULKAN_VALIDATION_LAYERS_DIST` | The tree of [`build-vulkan-validation-layers.sh`](../bin/build-vulkan-validation-layers.sh), with its clone and the sources it builds on, and the layers it stages, which the bundle step reads; the conformance runner takes another directory with `--validation-layers` |
| `GFXRECONSTRUCT_BUILD_DIR`, `GFXRECONSTRUCT_DIST` | The tree of [`build-gfxreconstruct.sh`](../bin/build-gfxreconstruct.sh), with its clone, and the layer and tools it stages, which the bundle step and [`bench/gfxr-replay.sh`](../bench/gfxr-replay.sh) read |
| `MINGW_DIR` | llvm-mingw |
| `CACHE_DIR` | Downloaded redistributables |

## Runtime

The variables are listed in the
[README](../README.md#environment-variables).

msync is CrossOver's implementation of Windows synchronization objects on
Mach semaphores and shared memory, which saves wineserver round trips.

- Only the wineserver reads `WINEMSYNC`. Unset or a non-zero number, msync
  is on. Any other value (`0`, empty, not a number) turns it off, and Wine
  synchronizes through wineserver requests as upstream Wine does.
- Set `WINEMSYNC=0` where the wineserver session starts, normally the
  launcher's first Wine process. It takes effect only for a new session,
  and every process of the session follows the wineserver.
- A per-game compatdb `env` rule cannot turn msync off reliably: the game
  only starts the wineserver when no session is running yet.
- When the wineserver ends, however it ends, every process of its session
  ends too, with msync on or off.
- With msync on, the wineserver prints `msync: up and running.` on its
  standard error and registers a launchd service named
  `wine-<dev>-<inode>-msync` (`launchctl print gui/<uid>` lists it for a
  wineserver of the GUI login session).
- When it cannot register that service, it prints an `msync: error:` line
  and runs the session without msync. The messages are in
  [`server/msync.c`](https://github.com/athei/wine/blob/arm64-patched/server/msync.c).

`WINENCPU` limits the number of processors Wine reports, for programs that
misbehave with many.

- Set it where the session starts, like `WINEMSYNC`. Each process limits
  the count it reports itself, but the `CentralProcessor` registry keys
  and `NUMBER_OF_PROCESSORS` are written once per session, and FEX's
  emulated CPUID reads those keys, so a value set later for one game
  leaves them at the session's count.
- A value of 0, one that is not a number, or one above the real count is
  ignored.

## FEX

FEX runs the x86 code of a process; Wine loads it as the emulator DLLs of
`aarch64-windows` and `i386-windows`. FEX is
[athei/FEX](https://github.com/athei/FEX) at the ref in
[`fex-src.ref`](../pins/fex-src.ref): upstream FEX plus our commits. Three
of its modes differ from upstream. They are emulator settings, changed
with FEX's own variables, not compatdb settings.

- Memory ordering. With `FEX_HARDWARE_TSO` unset or `1`, FEX runs x86 code
  with the hardware x86 memory ordering (TSO) instead of emulating it with
  ordered loads and stores. It switches a thread to TSO when the thread
  enters x86 code and back at its syscalls and unix calls, since native
  code runs slower in it. `0` makes FEX emulate the ordering; any other
  value logs an error and does the same. The [loader app](#loader-app)'s
  entitlement gates the mode.
- AFP. x86_64 programs, which run as ARM64EC, run without AFP (the Arm
  floating-point behaviour FEX uses to match x86): the floating-point mode
  would have to change at every call between x86 and native code, which
  costs more than AFP saves. `enableafp` in `FEX_HOSTFEATURES` turns it
  back on. i386 programs keep AFP.
- Split locks. Arm has no atomic for a locked operation whose operand
  crosses a 16-byte boundary, so FEX makes it in two steps. With
  `FEX_STRICTINPROCESSSPLITLOCKS` unset or `1`, one lock per process keeps
  these operations apart; with `0` two of them on one operand can lose an
  update. A thread that another process ends while it holds the lock keeps
  the others waiting for at most about 10 ms. Operations of another
  process, and stores or aligned atomics that hit a part of the operand,
  do not take the lock. An operand the program cannot write raises the
  exception at the locked instruction, and nothing of the operation is
  stored.
- FEX reads its options from the Windows environment block, which
  compatdb.so has already rewritten, so a compatdb `env` entry sets one
  for one program. A FEX config file does not override such an entry.

Self-modifying code also differs. In FEX's default mode (`FEX_SMCCHECKS`
unset or `mtrack`), FEX write-protects a writable page once it compiles
code from it, and a write to the page faults and drops that code. A
system call that writes into the page takes no such fault: Wine writes
anyway and queues the write for FEX, which drops the code before the
call returns to the program. A page whose writes keep faulting at
addresses that faulted before, such as variables in the code section of
a patch DLL, stays writable from then on, and the code compiled from it
checks each instruction before it runs it, as all code does under
`FEX_SMCCHECKS=full`. A protect that makes the page read-only or not
executable, or a free or unmap of it, ends that.

Mods write the same bytes into a game's code every frame, or only make its
pages writable and read-only again. Each time drops the code of the page.
FEX's code buffer never reuses the space of dropped code, and a full buffer
(128 MB) drops all code at once, which stops a game until its code is
compiled again. So FEX keeps code that it compiled again after a drop, and
takes it back when the bytes it was compiled from are as they were:

- It keeps the last four versions of the code at an address, for up to 16384
  addresses, until the code buffer is replaced. One address more drops them
  all, so a program that changes the pages of more code than that every frame
  compiles it every frame.
- Before it takes code back, it checks that the pages can still be executed
  and carry no guard. If not, the program gets its exception as it would from
  a compile.
- Code that gets new bytes every time still compiles every time and fills the
  buffer. So does code from the disk cache (`FEX_DISKCACHE=1`), code on pages
  that are not write-protected, code compiled while a debug register or the
  trap flag is set, and all code of a program that FEX's Mono hacks apply to.

Code in a view of a section that another mapping can write is never
write-protected and runs checked: a write through another view, in this
process or another, takes no fault on the view FEX compiled from. FEX asks
Wine once for the code it compiles from a view, and Wine's answer is final
until the view is unmapped:

- For a section made from a file, the answer is yes when the file was
  opened for writing, whatever views exist.
- For a section without a file, the answer is yes as long as the section
  exists: a handle to it is open in any process, or the wineserver holds it.
  The program could map another view then.
- Once that section is gone, the answer is yes only while another view of
  the same pages exists, in any process and with any protection, or existed
  in a process when it ended. Copy-on-write views do not count. A view
  without write access does, although it cannot write the section: a protect
  to `PAGE_WRITECOPY`, which `WriteProcessMemory` makes, gives it private
  pages.

So a loader that unpacks a program into such a section, unmaps the writable
view and closes the section before it runs the code, as the one of the
OctoWoW Forever client does, runs that code without checks. A
`WriteProcessMemory` from another process into such a view reaches code that
is already compiled when FEX next processes the work other processes
queued, as for private memory: when a thread compiles code or returns from
a system call. A thread that learns of the write from memory alone, without
either, can run the old code.

Once the program flushes the instruction cache on any such view, as a JIT
does after each method it writes, FEX stops checking all of them in that
process for good. The mark is per process because a JIT keeps all its
executable memory in views of one section and flushes only some of them:
.NET's `ExecutableAllocator` maps its code, stub and precode heaps from one
section, and on x64 only its JIT flushes (`UnsafeJitFunction`). The flush
must be the program's own call that touches such a view: the one
kernelbase's `WriteProcessMemory` makes after its write, a flush another
process makes in this one, and a flush of private memory or an image do
not count. From then on an executable and writable view of such a section
is write-protected again at its next compile, like any such page, so writes
through the view itself are caught again; a never-flush writer that writes
through another view runs the old code, as before.

## Wine SDK

PE code built outside Wine links against Wine's `libwinecrt0.a` and
`libntdll.a` and runs `winebuild` to mark itself a builtin.
`build-wine.sh` stages all of it in one directory, in the layout of an
installed Wine, with a `WINE_COMMIT` file naming the Wine source commit.
What goes in, and why, is the Wine SDK step of
[`build-wine.sh`](../bin/build-wine.sh).

- A full bundle carries the same files, so the bundle is an installed Wine
  with its SDK. [mtld3d](https://github.com/athei/mtld3d) builds against
  an installed Wine; its
  [`docs/BUILDING.md`](https://github.com/athei/mtld3d/blob/main/docs/BUILDING.md)
  lists what that build needs.
- `build-dxmt.sh` and the bundle step refuse an SDK whose `WINE_COMMIT` is
  not the Wine source's current commit.

### Graphics tests

The SDK and a full bundle carry Wine's graphics conformance tests,
dinput's, user32's and ws2_32's, as
`lib/wine/tests/<pe-dir>/<name>_test.exe`, to test the bundle's own stack
(mtld3d, DXMT, wined3d, the Vulkan loader, DirectInput, win32u's and the
Mac driver's display code, and the wineserver's sockets) with nothing but
the bundle.
mtld3d's conformance suite runs the `d3d9_test.exe` of both directories
and the i386 `d3d8_test.exe`.

- The tests are `WINE_TESTS` in
  [`wine-tests.sh`](../bin/lib/wine-tests.sh), built for `TEST_PE_DIRS` of
  [`profile.sh`](../bin/lib/profile.sh), the x86 architectures games use,
  unless their entry names the directories. An x86_64 test runs as ARM64EC,
  as an x64 game does. The list is kept out of `profile.sh`, whose hash
  keys every staged dist, so a change to it rebuilds no component.
- `dinput_test.exe` is also built as native ARM64 code, in
  `lib/wine/tests/aarch64-windows`. Its test drivers are built for the
  test's machine and load into the native ARM64 `winedevice.exe`; under
  i386 the driver tests skip (wow64), and an x86_64 driver does not load.
- Of `user32_test.exe` the runner runs only the `monitor` and `sysparams`
  units; its other `START_TEST` parts are `unlisted` in
  [`wine-tests.toml`](../conformance/wine-tests.toml). The two units change
  display modes, which the runner's prefix only emulates
  ([conformance runner](#conformance-runner)), so the Mac's display mode
  stays as it is, and write the saved mode and system parameters into that
  prefix, so each runs in a prefix of its own (`fresh_prefix`).
- `ws2_32_test.exe` is built for all three directories. Of its parts the
  runner runs `afd` and `sock`; `protocol` resolves names of hosts on the
  internet and is `unlisted`.
- They are plain executables, outside the directories Wine searches for
  modules.
- `lib/wine/tests/VERSION` holds the `wine --version` string of the Wine
  they were built from, so a copy of `lib/wine/tests` taken alone still
  names its build. mtld3d's conformance runner reads its first line.
- A full bundle's `lib/wine/tests/COMPONENTS` has a `<name>=<commit>`
  line for each component besides Wine that these scripts build from
  source and the tests run on (`TEST_COMPONENTS` in
  [`bundle-wine.sh`](../bin/bundle-wine.sh)), so results from two bundles
  show what each ran on. vkd3d-proton's commit is the one with our patches
  ([vkd3d-proton](#vkd3d-proton)). The SDK has no such file.
- `d3d12_test.exe` is built for x86_64 only, as D3D12 is 64-bit only in
  the bundle. It needs a `dxgi` value with D3D12, `dxmt-vkd3d`
  ([vkd3d-proton](#vkd3d-proton)) or `dxmt-mullion`.
  On the `wined3d` tree the loader stops it with `c0000135` (a missing
  DLL) and it exits with 53.

To run one in a prefix of its own, copy it out of the bundle and give the
copy's path to the bundle's `wine`, with the names of the parts to run
(all without a name; the names are the `START_TEST` entries in the test's
sources). mtld3d writes its shader cache and logs beside the executable,
and a file added inside `wine.app` breaks the bundle's signature:

```bash
mkdir -p /tmp/gfx-tests
cp -c dist/wine/lib/wine/tests/x86_64-windows/d3d9_test.exe /tmp/gfx-tests/
WINEPREFIX=/tmp/gfx-prefix dist/wine/bin/wine /tmp/gfx-tests/d3d9_test.exe device
```

The test picks its Direct3D tree through compatdb as a game does, so a
`WINE_COMPATDB` rule for `d3d9_test.exe` puts it on another tree
([recipes](https://mach9.app/compatdb_core/#recipes)).
It prints a summary line per part and exits with the number of failed
checks, at most 255.

To run single test functions of a part, set `WT_ONLY` to their keys, a
comma-separated list; `WT_SKIP` runs all but the listed ones, and
`WT_LIST=1` prints a `wt-list:<key>` line per test function and runs none.
The parts `wine-tests.toml` marks `whole`, and every part of
`d3d9_test.exe`, ignore them (`winetest_selected()` in Wine's
`include/wine/test.h`, [conformance runner](#conformance-runner)).

#### Conformance runner

The crate in [`conformance/`](../conformance) runs these tests on a bundle
and compares the results with baselines committed here, so a fork sync or
a component upgrade shows what changed, test by test. Each test function
runs in a process of its own, so a crash or stall loses only that function.

```bash
cargo run -p conformance -- run d3d11 dxgi   # compare with the baselines
cargo run -p conformance -- record d3d11     # write the baselines again
```

- A suite is a test executable of
  [`wine-tests.toml`](../conformance/wine-tests.toml), named without
  `_test.exe`, or `all` for every one. Direct3D 9 and Direct3D 8 are no
  suites: mtld3d's conformance suite covers them.
- A key is one test function of a unit (a `START_TEST` part), named after
  the function, in one leg: a PE directory of the tests the executable is
  built for (`pe_dirs` in `wine-tests.toml`, `--leg` of `run` and
  `record`). A unit that `wine-tests.toml` marks `whole` runs as one
  process with the key `*`. A `START_TEST` part in the `unlisted` list of
  its executable is no unit and never runs.
- A test function in the `excluded` list of its unit never runs either, and
  `--only` refuses it with the reason the list gives. The five of
  `ws2_32`'s `sock` send packets to other hosts: a conformance run sends
  nothing beyond the Mac.
- On macOS `sock/test_reuseaddr` fails where two sockets listen on one
  address with `SO_REUSEADDR`: Windows gives a connection to the first
  socket, macOS to the one bound last, and it leaves the connection
  unanswered when that one does not listen. The server would have to hold
  back the second `bind()` until the first socket closes.
- `run --help` and `record --help` list the options.
- Each invocation boots a fresh prefix with the launcher's emulated
  display modes and the retina and DPI values its automatic setting gives
  on a Retina display (`SETTINGS` in
  [`session.rs`](../conformance/src/session.rs)). Record baselines on a
  Retina display. The runner refuses to start while a wineserver of the
  same bundle runs.
- The tests of an invocation share its prefix, except for an executable
  that `wine-tests.toml` marks `fresh_prefix`, whose tests change what
  later tests read (`user32`): each of its test processes, and the next
  test process of another executable, runs in a prefix made fresh for it.
- Each test process should become the active application: one that stays
  in the background gets no activation or focus events, which the ddraw
  `test_coop_level_mode_set` tests are about. macOS does not activate a
  process while another application is active, so `run` and `record` make
  the runner a regular application that takes the activation when it
  starts, hands it to each Wine process of its prefix that asks for it,
  and takes it back from any other application in between
  ([`activation.rs`](../conformance/src/activation.rs)). The line before
  the result counts both, and a warning follows when the runner took it
  back far more often than it handed it out: another application kept
  taking it. Leave the keyboard and mouse alone until the run ends.
- Several runs can work side by side, each with a bundle and a state
  directory of its own. One of them at a time has the claim on the
  activation, two lock files `/tmp/mach9-conformance-<uid>.*` that the
  kernel unlocks when a runner dies:
  - The other runs start their test processes without the activation, say
    so once and count them in the line before the result.
  - A key that `wine-tests.toml` names in `needs_activation` waits until
    its run has the claim. The run that has it lets go before its next
    test process, for the Mullion suite its next batch, so a test process
    of the run with the claim does not lose the activation to another run.
    A line names such a key when the runner did not hand it the
    activation; one that lost it midway to another application is not
    named.
  - The second run of a key waits for the claim too. A key whose result
    changed only because it ran in the background is then unstable, for
    `record` as well.
  - A test process of a run without the claim can become active for a
    moment, when macOS picks it after another process exits.
  - Only ddraw's `test_coop_level_mode_set` tests are named: the faults of
    mach9 #119 showed only while the process was active. A key whose result
    turns out to depend on the activation belongs there too.
- `run` and `record` refuse to start on a locked screen, where no process
  becomes active (`IOConsoleLocked` of `ioreg -n Root -d1`). They check
  the selection, the bundle, the baselines, the triage file, the state
  directory and the running wineservers before they take the activation.
- dinput's `joystick8`, `force_feedback` and `hotplug` tests take their
  virtual test devices to be the only game controllers, and fail and crash
  with a real one attached (mach9 #244). So `run` and `record` refuse a
  selection with a unit of an executable that `wine-tests.toml` marks
  `no_game_controller` (`dinput`) while macOS lists a HID device with the
  joystick, gamepad or multi-axis controller usage of the generic desktop
  page (`ioreg -r -c IOHIDDevice`,
  [`controllers.rs`](../conformance/src/controllers.rs)). The error names
  each device. They check before they start and again before each unit and
  second pass of that executable; a controller attached during a run stops
  it there, and the same command continues once it is off. A selection
  without such an executable never reads the list.
- WindowServer loses Mach ports with every application that registers
  with it, and each test process is one, as is the AutoFill helper AppKit
  starts for it. When its port table is full, the kernel kills it and the
  session is logged out (mach9 #190). `run` and `record` read its port
  count with `top` before they start, before each unit and before a
  second pass, and stop above a threshold with an error that says to log
  out and in, or restart the Mac, which starts a new WindowServer
  ([`window_server.rs`](../conformance/src/window_server.rs)). The same
  command then continues where it stopped. A count that cannot be read
  stops a run before it starts and only prints a warning later. The run
  prints the count when it starts, and after the totals the count at the
  end and how much it changed.
- A test process runs a copy of its executable in the runner's working
  directory, `work/tests/<suite>/<leg>/` of the state directory, not the
  one in the bundle or in vkd3d-proton's dist: a run writes nothing beside
  an executable in a tree it did not make. mtld3d writes its shader cache
  (`mtld3d_shaders.bin` and its `.lock`) and its logs
  (`mtld3d-logs/<exe>-<pid>.log`) beside the executable, which inside
  `wine.app` breaks the bundle's signature. The copy keeps its file name
  and each suite's copy has a directory of its own, so vkd3d-proton's
  program still has nothing beside it. On APFS the copy is a clone. Like
  vkd3d-proton's and DXMT's caches, they last until the working directory
  is made fresh, at the next invocation or fresh prefix.
- `run` and `record` read `codesign --verify --strict -vv` of the
  bundle's `wine.app` before and after the run
  ([`seal.rs`](../conformance/src/seal.rs)) and fail with exit code 2 when
  a file codesign names as added, modified or missing came or went during
  the run, or when a bundle that verified before no longer does; the error
  names the files. The check comes after the session ends and before
  `record` writes anything, so such a `record` writes no baseline; once
  the files are gone, the same command continues from its resume files.
  A bundle that does not verify before the run, such as one with a binary
  swapped in by hand, is no error, and a line says so.
- Every process gets the caller's environment without the variables that
  change Wine, the libraries it loads, its graphics stack or the test
  framework (`SCRUBBED` in
  [`environment.rs`](../conformance/src/environment.rs)). The runner sets
  no `WINEDLLOVERRIDES`: the DLL overrides are those of compatdb's
  built-in rules, as in a game's prefix, which keep the Gecko installer
  from opening a dialog; the bundle's [Wine Mono](#wine-mono) keeps the
  Mono one closed. Mullion's `run.py` sets its own for the
  [Mullion suite](#mullion-suite).
- Every Wine process of `run` and `record` gets `DEFAULT_WINEDEBUG` (in
  [`environment.rs`](../conformance/src/environment.rs)) as its
  `WINEDEBUG`: Wine's `err` class of every channel without `fixme`, and
  the `seh` and `loaddll` channels. `run --winedebug` appends its channels
  to it, and `record` refuses the option, so a baseline is recorded under
  the default. A test that crashes or stalls once and passes when it runs
  again leaves only its raw log, which then has its `err:` lines, the
  `trace:seh:dispatch_exception` line of a fault and the load address of
  each module. Their lines count as output for the stall limit. The tests
  of the [Mullion suite](#mullion-suite) run without `+seh`.
- Before it trusts a result, the runner checks the test process's
  `compatdb:` lines ([logging](compatdb.md#logging-and-verification))
  against the `expect` of its executable in `wine-tests.toml`, and stops on
  any other implementation. Every test process also has to have
  `emulate_modeset = true` from the built-in rule: the session sets no
  `EmulateModeset`, so a missing hook would switch the display.
- `record` writes `conformance/baselines/<suite>.txt`, which nobody edits
  by hand; `run` needs one. Its header has the bundle's `VERSION` and
  `COMPONENTS`, whose differences a run reports without failing. The
  format is in [`baseline.rs`](../conformance/src/baseline.rs).
- A `record` of part of a suite (`--leg`, `--only`) refuses a bundle whose
  header differs from the baseline's, except in a component the baseline
  does not name, which is new, such as `mullion` (`conflicts` in
  [`header.rs`](../conformance/src/header.rs)).
- `run` and `record` do not start a test whose baseline line is `stall`,
  nor one that `triage.txt` marks `slow`: a stalled test costs the idle
  limit on every run and nearly always stalls again, and a slow one takes
  too long for every run (`skipped_keys` in
  [`runner.rs`](../conformance/src/runner.rs)).
  - The baseline line stands for its result: `run` counts it as a match,
    and `record` writes the line again unchanged.
  - Its progress line ends in `(baseline, not run)`, and the totals name,
    per suite, the number of stalled and of slow keys, each with the option
    that runs them.
  - `--stalled` runs the stalled ones as well, for a change that is
    expected to fix one, and `--slow` the slow ones. A key marked `slow`
    counts as slow whatever its baseline status. `--only` runs the keys
    it names either way.
  - A `slow` key without a baseline line runs.
  - After a change to Mullion or its shader path, run the slow keys of the
    Mullion suite with `--slow` or `--only`: `record` keeps their old lines.
  - A unit that runs as a whole (`*`) always runs: its one key stands for
    every test function of the unit, so skipping it would drop them all.
  - A key that stalls for the first time runs as any other, and so does a
    new key, but for one case of the [Mullion suite](#mullion-suite):
    `record` runs them twice.
  - `record` of every test replaces `baseline-raw/<suite>/`, so a skipped
    key has no raw log there.
  - A resume file holds whether `--stalled` and `--slow` were given, so
    an invocation with one does not continue the state of one without it.
- A key's line holds its status and the counts of its failure, todo
  success and skip lines, read from the test's stdout alone; Wine's debug
  channels and `compatdb:` write to stderr, and the raw log holds both
  merged by lines. `unexplained=<n>` follows only on a key whose summary
  counts failures that no failure line shows: a check message without its
  own newline hides the next line, a write to stdout outside `test.h`'s
  print lock (the validation layers) can split a check line, and a child's
  lines can miss the pipe. More of them is a regression, as more failures
  are.
- People keep [`triage.txt`](../conformance/baselines/triage.txt) in the
  same directory: per test an issue and whether it is flaky or slow.
- `--dxgi <impl>` (`dxmt-vkd3d`, `dxmt-mullion` or `wined3d`) runs the suites on
  another DXGI-family tree. Every Wine process gets `WINE_COMPATDB` with
  the rule `exe=*;dxgi=<impl>` (`dxgi_rule` in
  [`environment.rs`](../conformance/src/environment.rs)), and the
  `compatdb:` check expects that tree instead of the `expect.dxgi` of
  `wine-tests.toml`. Without the option the runner sets no rule and the
  built-in rules give `dxmt-vkd3d`. `dxmt` is another name for it.
  - The option takes the suites whose `expect` names a `dxgi` (`d3d10`,
    `d3d10_1`, `d3d10core`, `d3d11`, `d3d12`, `dxgi`, `d2d1`, the
    [vkd3d-proton suite](#vkd3d-proton-suite) when named, and on
    `dxmt-mullion` the [Mullion suite](#mullion-suite)); `all` names the
    Wine suites among them and the Mullion suite, and another suite is an
    error.
  - `dxmt-mullion` differs from the default tree in D3D12 alone. It takes
    only the suites with D3D12 tests (`d3d12`, `dxgi`, `vkd3d-proton` and
    `mullion`), on their 64-bit legs; naming another one is an error.
  - A suite that needs D3D12, `d3d12` or `vkd3d-proton`, runs only on the
    legs where the tree has a `d3d12.dll` (`tree_legs` in
    [`runner.rs`](../conformance/src/runner.rs)). D3D12 is 64-bit only, so
    that is x86_64 at most, and the `d3d12:` keys of `dxgi` run on x86_64
    only too:

    | Tree | Legs of `d3d12` and `vkd3d-proton` |
    |------|------------------------------------|
    | `dxmt-vkd3d` | x86_64 |
    | `dxmt-mullion` | x86_64 |
    | `wined3d` | none: `all` leaves `d3d12` out, and naming either is an error |

  - The baselines of a tree are in `conformance/baselines/<impl>/`, with a
    triage file of their own
    ([`dxmt-mullion/triage.txt`](../conformance/baselines/dxmt-mullion/triage.txt));
    a tree without one reads as no notes. `--dxgi dxmt-vkd3d` is the default
    tree and uses `conformance/baselines/` itself, the baselines a run
    without the option records.
  - `record --dxgi <impl>` writes them, and its raw logs go to
    `baseline-raw/<impl>/<suite>/`. A resume file holds the tree, so a run
    on one tree does not continue the state of another; `--dxgi dxmt-vkd3d`
    and no option count as one tree.
  - The header of such a baseline names its tree, `# dxgi: <impl>`; the
    default tree's have no such line. `run` and a `record` of part of a
    suite refuse a baseline of another tree than that of `--dxgi`, so a
    file copied into the wrong directory is not compared with the run
    (`check_old` in [`runner.rs`](../conformance/src/runner.rs)).
  - Every tree shares the list of known validation messages,
    `conformance/baselines/validation.txt`.

  ```bash
  cargo run -p conformance -- record --dxgi dxmt-mullion all vkd3d-proton
  cargo run -p conformance -- run --dxgi dxmt-mullion d3d12
  ```

- `compare --dxgi <a> <b> [<suite>...]` prints, per suite, each test that
  passes on one tree and not on the other, with its outcome there, from
  the committed baselines of both trees; it runs nothing. Without a suite
  it takes each one with a baseline on both
  ([`compare.rs`](../conformance/src/compare.rs)).
  - It lists the tests that pass on both trees with another count of
    skips.
  - It warns when the two baselines name another Wine or another commit
    of a component both name: then the difference may be the build's.
  - It refuses a baseline whose `# dxgi:` line names another tree than
    that of its directory, as `run` does.

  ```bash
  cargo run -p conformance -- compare --dxgi dxmt-vkd3d dxmt-mullion
  cargo run -p conformance -- compare --dxgi dxmt-vkd3d dxmt-mullion d3d12
  ```

- The state directory, `build/conformance` in the
  [layout](building.md#layout) by default, serves one invocation at a
  time:
  - `runs/<run id>/` holds the raw logs of each invocation. The runner
    never deletes them; delete old runs by hand.
  - `baseline-raw/<suite>/` holds the logs of the last record of each
    suite, on the machine that recorded it only. For a resumed record a
    test's log is the one of each invocation that ran it, one after the
    other. A log whose run directory was deleted is named in a line and
    left out; `run --validation` stops there as an error, since it cannot
    read that test's messages.
  - `record` writes the baselines and `baseline-raw/` once every suite of
    the invocation is done.
- Interrupts:
  - `SIGINT`, `SIGTERM` or `SIGHUP` ends the prefix's Wine processes and
    exits with 130; a second signal ends the runner at once, and the next
    invocation ends what is left.
  - The terminal the run was started from is not the active application
    during the run, so a Ctrl-C typed there does not arrive. Choose Quit
    in the Dock menu of the runner's icon, or send `kill -INT <pid>` from
    a shell that does not need the keyboard of this Mac, such as an SSH
    session; the first output line names the pid. The runner also takes a
    Ctrl-C or Command-Q key event that reaches it as a stop request, but a
    key press during a run does not reach it reliably.
  - A Quit, Ctrl-C or Command-Q ends the run as the first signal does,
    but leaves the signal handling as it was: another Quit changes
    nothing, and the next signal still counts as the first, so only the
    signal after that ends the runner at once.
  - The same command continues where it stopped, unless the test
    executable, `VERSION` or `COMPONENTS` changed
    ([`resume.rs`](../conformance/src/resume.rs)).
- A process a test moved out of its process group runs on into later keys
  until a stall or a key that was not reached restarts the Wine session
  ([`exec.rs`](../conformance/src/exec.rs)).
- The suites need a Mac with a Metal 4 GPU, open windows and take the
  focus, so they run locally only;
  [`conformance.yml`](../.github/workflows/conformance.yml) runs only the
  crate's own tests.
- A change to the output parser is checked against the raw logs of earlier
  runs, a run's directory or `baseline-raw/`:
  [`tests/replay.rs`](../conformance/tests/replay.rs) parses each run of a
  test's log again and fails where the outcome differs from the
  `[conformance] parsed:` line of the log.

  ```bash
  CONFORMANCE_REPLAY=build/conformance/baseline-raw cargo test -p conformance --test replay -- --ignored --nocapture
  ```

| Result | Meaning | Exit code |
|--------|---------|-----------|
| Match | `run`: no change fails the run. `record`: a baseline with no unstable key | 0 |
| Regression | `run`: a key got worse, a new key crashes or stalls, or the run no longer lists a key | 1 |
| Stale baseline | `run`: a key got better or is new: record the suite | 1 |
| New validation messages | `run --validation`: a message of the [validation layers](#validation-layers) no known message names; the last line also gives the result of the comparison | 1 |
| Unstable | `run`: a changed key gave its baseline's result the second time. `record`: a key gave two results and is written with the higher status and the larger of each count | 1 |
| Error | Bad arguments, no baseline, a game controller during a dinput run, a run that changed the bundle's `wine.app`, or a bundle, state directory or implementation the runner cannot use; under `--validation` also layers that are missing or not at the pin, a test process that ran without them, and a resumed test whose log is missing | 2 |
| Interrupted | Stopped by a signal, or for `run` and `record` by a quit request or a stop key | 130 |

- The last line of the output names the result. What counts as worse or
  better, and what is only listed as `flaky` or `info`, is in
  [`diff.rs`](../conformance/src/diff.rs).
- `run` runs again each baselined key whose change fails the run; `record`
  each key whose result differs from the old baseline, new keys included.
  Both run them in the order the first pass did.
  Mark an unstable key `flaky` in the triage file.
- `record` refuses to record one leg or some keys of a suite on another
  build than its baseline's: record the whole suite.

After a regression:

- The second line of the output names the invocation's log directory. A
  test's log in it is `<leg>/<suite>/<unit>/<key>.log` (`whole.log` for a
  whole unit), with every run of the key and how each ended; a stall also
  leaves a sample beside it. A resumed test's log is in the directory of
  the invocation that ran it, which the resume file names, and a key whose
  two runs came from two invocations has a log in each.
- On the machine that recorded the baseline, `baseline-raw/<suite>/` has
  the same test's log from that record.
- Rerun one key alone, which also rules out a process an earlier key left
  running; `--only` takes a comma-separated list, whose keys run in the
  order a whole leg runs them, whatever the order of the list:

  ```bash
  cargo run -p conformance -- run d3d11 --leg x86_64 --only d3d11/test_create_device
  ```

- Trace a key with `--winedebug <channels>`, which `run` takes and
  `record` refuses. Every Wine process of the invocation gets the channels
  after the default in its `WINEDEBUG`. A later option for the same
  channel wins, and `-all` changes only the channels no option names. The
  traces go into the raw logs: a test's into its log, the session's into
  `session.log`. A trace slows a test and counts as output for the stall
  limit, so its result is that of the traced test, and its state is never
  continued without the option:

  ```bash
  cargo run -p conformance -- run ddraw --leg x86_64 --only ddraw7/test_coop_level_mode_set --winedebug +win,+event
  ```

- Record the suite again only once every regression is fixed or
  explained.

#### vkd3d-proton suite

The suite `vkd3d-proton` runs vkd3d-proton's own D3D12 tests
(`tests/d3d12.c` and the files it includes) through the conformance
runner, on whichever D3D12 the tree gives: vkd3d-proton on the default
tree, Mullion under `--dxgi dxmt-mullion`. It is opt-in: `all` leaves it
out, since it needs a build of its own, and no CI build runs it.

```bash
bin/build-vkd3d-proton-tests.sh                                       # build the test program once
cargo run -p conformance -- record vkd3d-proton                       # the default tree
cargo run -p conformance -- record --dxgi dxmt-mullion vkd3d-proton   # Mullion
cargo run -p conformance -- compare --dxgi dxmt-vkd3d dxmt-mullion vkd3d-proton
```

- [`build-vkd3d-proton-tests.sh`](../bin/build-vkd3d-proton-tests.sh)
  builds the program from the vkd3d-proton fork and ref the bundle's
  vkd3d-proton comes from (`VKD3D_PROTON_REPO`, `VKD3D_PROTON_REF`), with
  `-Denable_tests=true` and `-ffp-contract=off` (so `test_precise_mad`
  computes its expected MAD unfused), as an x86_64 Windows executable,
  and stages it as `x86_64-windows/vkd3d-proton_test.exe` in
  `build/vkd3d-proton-tests/dist`; `--vkd3d-proton-tests` names another
  dist.
- The program loads `d3d12.dll` and `dxgi.dll` by name, and nothing else
  sits beside it, in the dist or in the copy the runner runs
  ([conformance runner](#conformance-runner)), so Wine resolves them
  through compatdb's DXGI tree as it does for a game. The `compatdb:`
  check expects that tree, as for the Wine suites.
- It runs on x86_64 only, on every tree with D3D12, as D3D12 is 64-bit
  only in the bundle ([vkd3d-proton](#vkd3d-proton)). `--dxgi wined3d`
  refuses the suite (the table under `--dxgi` in the
  [conformance runner](#conformance-runner)).
- It has one unit, `d3d12`, whose keys are its test functions:
  `--list-tests` lists them, without those whose name holds `stress`, as
  vkd3d-proton's `tests/test-runner.sh` leaves them out, and
  `VKD3D_TEST_MATCH=<function>` runs one, without vkd3d-proton's shader
  cache (`invocation` in [`runner.rs`](../conformance/src/runner.rs)).
- [`vkd3d_output.rs`](../conformance/src/vkd3d_output.rs) reads its
  output into the same outcomes: `Test failed:` and `Todo succeeded:`
  lines, the summary's failures and skips, and its exit code, 1 with a
  failure and 0 without.
- The baselines are `vkd3d-proton.txt` beside those of the Wine suites,
  per tree. Their header adds `vkd3d-proton-tests=<commit>`, the commit
  of the program, so `record` of some keys refuses a program of another
  commit. A run without a recorded baseline stops with "record one
  first".
- A test that passes prints only its `begin` and `end` lines, so one
  that runs longer than `--idle-limit` (45 s) without a failure counts as
  a stall. Its run times are not measured yet; raise `--idle-limit` for a
  test that needs it, with `--stalled` or `--only` once its baseline is
  `stall`.

#### Mullion suite

The suite `mullion` runs Mullion's own tests (`tests/` of the Mullion
source, [Mullion](#mullion)) on the bundle's `dxmt-mullion` tree, through
Mullion's `tests/run.py`. It runs with `--dxgi dxmt-mullion` only, where
`all` takes it; the other trees leave it out, and naming it without that
option is an error. The bundle has only Mullion's D3D12, so the suite leaves
out the tests of Mullion's own D3D10, D3D11 and DXGI, whose names start with
`d3d10_`, `d3d11_` or `dxgi_`. It keeps `dxgi_replace` and
`dxgi_resize_queues`, which test the D3D12 queues and the release of a swap
chain that DXMT's DXGI makes (`Listed::in_suite` in
[`mullion_output.rs`](../conformance/src/mullion_output.rs)).

```bash
bin/build-mullion-tests.sh                                  # build the tests once per Mullion commit
cargo run -p conformance -- record --dxgi dxmt-mullion mullion
cargo run -p conformance -- run --dxgi dxmt-mullion all     # the Wine suites and this one
cargo run -p conformance -- run --dxgi dxmt-mullion mullion --only native/d3d12_gather_dxil \
  --shader-validation no-global-memory                      # one test under Metal's shader validation
```

- [`build-mullion-tests.sh`](../bin/build-mullion-tests.sh) builds
  Mullion's 64-bit meson tree with `-Denable_tests=true` and
  `-Db_ndebug=false` in `build/mullion-tests`, from the repository and ref
  the bundle's Mullion comes from (`MULLION_REPO`, `MULLION_REF`), linked
  against the bundle's Wine SDK (`MULLION_TESTS_WINE`, `dist/wine` by
  default). It writes `TESTS`, one line per test meson declares, and
  `COMMIT` last. `--mullion-tests` names another tree. The bundle carries
  none of it.
- The runner refuses a tree whose `COMMIT` is not the `mullion=` commit of
  the bundle's `COMPONENTS`: tests of another commit test what the
  bundle's Mullion may not have.
- The tests compile their HLSL with Microsoft's compilers, DXC and
  `d3dcompiler_47.dll` for arm64, x64 and x86. Before the run starts, the
  runner runs Mullion's `tests/compilers.py` into the compiler cache,
  `cache/mullion-compilers` beside `build/` and `dist/` (the `CACHE_DIR`
  of [`bundle-wine.sh`](../bin/bundle-wine.sh); `--mullion-compilers`
  names another). It downloads the DXC release and the
  `Microsoft.Windows.SDK.CPP` package once, checks the SHA-256 it pins and
  unpacks the DLLs. The bundle never takes files from there.
- run.py runs the tests in batches of 40 (`BATCH` in
  [`runner/mullion.rs`](../conformance/src/runner/mullion.rs)) in the
  session's prefix, with the bundle as its Wine and these options:
  - `--no-install`: the tests load the bundle's Mullion that the
    `dxgi=dxmt-mullion` rule gives them, not the libraries of the test tree;
  - `--compilers <cache>`: run.py copies the compilers into the prefix
    and refuses Wine's own `d3dcompiler_47.dll`;
  - `--fresh`: no result from run.py's cache in
    `~/Library/Caches/mullion-tests`;
  - `--family native-metal3,native`: run.py's default families, which it
    orders `native,native-metal3`, reversed on purpose. run.py runs every
    test of the first family before the second, so a test run as
    `native` has its `native-metal3` result already, and a stall leaves
    no test with a `native` result but no `native-metal3` one.
    `native-metal3` runs only the tests that load D3D12.
- The tests run under Metal's API validation: the runner sets
  `MTL_DEBUG_LAYER=1` for run.py, and a test whose log has a failed
  assertion of it fails. They run without Metal's
  [shader validation](#mullion-suite-under-shader-validation).
- A key whose baseline is `stall`, or that is marked `slow`, is not handed
  to run.py ([conformance runner](#conformance-runner)). A test with such
  a key in one family runs alone as the other family, when the baseline
  has a key of it there that is not skipped too, and not at all otherwise.
  So a `native_metal3` key that would be new for a test whose `native` key
  is skipped is neither run nor reported; the option that runs the skipped
  key runs it too.
- run.py writes into the user's `~/Library/Caches`: its cache of results
  and the most memory each test took (`Mullion/test-peaks.json`), which it
  waits for before it starts a test.
- The tests that run on the host (meson's `host` suite) do not run: they
  test the test tree's own build, not the bundle.
- The keys are the test names in the units `native` and `native_metal3`,
  on the `aarch64` leg; run.py's own list of known failures does not
  count. [`mullion_output.rs`](../conformance/src/mullion_output.rs)
  reads its report:

  | run.py | Outcome |
  |--------|---------|
  | `passed` | `ok` |
  | `skipped` | `ok` with `skipped=1` |
  | `failed: <n> wrong ...` | `fail` with `failed=<n>` |
  | another `failed` | `fail` with `failed=1` |
  | `exit status ...`, `failed: exception ...` | `crash` |
  | `still running after ...` | `stall` |
  | not run, such as a test whose compiler the prefix lacks | `not-reached` in `native`, or in the family of a run with one family |

  A test run.py does not run is a failure: `not-reached` ranks below
  `fail`. When run.py runs no test because of the Wine (`the Wine runs
  no aarch64 programs`, `no Wine runs here`), the run stops with its
  reason instead: such a run tests nothing of the tree.
- Each batch of run.py starts in the prefix the pass got: the first
  batch of a pass in a fresh one, and the next suite in a fresh one too,
  since run.py adds the compilers and `EmulateModeset` to it.
- The `compatdb:` block of each result's log must name the `dxmt-mullion`
  tree, as for the Wine suites. The key's log is run.py's log of the result; the
  output of each run of run.py is `run-py.<pass>.<n>.list.log` beside the
  units, and `record` copies both into `baseline-raw/dxmt-mullion/mullion/`.
  A key's log keeps the first 64 MiB of run.py's log.
- run.py's tests get `fixme-all,+loaddll` in place of `DEFAULT_WINEDEBUG`
  (the channels of `--winedebug` still follow): run.py writes each test's
  output to a file with no limit, and a test that faults in a loop wrote
  37 GB of `trace:seh` lines in ten minutes.
- run.py keeps to the meson timeouts of the tests, 600 s for most, and
  ends a test that failed and then wrote nothing for 30 s. A hung test
  that did not fail first runs to its timeout. The runner ends such a
  test once it wrote nothing for 45 s (`NO_PROGRESS` in
  [`runner/mullion.rs`](../conformance/src/runner/mullion.rs)): run.py
  writes what a test prints into its log in `meson-logs/tests`, and a
  change to a file there counts as output for the idle limit of the
  batch. The tests print a `step:` line per case. The time a test runs is
  no sign of a hang: under validation `d3d11_null_stage_indices` writes
  steady steps for longer than 90 s.
- A test that keeps writing never meets that limit, and run.py kills a
  test past its timeout only after its sampling, which lasts until the
  log has been quiet for 30 s. So the runner also ends run.py once one
  test's log has been the one written for its timeout, 20 s of run.py's
  sampling and 60 s more (`LEEWAY`, `log_limit`). The time limit of a
  batch is the timeout and 20 s of every test and family, plus 120 s.
- When run.py meets any of these limits, the runner ends it, restarts
  the session, records the test whose log changed last without a result
  as `stall`, and runs run.py again over what is left of the batch: a
  test with a `native` result is finished, since it ran as
  `native-metal3` before; one with a `native-metal3` result alone runs as
  `native`; one without a result runs as both. A run.py that stalls with
  no test running stops the run: before its first test, as on a machine
  under memory pressure, where run.py waits up to 30 minutes before it
  starts one, between two tests or after its last result.
- An interrupted invocation keeps the batches that ended: the same command
  runs only the tests without a result.
- The baseline is `conformance/baselines/dxmt-mullion/mullion.txt`. Its
  header adds `mullion-tests=<commit>`.

##### Mullion suite under shader validation

`run --shader-validation <checks>` also runs the tests of the mullion
suite, all or those of `--only`, under Metal's shader validation (run.py's
`--validate`). Use it for a change to Mullion's shader translation, its
bindings or its residency, on the keys that reach the change, to find an
access that gives the right result by luck. Compare its reports with those
of the same keys without the change.

| Checks | What Metal checks | Use |
|--------|-------------------|-----|
| `no-global-memory` | Textures, residency, threadgroup memory, interpolants and the call stack, but not most accesses of buffers (`MTL_SHADER_VALIDATION_GLOBAL_MEMORY=0`); an `Invalid load ... at offset N` is still reported | First |
| `full` | Everything | For an access of a buffer out of its bounds or at a null address |

The shader validation of macOS 27 has four bugs that make correct tests
fail or stall. That is why the recorded run leaves it off:

- FB25444916: a pipeline with `supportIndirectCommandBuffers`, which
  Mullion sets on its Direct3D 12 pipelines, reads 0 from the constant
  arrays of its own shader. Each read is reported as an `Invalid load` at
  an address a little above `0x1000000000`.
- FB25444951: on Metal 4, the loads of a draw through
  `executeCommandsInBuffer:indirectBuffer:` read 0. The report is
  `Invalid Metal usage: (null)`, and MetalTools can end the process as it
  decodes it.
- Residency (FB26105637): a 2D array view of a texture placed on a heap is
  reported as `Texture is not resident`, and reads 0, when the residency
  set holds the heap and not the texture itself.
- Released heap (FB26105636): shader validation keeps an unretained
  pointer to each resident heap in the `MTL4CommandBuffer`, also after the
  buffer is begun again, and a later commit uses a heap that was released
  since. The log has this line:
  `-[MTLGPUDebugHeap enumerateBufferIndices:]: message sent to deallocated instance`.
  Mullion reuses its command buffers on Metal 4: 25 keys of `native` meet
  the bug there and end as a `crash`. `d3d12_adapters` meets it in both
  families, as its DXGI step draws through zink on KosmicKrisp, which
  reuses its command buffers too. It ends as a `stall` in `opengl32.dll`.

| Bug | `full` | `no-global-memory` |
|-----|--------|--------------------|
| FB25444916 | yes | no |
| FB25444951 | yes | yes |
| Residency (FB26105637) | yes | yes |
| Released heap (FB26105636) | yes | not tested |

The list is not complete. Of 137 compared keys, all of which fail under
`full`, 126 pass under API validation alone and 51 under
`no-global-memory`, so neither value can record the suite. Three more
effects come only with shader validation:

- 64-bit texture atomics are reported as `Texture offset out of range`,
  and the texel keeps its old value (mach9 #426).
- A pixel shader that runs per sample reads its position and inputs at the
  pixel's center, without a report, in Direct3D 10, 11 and 12
  (FB26105634, mach9 #396).
- `INF or NAN detected in interpolant` fails five test families whose own
  checks all pass, such as `d3d12_raster`.

`record` refuses the option, and `--validation` cannot be combined with
it. A `run` compares with the baseline, so a test that one of these breaks
counts as a regression there; the report in its log says which it is. An
invocation with the option never continues the resume state of one without
it, or with the other value.

#### deqp-vk suite

The same crate runs cases of Khronos' Vulkan CTS on KosmicKrisp with
`deqp-vk`, natively and without Wine, so a change to our Mesa shows what
it changes in the CTS groups it touches. Which cases run is the groups of
[`deqp-vk.toml`](../conformance/deqp-vk.toml), patterns over the
vk-default mustpass; a group is added when an issue needs it, and the full
mustpass is not a goal.

```bash
bin/build-vk-gl-cts.sh                                     # build deqp-vk once
cargo run -p conformance -- deqp-vk run                    # compare with the expected results
cargo run -p conformance -- deqp-vk run --group draw       # one group
cargo run -p conformance -- deqp-vk record --group draw    # write its expected results again
```

- [`build-vk-gl-cts.sh`](../bin/build-vk-gl-cts.sh) builds `deqp-vk` from
  the VK-GL-CTS release [`redist.env`](../pins/redist.env) pins and stages
  it in `build/vk-gl-cts/dist`; its header says what it stages. It is not
  part of `build-wine.sh`, and the bundle does not carry it.
- `--vulkan` names the Vulkan stack: a full bundle, by default
  `dist/wine`, or a `MESA_DIST` of `build-mesa.sh`, which compares two
  Mesa builds without a bundle step. `deqp-vk` loads that stack's loader
  (`--deqp-vk-library-path`) with `VK_DRIVER_FILES` naming its manifest
  directory and every layer disabled (`deqp_env` in
  [`environment.rs`](../conformance/src/environment.rs)).
- Before any case counts, a probe runs `dEQP-VK.info.device_properties`
  and `dEQP-VK.info.device_memory_properties` with the loader's driver
  messages on; its test log, `probe.qpa`, keeps the memory heaps and types
  the device reported. Both cases must pass, the loader must have found
  its manifests in that directory alone and set up every device with the
  driver of that stack, and the runner prints the device, the driver
  library and its `driverVersion`
  ([`probe.rs`](../conformance/src/deqp/probe.rs)).
- A group's `kk_debug` sets `MESA_KK_DEBUG` for its `deqp-vk` processes,
  and its `driconf` sets each driconf option it names as a variable of the
  option's name, which Mesa takes over the option's default and its drirc
  entries. Both run the group's cases on a KosmicKrisp path the cases do
  not reach otherwise, such as the DEVICE_LOCAL-only memory type of the
  `memory-device-local-only` group, which 00-kk-defaults.conf gives only
  the idTech engine. Every other variable of Mesa stays removed, the
  caller's driconf options among them (`SCRUBBED` in
  [`environment.rs`](../conformance/src/environment.rs)). The groups of
  each setting, `kk_debug` and `driconf` together, run after those without
  one, in processes of their own, with a probe of their own whose line
  names the variables, and their logs in a directory of the run's
  directory named for the setting:
  `kk_debug-<names>`, `<option>=<value>` for each option, joined by `+`
  (`Setting::dir_name` in
  [`groups.rs`](../conformance/src/deqp/groups.rs)). A case of two groups
  with different settings runs once for each. A KosmicKrisp that does not
  know a debug name or an option ignores it.
- The cases run in batches, one `deqp-vk` process each, several at a time
  (`--jobs`, `--batch`). A process that dies or stalls in a case gives
  that case `crash` or `stall` and the batch goes on in a new process.
  `deqp-vk run --help` lists the options.
- A process that dies by a signal or stalls after the result of a case,
  before the next one starts or after its last case, gives the case it
  finished last `crash` or `stall` in place of its printed result, and
  the output names that case. deqp prints a case's result after the
  case's cleanup, so this is the start of the next case or the teardown
  of the process and the device its cases share; no output names the case
  that caused it. The case then runs alone as any crashed case does: a
  crash or stall alone too counts, and one that does not come back alone
  is unstable, since the alone run cannot tell which of the batch's other
  cases it needed. An exit code is no crash: `deqp-vk` exits with 1 once
  a case failed.
- A case that loses the device on KosmicKrisp can make the cases other
  processes run at the same time fail or lose their device too. So the
  cases the expected results give `crash` or `stall` run after the
  others, one process at a time, and so does every other case that
  crashed or stalled among the others. When one did, the cases that
  failed among the others run again without it. After each lost device
  in a process of its own, `dEQP-VK.api.smoke.triangle` has to pass
  before the next case runs (`run_cases` and `recover` in
  [`run.rs`](../conformance/src/deqp/run.rs)).
- When a case that crashed or stalled among the others does so alone
  too, it took the others with it, and the results alone and run again
  count. When none does, nothing explains the first crash: each such case,
  and each case whose result changed when it ran again, is unstable.
  `run` then ends with the unstable result, and `record` writes the worse
  of its two results and counts it as unstable.
- `record` writes `conformance/baselines/deqp-vk/<group>.txt`, which
  nobody edits by hand: every case of the group that does not pass, with
  its status (one `<node>.*` line where all cases of the group under a
  node share one), and a header with the commits of Mesa, the loader and
  VK-GL-CTS, which a run reports without failing, and the number of cases,
  which a run of the whole group that selects another number reports as
  stale. The format and what counts as worse or better are in
  [`expected.rs`](../conformance/src/deqp/expected.rs).
- People keep [`triage.txt`](../conformance/baselines/deqp-vk/triage.txt)
  in the same directory: per case pattern an issue and whether it is
  flaky. A flaky case fails a run only on a new crash or stall, and
  `record` runs it three more times alone and writes its worst result,
  so a case that loses the device in some runs is expected to crash.
  Mark a case flaky only with two runs of one build that differ.
- `--cases <pattern>`, which may be given several times, runs and
  compares only the cases of the groups a pattern matches, to rerun a
  regression alone.
- The results and exit codes are those of the table above. `run` runs
  each case whose change fails the run a second time, and `record` each
  case whose result differs from the old file.
- The state directory, `build/deqp-vk` by default, serves one invocation
  at a time. `runs/<run id>/` holds the probe's output and test log and
  each batch's output (`first/batch-<n>.log`, `second/` for the cases run
  again, `first-again/` and `second-again/` for the failed cases run
  again without one that lost the device, `first-alone/` and
  `second-alone/` for those run alone, and `record`'s `flaky-<n>/`).
- deqp's test log, with the messages that say how a case failed, is
  `batch-<n>.<attempt>.qpa` beside the batch's output, one per process of
  the batch (a batch starts a new process after a crash or stall). The
  runner keeps it for a process of any pass but `first`, whose cases all
  run again or alone, and for a process of `first` that ended a case
  other than pass or not supported, or other than the case's groups
  expect; it deletes the others once the process ends. A run in which
  every case ends as its groups expect keeps only the logs of the
  batches with a case expected to fail, warn, crash or stall, or with a
  case whose groups expect different results. A process that an
  interrupt ends, or whose output stops the run as an error, keeps its
  partial log, at most one per job. The canary's test log after a lost
  device, `batch-<n>.<attempt>.canary.<round>.qpa`, stays only when the
  canary did not pass. Find a case's logs, those of a setting's directory
  included, with
  `grep -rlxF --include='*.qpa' '#beginTestCaseResult <case>' runs/<run id>`.
- Interrupts:
  - Ctrl-C, `SIGTERM` or `SIGHUP` ends the `deqp-vk` processes and exits
    with 130; an interrupted invocation keeps no results, and the next
    one starts over.
  - A second signal ends the runner at once and can leave `deqp-vk`
    processes running without a watchdog. The runner refuses to start
    while a process of the dist's `deqp-vk` runs, and names it: it cannot
    tell its own from one started by hand, so it ends none, as the Wine
    suites refuse to start while a wineserver of the bundle runs.
- Like the Wine suites, it needs a Mac with a Metal 4 GPU and runs
  locally only. It opens no windows: the window-system cases the groups
  match end NotSupported.

#### Validation layers

`run --validation` and `deqp-vk run --validation` run the test processes
under Khronos' validation layers, the ones the bundle step's checks use
([what the bundle step checks](#what-the-bundle-step-checks)), and fail on
a message of the layers that no list of known messages names.

```bash
bin/build-vulkan-validation-layers.sh                              # once per pin
cargo run -p conformance -- run vulkan-1 d3d12 opengl32 --validation
cargo run -p conformance -- deqp-vk run --group occlusion --validation
```

- The layers are those `build-vulkan-validation-layers.sh` staged, by
  default in `build/vulkan-validation-layers/dist`
  (`--validation-layers`). The runner refuses them unless their `COMMIT`
  is the pin in [`redist.env`](../pins/redist.env).
- Each test process gets `VK_LAYER_PATH`, `VK_INSTANCE_LAYERS`,
  `VK_LOADER_LAYERS_ALLOW`, a `VK_LAYER_SETTINGS_PATH` file that turns
  off the layer's limit on the reports of one message ID, and
  `VK_LOADER_DEBUG=layer`
  ([`validation.rs`](../conformance/src/validation.rs)); the processes of
  the Wine session do not. The loader then puts the layer into every
  instance and logs each instance with the layers it inserted. Without
  `VK_LOADER_LAYERS_ALLOW`, deqp-vk's `VK_LOADER_LAYERS_DISABLE=~all~`
  would keep the layer out although `VK_INSTANCE_LAYERS` names it.
- A process with an instance the layer is not in stops the run as an
  error. So does a leg of a suite in which no test process created an
  instance, and a deqp-vk process that ran a case without logging one:
  nothing would show that the layer ran. The suites that reach Vulkan are
  `vulkan-1`, those on vkd3d-proton (`d3d12`, the `d3d12:` keys of
  `dxgi`), and those on Zink (`opengl32`, and `ddraw` through wined3d's
  OpenGL).
- The layers print each message on the standard output, so it is in the
  test's raw log. A Wine test's messages are its key's; a deqp-vk message
  belongs to the case that started last before it, or to `startup` before
  the first case.
- A Wine test prints a line in several writes, and the layer prints a
  whole message at once, often from another thread, so a message can
  split a test's output line. The runner finds the message inside the
  line, but the check line it split no longer parses whole: a result
  change seen only under `--validation` is checked with a plain run.
- Errors and warnings count alike. People keep the known ones in
  `validation.txt` beside each triage file
  ([Wine suites](../conformance/baselines/validation.txt),
  [deqp-vk](../conformance/baselines/deqp-vk/validation.txt)): a pattern
  over test names, one over message IDs, and the issue. A line whose tests
  ran without its message is listed as not seen.
- The output names each message ID with its tests and the log of the
  first; `validation-messages.txt` in the run's log directory lists every
  test with each of its message IDs.
- A run under the layers compares the results with the baselines as
  always, and continues only a run under the layers. `record` refuses
  `--validation`: the layers slow the tests down, and a baseline is the
  result without them.
- `run --validation --dxgi dxmt-mullion` checks its suites as a run does,
  then runs nothing and exits with 0: DXMT and Mullion
  draw D3D10, D3D11 and D3D12 through Metal, so no test process creates a
  Vulkan instance (`reaches_vulkan` in
  [`validation.rs`](../conformance/src/validation.rs)). `dxmt` reaches
  Vulkan through vkd3d-proton, `wined3d` through Zink or its Vulkan
  renderer.
- The routine set under the layers is `d3d12`, `dxgi`, `vulkan-1`,
  `opengl32` and the deqp-vk groups; `ddraw`, the largest suite, is run
  under them only now and then. In coarse wall-clock times of runs beside
  other builds, not timing-class measurements, the layers added nothing
  measurable to `d3d12`, `opengl32` and the `draw` group and about a third
  to `synchronization2`; the factor of the other sets was not measured.

## Measurements on Windows

Where the text of the Direct3D specification or Wine's own tests allow two
readings, a small program measures what Windows does. The programs are
[`windows/`](../windows), and
[`windows.yml`](../.github/workflows/windows.yml) runs them on a GitHub
runner, Direct3D 11 and 12 on WARP, Microsoft's software renderer.

- WARP is one implementation, not the specification. A value from it is
  evidence for a reading of the text, not proof of what every GPU does.
- The workflow runs on a push to any branch that changes `windows/` or the
  workflow, and by hand (`gh workflow run windows.yml --ref <branch>`). It
  gates nothing, has no secrets and starts no Build.
- It compiles with the llvm-mingw of a CI build and downloads nothing else.
- Each output starts with `#` lines that name the Windows build, the
  adapter and its features, and the builds of the DLLs that gave the
  values. A program that asked for WARP and got another adapter stops.
- Each program first checks cases without doubt, its controls. It exits
  with 1 when one fails and with 2 when it could not measure; its values
  then prove nothing, and the workflow fails. A case that the device
  cannot run prints `not run:` and no value.
- The runner is `windows-2025`, x86_64. `threadpool.cpp` also runs on
  `windows-11-arm`, arm64 and a client Windows, into the artifact
  `measured-aarch64`. The Direct3D programs do not: that runner would add
  WARP's ARM64 code generator, for a question that depends on it.

| Program | What it measures |
|---|---|
| [`centroid.cpp`](../windows/centroid.cpp) | Where an input or `SV_Position` at the centroid is taken, by sample count, sample mask, forced sample count (also without a target), conservative rasterization and shading rate, and which place `SV_Position`'s z and w belong to, also in a shader that runs per sample |
| [`interrupts32.cpp`](../windows/interrupts32.cpp) | What each `INT n` of a 32-bit program does: the exception with its parameters, or the registers that come back. `build.sh` compiles programs whose name ends in 32 for i686 |
| [`lod.cpp`](../windows/lod.cpp) | What a sampler's bias and clamps do to each kind of read, and `CalculateLevelOfDetail` without a texture |
| [`lodclamp.cpp`](../windows/lodclamp.cpp) | What a sample reads with a LOD clamp above the sampler's `MaxLOD` or after the view's last mip: the clamp that the shader passes, and that of `SetResourceMinLOD` |
| [`minlod.cpp`](../windows/minlod.cpp) | What `SetResourceMinLOD` does to each kind of read, on a texture with and without `D3D11_RESOURCE_MISC_RESOURCE_CLAMP` |
| [`resolve.cpp`](../windows/resolve.cpp) | How `ResolveSubresource` averages when it names another format, UNORM or UNORM_SRGB, than the render target view |
| [`sockets.cpp`](../windows/sockets.cpp) | TCP sockets after a refused connect, before any connect, during one and after a retry, two listeners on one address, and boolean options |
| [`threadpool.cpp`](../windows/threadpool.cpp) | Thread pool I/O operations that outlast their object, their cleanup group or their pool, or fail to start: which callbacks run, where and in which order, and what waits. Work, simple callbacks, timers and waits on a closed pool. Which objects get the group's cancel callback. Callbacks that one thread cancels while another one waits for them. When the callback library is unloaded, and what the holder of the loader lock can do while a callback with a library is due |
| [`urgent.cpp`](../windows/urgent.cpp) | Urgent data on a TCP connection: `select()`, `WSAPoll()`, `WSAEventSelect()` and overlapped receives, before and after the byte is read, and `connect()` with `AF_UNSPEC` on UDP and ICMP sockets |

A new question is a case in one of them or one more `.cpp` file;
`build.sh` and the workflow take every file there is.

The results that a test relies on are kept in
[`windows/results/`](../windows/results), one file per program, with the
`#` lines of the run they come from. The workflow warns when a run
differs from them, which an update of Windows can cause. To record a run:

```bash
rm windows/results/*.txt    # gh does not overwrite a file
gh run download <run> -n measured -D windows/results
```

To compare the bundle, run the same programs on it, without `warp`, and
diff the results:

```bash
windows/build.sh /tmp/measure
cp <Microsoft's d3dcompiler_47.dll> /tmp/measure/
WINEPREFIX=/tmp/measure-prefix WINEDLLOVERRIDES=d3dcompiler_47=n \
    dist/wine/bin/wine /tmp/measure/lod.exe > /tmp/measure/lod.txt
diff -I '^#' windows/results/lod.txt /tmp/measure/lod.txt
```

The Direct3D programs need Microsoft's x64 `d3dcompiler_47.dll` beside
them, from a Windows SDK: Wine's does not compile the pull-model and LOD
methods of shader model 5.

## Engine comparison

[`bench/engine.sh`](../bench/engine.sh) runs the same workloads on the last
release's engine and on a new bundle and fails when one of them got slower
than its limit. It is a step of [cutting a
release](maintenance.md#cutting-a-release).

```bash
bench/engine.sh                                       # the last release against dist/wine
bench/engine.sh --only loader --only threads          # some of the workloads
bench/engine.sh --base <dir> --bundle <dir>           # any two full bundles
```

- The script downloads the full bundle of the latest release once, builds
  the programs, and runs the `perf` command of the `conformance` crate
  ([`perf.rs`](../conformance/src/perf.rs)).
- The workloads are in [`bench/engine.c`](../bench/engine.c), whose header
  describes each. They need no game and open no window, time themselves,
  and end after a few rounds or seconds.
- Both engines are up at once, each with a fresh prefix of its own. Every
  workload runs on both in each of five rounds, and which engine goes first
  alternates.
- The table compares the fastest time of each engine. A workload over its
  limit is measured again before it counts as slower.
- The exit status is 1 when a workload is slower than its limit and 2 when
  one fails or hangs, on either engine.
- Nothing else should run meanwhile, and no other process of either bundle
  may: the comparison refuses to start beside its wineserver.

The limits are in `WORKLOADS` of `perf.rs`. They come from the ratios of an
engine against a copy of itself:

- The noise of a workload is the widest difference of these ratios from 1, in
  either direction, since it is chance which of the two copies is slower.
- The limit is 1.05 plus twice the noise, rounded up to the next 0.05. Six
  comparisons on an idle Mac do not show how much more the ratios vary at
  other times, and a limit that fails without a cause is of no use.
- `loader` and `coldstart` count more noise than the six comparisons show, 1.08
  and 1.07, from single rounds beside other work. The 1.08 comes from two
  different engines. The six comparisons alone give 1.10 for both.
- The other limits hold for an idle Mac only.
- A slowdown within the limit passes. The table still shows its ratio.

To measure the ratios again, after a change to a workload or on another Mac:

```bash
rm -rf ../build/perf/copy
cp -cR ../dist/wine ../build/perf/copy
bench/engine.sh --base ../build/perf/copy --repeat 6
```

The `loader` workload covers how long FEX takes to compile code that a
program wrote itself. It decodes long functions through the writable view of
a section, unmaps that view, closes the section and runs the code from
another view, as the packed loader of a protected game does. Two changes can
make that slow:

- FEX checks each instruction of a view that another mapping can still
  write. Wine has to tell it when none can any more.
- The compile time of a checked function has to grow with its length, not
  with its square. `compile_cost` of [`smoke/fex.c`](../smoke/fex.c) checks
  that for a view that stays writable, which `loader` does not run.

## DXMT

DXMT is [athei/dxmt](https://github.com/athei/dxmt) at the ref in
[`dxmt-src.ref`](../pins/dxmt-src.ref): upstream DXMT plus our commits,
among them the `dxgi.dll` support for vkd3d-proton's swapchains. How it is
built (ARM64X and i386 DLLs, `winemetal.so` from the same meson tree, the
LLVM its shader converter links) is the header of
[`build-dxmt.sh`](../bin/build-dxmt.sh).

The DLLs and `winemetal.so` share a private call interface, so they come
from one checkout; the bundle step checks the recorded commit, version and
Wine commit (`check_dxmt_build`).

The 64-bit dxmt tree also has DXMT's `nvngx.dll` (DLSS on MetalFX's
temporal upscaler, D3D11 only) and `nvapi64.dll` (NVAPI). They do nothing
until a rule sets `nvext`, which sets `DXMT_ENABLE_NVEXT` for the process
([`Rule::nvext`](https://mach9.app/compatdb_core/struct.Rule.html#method.nvext)):

- Without it, both DLLs fail to load (`ERROR_DLL_INIT_FAILED`), as on
  Windows without NVIDIA's driver. DXMT's `dxgi.dll` reports Apple's vendor
  ID and leaves the NVIDIA registry values as they are, so a launcher or
  overlay process does not take them from a game that runs next to it.
- With it, `dxgi.dll` reports NVIDIA's vendor ID for every caller and
  writes the registry values the DLSS SDK reads to find `nvngx.dll`. They
  stay in the prefix after that game exits; a program without `nvext` that
  follows them finds a `nvngx.dll` that fails to load.
- With it, `dxgi.dll` also writes NVIDIA's `DriverVersion` and
  `ProviderName` into the display adapters' class keys, and win32u writes
  them again on each rebuild of the display devices in a process whose rule
  sets `nvext` ([DLSS and NVAPI](compatdb.md#dlss-and-nvapi)).
- DLSS is D3D11 only: D3D12 games run on vkd3d-proton, and `nvngx.dll` has
  no D3D12 entry points. Under `dxgi=dxmt-mullion` the two DLLs are
  [Mullion's](#mullion), which has D3D12 DLSS.
- There is no 32-bit build: DXMT's 32-bit `dxgi.dll` ignores the variable.
- `check_nvext_runs` checks both cases for x86_64 and aarch64.

The DLSS SDK loads `nvngx.dll` from `C:\windows\system32` and checks its
Authenticode signature with `WinVerifyTrust` first. The file there is the
placeholder wineboot copies from the default dir's marker, appended data
included:

- Step 4e signs that marker and the tree's `nvngx.dll` with
  [`sign-pe.pl`](../bin/sign-pe.pl), after the stripping. Its RSA key is
  made for the run and deleted before the script exits; only the
  self-signed certificate ships, in `share/wine/certs`.
- Our Wine's crypt32 imports the certificates in `share/wine/certs` into a
  prefix's trusted roots the way it imports the host's
  (`sync_data_dir_certs` in `rootstore.c`), on the first use of the Root
  store in each process. A prefix that runs a newer bundle drops the
  previous build's certificate, so they do not accumulate.
- Trust does not depend on `nvext`: the certificate is a trusted root in
  every prefix and process, and vouches only for files signed by that
  build.
- `check_nvext_runs` checks that `WinVerifyTrust` accepts the placeholder,
  which needs its signer to chain to a trusted root, and rejects a copy
  without the signature or with a changed byte, and a copy that a second
  throwaway key signed (`CERT_E_UNTRUSTEDROOT`).
- The certificate's validity starts a little before the bundle build, so a
  Mac whose clock is behind the build host's accepts it, and lasts as long
  as `sign-pe.pl` makes it. The signature has no timestamp, so after that
  `WinVerifyTrust` rejects the placeholder with `CERT_E_EXPIRED`.

## Trusted roots

Windows trusts the roots of Microsoft's Trusted Root Program, each only for
the usages Microsoft's root list (`authroot.stl`) gives it, and distrusts
the certificates on Microsoft's disallowed list (`disallowedcert.stl`).
macOS trusts a different set of roots, so without these a signature that
Windows accepts can fail in Wine with `CERT_E_UNTRUSTEDROOT`.

- Step 4d of `bundle-wine.sh` runs
  [`fetch-trust-lists.pl`](../bin/fetch-trust-lists.pl) on every bundle. It
  downloads both lists as they are now from Windows Update's
  `ctldl.windowsupdate.com`, and the certificate of every root on the root
  list. There is no pinned snapshot: the lists change often.
- The script checks that each list is signed by a certificate for root
  list signing that chains to a Microsoft root whose hash it pins, at the
  time the list took effect, and that each root's SHA-1 is the one its
  entry names. `openssl verify` trusts those roots alone: the default
  certificate directory and store and `SSL_CERT_FILE` and `SSL_CERT_DIR`
  are kept out. The host has no TLS certificate for its name, so the
  downloads are plain HTTP and these checks are what makes them safe.
- A list whose sequence number is lower than that of the list the cache
  took before is a rollback and is refused.
- A list or root that cannot be downloaded or fails a check stops the
  bundle. Nothing falls back to an older copy.
- The cache (`$CACHE_DIR/trust-lists`) keeps the roots by SHA-1, the lists
  with the time the server last changed them, and their sequence numbers,
  so a later bundle downloads only what changed. The lists are current with
  any cache, as the server is asked each time; CI keeps the cache in an
  entry of its own per version of the lists. The script's self-test, which
  the step runs too, checks that a second fetch downloads nothing and that
  each check rejects what it should.
- The smoke test checks that Wine takes the shipped lists: the Disallowed
  store holds the disallowed list, and a chain adds a root of the root
  list. Wine ignores a list it cannot verify, so this stops a bundle whose
  lists would not work.
- `share/wine/certs` gets both lists and `authroot.p7c`, the roots as one
  PKCS #7 bundle, without the Microsoft roots Wine's crypt32 adds itself.
  `share/wine/TRUST_LISTS` records the sequence number of each list and
  when it took effect.

Our Wine's crypt32 uses them as Windows does (`rootstore.c`):

- Roots are added on demand (`CRYPT_AddAuthRoot`). When a chain ends at a
  root that is not trusted, or at a certificate whose issuer is missing,
  crypt32 loads the root list once per process, checks its signature, and
  looks the root or the issuer up in it. A listed root goes to the local
  machine's AuthRoot store, which the Root store includes, and the chain is
  built again. Later processes find it there without reading the list.
- A chain that ends at a trusted root reads none of these files, and the
  Root store holds only the Mac's roots and Wine's own until a chain needs
  another.
- An added root gets the properties of its root list entry: its name, the
  usages it is trusted for, and when and for which usages it is disabled or
  stops trusting what it issues. A root the Mac also trusts gets them too,
  so the list decides its usages.
- Chains honour these properties (`chain.c`). `WinVerifyTrust` asks for a
  chain valid for code signing, so a root trusted only for TLS does not
  validate a code signature (`CERT_E_WRONG_USAGE`).
- The disable and NotBefore dates are compared with the chain's time, which
  `WinVerifyTrust` sets to the time of a signature's timestamp, so a
  signature timestamped before them still verifies, as Microsoft's
  definitions of the root program say. A signature without a timestamp is
  checked as of the current time, whatever its file's times.
- The disallowed list goes into the local machine's Disallowed store.
  `WinVerifyTrust` rejects a signer whose chain has a certificate on it.
- A prefix applies the properties and imports the disallowed list once,
  stamped with the folder's file names, sizes and times
  (`HKLM\Software\Wine\DataDirCertificates`, `sync_data_dir_certs`). The
  first Root store open after a bundle with other files applies them
  again. It takes out what the import before added that the new files
  lack, and the AuthRoot roots the new list drops or changes. A root that
  an installer, the user or the Mac added only loses the list's
  properties.
- crypt32 checks the lists' signers the same way, and keeps the highest
  sequence number of each list it applied. It refuses an older list and
  keeps what it took from the newer one: the AuthRoot roots and the
  properties of a root list, the entries of a disallowed list. While the
  older root list ships, chains add no roots on demand, and the roots
  already in AuthRoot stay trusted.
- Wine's tests in `crypt32` and `wintrust` cover each property and the
  Disallowed store. The dates follow Microsoft's definitions of the root
  program; they are not checked against Windows.

DXMT keeps the shader libraries airconv compiles in a cache per executable,
apart from those of other DXMT builds:

- The cache and Metal's own cache go into `app.mach9/dxmt/<executable>/`
  in the user's cache directory (`getconf DARWIN_USER_CACHE_DIR`), not into
  `dxmt/`, which every other DXMT opens. Caches there stay as they are.
- The table name carries a salt next to `AIRCONV_VERSION`: a hash of
  airconv's sources, the DXBC parser, DXMT's include directories and
  LLVM's version and commit, which the build computes
  (`src/airconv/airconv_salt.py`). A change to airconv needs no version
  bump to keep the cached libraries of the build before it out.

## vkd3d-proton

Direct3D 12 is [athei/vkd3d-proton](https://github.com/athei/vkd3d-proton)
at the ref in [`vkd3d-proton-src.ref`](../pins/vkd3d-proton-src.ref):
upstream vkd3d-proton plus our commits. How it is built is the header of
[`build-vkd3d-proton.sh`](../bin/build-vkd3d-proton.sh).

- Its shader translators, dxil-spirv and dxbc-spirv, are submodules at
  upstream's commits. The build applies the patches in
  [`pins/vkd3d-proton-patches`](../pins/vkd3d-proton-patches) to them:

  | Patch | Fault it fixes | Check in `smoke/d3d12.c` |
  |-------|----------------|--------------------------|
  | `dxbc-spirv/0001-ir-Only-merge-added-selects-when-both-false-operands.patch` | `(c0 ? a : 0) + (c1 ? b : c)` in DXBC gave `a` instead of `a + c` when `c0` is true and `c0` and `c1` are never true together | `selected_sums` |
  | `dxil-spirv/0001-dxbc-Keep-centroid-and-sample-together-with-noperspe.patch` | `centroid` and `sample` were dropped from a `noperspective` input in DXBC, which includes every `SV_Position`. | `centroids` |

  They are committed in the build's own clone, with a fixed author and
  time, so the same patches give the same commit. No repository has it.
  The version in vkd3d-proton's log and the `vkd3d-proton` line of
  `lib/wine/tests/COMPONENTS` name it; the source notice names the fork's
  commit and the patches.
- It translates D3D12 to Vulkan on KosmicKrisp, whose features it needs
  are always on in our Mesa ([Vulkan](#vulkan)).
- Our commits release a swapchain's frame latency handle once the GPU has
  finished a present, not once the present is on screen, which on
  KosmicKrisp is one or more refresh cycles later. Otherwise a game that
  waits on the handle at the default latency of 1 starts a frame only every
  few refresh cycles, with the GPU idle and at a low clock in between.
  vkd3d-proton's own frame latency limit still waits for the display.
  `smoke/d3d12.c` runs a waitable swapchain, and `check_d3d12_runs` checks
  that vkd3d-proton reports this for it.
- A reserved texture of a format without sparse images in the Vulkan
  driver gets full memory at creation, and `UpdateTileMappings` does
  nothing for it. vkd3d-proton then logs `Sparse is not supported for
  vk_format`. `smoke/d3d12.c` maps one tile of a reserved BC7 texture, and
  `check_d3d12_runs` wants no such line in the log.
- KosmicKrisp has sparse images of BC formats, but none with uncompressed
  views: such a view would be a second sparse Metal texture on the same
  pages, whose mip tail starts at another level and which, for blocks of 8
  bytes, orders the blocks in a tile differently. Our commit keeps full
  memory for reserved BC textures with an uncompressed castable format
  (`CreateReservedResource2`), and for arrays with a mip tail, which
  vkd3d-proton refuses below tiled resources tier 4. Both log `No sparse
  image of vk_format`; `smoke/d3d12.c` creates one of each.
- Metal loses mips of sparse BC textures of some sizes: a copy writes the
  mip where the mip's own sides, in blocks and rounded up to a power of
  two, put it, and a shader reads it where the rounded sides of level 0 do.
  A texture of one block, 4x4, with more than one mip loses all of them.
  Our commit keeps full memory for reserved BC textures of these sizes on
  KosmicKrisp, with the same log line. 1920x1080 and 3840x2160 are among
  them, 1280x720, 2560x1440 and larger powers of two are not. With all
  mips a BC7 texture of 1920x1080 then takes 2.6 MiB and one of 3840x2160
  10.6 MiB, however few of its tiles the game maps, on top of the game's
  own heap.
  Such a texture has no tile mappings: a tile without memory reads what was
  written to it instead of 0, and undefined data before a first write, a
  shader's residency check passes everywhere, and `CopyTileMappings` from
  or to it does nothing, so it does not share tiles with another texture.
  `GetResourceTiling` gives the standard tile shape and reports no packed
  mips. `smoke/d3d12.c` writes and reads every mip of three such sizes and
  of a sparse 1024x1024.
- `d3d12.dll` and `d3d12core.dll` go into the `dxmt` tree. vkd3d-proton
  has no DXGI of its own: DXMT's `dxgi.dll` presents its Vulkan swapchain
  into the window, so the two are always loaded together.
- D3D12 is 64-bit only: no tree has an i386 `d3d12.dll`, and a 32-bit
  process gets error 126 loading it (`check_d3d12_absent`).
- Wine's own D3D12 is removed (Step 3b of
  [`bundle-wine.sh`](../bin/bundle-wine.sh)): under `dxgi=wined3d`,
  `d3d12.dll` does not load (error 126). Under `dxgi=dxmt-mullion` it is
  [Mullion's](#mullion).

## Mullion

Mullion is [athei/mullion](https://github.com/athei/mullion) at the ref in
[`mullion-src.ref`](../pins/mullion-src.ref): an upstream Mullion commit
plus our commits. Mullion is a fork of DXMT that also translates D3D12 to
Metal. The bundle has only its D3D12, which a rule selects with
`dxgi=dxmt-mullion` ([Direct3D backends](compatdb.md#direct3d-backends));
D3D10 and D3D11 stay on [DXMT](#dxmt). How it is built is the header of
[`build-mullion.sh`](../bin/build-mullion.sh).

- The tree `lib/wine/d3d12/mullion` has `d3d12.dll`, `d3d12core.dll`,
  `nvngx.dll`, `nvapi64.dll` and the bridge `mullionmetal.dll`, 64-bit only,
  and `mullionmetal.so` in its own unix directory. A process searches it
  before DXMT's tree, whose `dxgi.dll`, `d3d11.dll` and `d3d10core.dll` it
  gets. A 32-bit process gets no D3D12 under `dxgi=dxmt-mullion`.
- Mullion's bridge does not have DXMT's name, `winemetal.dll`: a process
  that uses D3D11 and D3D12 loads both, and has one module of a name.
- DXMT's factory lets Mullion make the swapchains of its command queues.
  What the two ask of each other, also for NGX and NVAPI, is in
  `src/dxgi/d3d12_contract.hpp`, the same file in both forks. The bundle step
  fails when the two builds had different ones. An interface that changes
  gets a new ID in both forks.
- Neither fork uses the other's private interfaces, of which many still have
  the same names and IDs in both. DXMT's factory asks a queue for the
  contract first, and `IMTLSwapChainFactory`, the interface Mullion's own
  factory makes swapchains with, does not have the ID of DXMT's.
- Not supported between DXMT's D3D11 and Mullion's D3D12: sharing textures and
  fences, and D3D11On12. DXMT cannot open a shared fence of its own either
  ([#274](https://github.com/athei/mach9/issues/274)).
- `QueryVideoMemoryInfo` counts the memory of released textures that Mullion
  keeps for reuse, and a gamma ramp set on an output does not reach a D3D12
  swapchain.
- With `nvext`, `nvngx.dll` and `nvapi64.dll` are Mullion's, for D3D11 on
  DXMT too. They ask DXMT's `dxgi.dll` whether the extension is on, so
  `DXMT_ENABLE_NVEXT` is the only variable. Step 4e signs this `nvngx.dll`
  with the same build key.
- Mullion reads most of its variables with `getEnvVar`
  (`src/util/util_env.cpp`): a `MULLION_` variable that is unset or empty
  takes the value of the `DXMT_` one of the same name. So `DXMT_CONFIG` or
  `DXMT_SHADER_CACHE_PATH`, set for D3D11, also applies to D3D12 on Mullion,
  unless its `MULLION_` variable is set. These have no such fallback or only
  a partial one: `MULLION_METAL_CACHE_LIMIT`,
  `MULLION_SHADER_LOG`, `MULLION_FLIGHT`, `MULLION_AIRCONV_SKIP`, and
  `MULLION_DIAG_PATH` for the flight record.
- Its mullionmetal.so links the LLVM 23 libraries in `MULLION_LLVM`,
  DXMT's winemetal.so the LLVM 15 ones in `DXMT_LLVM`. Each build script
  builds its own from the tag in [`redist.env`](../pins/redist.env) when
  they are missing and its dist is not current (`ensure_llvm23` and
  `ensure_llvm15` in [`llvm.sh`](../bin/lib/llvm.sh)).
- Mullion builds only with Clang 23, its macOS code included. Xcode's Clang
  is older, so llvm-mingw's compiles that too, with Xcode's SDK and
  compiler runtime (`native_clang23` in `llvm.sh`). No build needs
  Homebrew's LLVM.
- LLVM 23 is built without assertions, LLVM 15 with them. LLVM 23's reader
  asserts that an integer constant fits its type as a signed number.
  Mesa's compiler, whose DXIL Godot ships, writes an `i1` true as 1 where
  Microsoft's writes -1, so the assertion ended a program at its first
  shader with such a constant. Without it the reader keeps the low bits, as
  LLVM 15 does. To run Mullion's tests on an LLVM with assertions, build the
  bundle's Mullion on it: only the host tests use the LLVM of
  `build-mullion-tests.sh`.
- Shaders and pipelines are cached under `app.mach9/mullion/<exe>/` in
  Metal's cache directory, with a hash of the converter's sources in each
  file name, so two Mullion builds never read each other's entries.
- Metal's own cache is in the folder DXMT names, `app.mach9/dxmt/<exe>/`.
  When a program makes its first D3D12 device, Mullion removes what Metal
  left there for ended processes. At most once a day it empties the folders
  of the D3D12 programs started longest ago, until all are below
  `MULLION_METAL_CACHE_LIMIT` MB (8192).
- A program that runs D3D11 alone loads nothing of Mullion. DXMT therefore
  holds `dxmt.lock` in the folder of every running program, on the default
  tree too. Mullion empties a folder only under that lock, and leaves one
  without the file alone.
- `check_d3d12_runs`, `check_d3dboth_runs` and `check_nvext_runs` run under
  `dxmt-mullion` as well, with a `WINE_COMPATDB` rule for the program, and
  want the compatdb line that names that rule. The other D3D10 and D3D11
  checks run once: DXMT is the same under both values.
- `winemetal.so` links LLVM 15 and `mullionmetal.so` LLVM 23, and one process
  can have both. Each exports only the two tables Wine looks up: dyld gives
  every library the first definition of a weak symbol that any of them
  exports. `check_host_symbols` checks this for every host library, and
  `d3dboth.exe` compiles shaders with both in both orders.
- The x86_64 and aarch64 `d3d12.exe` runs under `dxmt-mullion` add
  `+loaddll` to `WINEDEBUG`; the i686 run, which `check_d3d12_absent`
  checks for error 126, does not. The x86_64 and aarch64 logs must have
  the compatdb line of the rule, the `+loaddll` lines of
  `d3d12.dll`, `d3d12core.dll` and `mullionmetal.dll`, and none of
  `winevulkan.dll`, `vulkan-1.dll` or vkd3d-proton
  (`mullion_d3d12_log_problems` in
  [`smoke-logs.sh`](../bin/lib/smoke-logs.sh), tested on sample logs by
  [`test-smoke-logs.sh`](../bin/ci/test-smoke-logs.sh) in `release.yml`).
  A `+loaddll` line names a builtin's placeholder in `system32`, never the
  tree it came from, so these lines are what tells Mullion's D3D12 from
  vkd3d-proton's.
- On a Mac without a Metal 4 GPU, Mullion's D3D12 may still find a device.
  `check_d3d12_mullion_no_metal4` makes the same log checks and then takes
  either a full run (status 0) or a first device that fails with its
  HRESULT (status 6), within 120 s, and prints which with the Mac's Metal
  devices.
- Mullion's own tests run on the bundle's tree as the conformance
  runner's [Mullion suite](#mullion-suite).

## mtld3d

mtld3d comes from the release tarball pinned in
[`redist.env`](../pins/redist.env), not built here. Step 4 of
[`bundle-wine.sh`](../bin/bundle-wine.sh) says what it takes from the
tarball. It refuses one whose 64-bit DLLs are not ARM64X, since
compatdb.so gives native ARM64 programs the mtld3d tree too
([native ARM64 programs](compatdb.md#native-arm64-programs)).

- The tarball's i386 `d3d8.dll`, mtld3d's D3D8 on its own `d3d9.dll`, goes
  into the `d3d8/mtld3d` tree, which a 32-bit process gets from the
  built-in rule
  [`builtin::d3d8_mtld3d`](https://mach9.app/compatdb_core/builtin/fn.d3d8_mtld3d.html)
  when its D3D9 is
  mtld3d's ([Direct3D backends](compatdb.md#direct3d-backends)).

## Vulkan

Wine's Vulkan (`vulkan-1.dll`, `winevulkan`) runs on KosmicKrisp, Mesa's
Vulkan driver on Metal, through the Khronos Vulkan loader. mtld3d and DXMT
go to Metal directly; D3D12 uses Vulkan through vkd3d-proton, and wined3d
can, per game.

- Mesa is [athei/mesa](https://github.com/athei/mesa) at the ref in
  [`mesa-src.ref`](../pins/mesa-src.ref): upstream Mesa plus our topic
  commits, originally from
  [Hadron's Mesa patches](https://github.com/Broyojo/hadron/tree/main/patches/mesa).
  Commits of upstream merge requests not merged yet are carried under
  their original authors and dropped once upstream has them
  ([rebasing](maintenance.md#mesa-and-the-vulkan-loader)).
- KosmicKrisp is built in two stages so the driver links system libraries
  only, and the loader is built from source for the floor; both are in the
  header of [`build-mesa.sh`](../bin/build-mesa.sh).
- `win32u.so` loads the loader the first time something in the process
  needs Vulkan. That includes the display device refresh `explorer.exe`
  runs when a session starts, which takes the GPU's name, memory size and
  UUID for the registry from KosmicKrisp.
- The loader finds the driver through the manifest in
  `share/vulkan/icd.d/`, whose `library_path` is relative, so the bundle
  stays relocatable. ntdll sets `VK_DRIVER_FILES` to that directory unless
  the caller set `VK_DRIVER_FILES`, `VK_ICD_FILENAMES` or
  `VK_ADD_DRIVER_FILES`. A caller that sets one chooses the drivers
  itself, and has to name the bundled one to use it. A portability driver
  loads through `VK_DRIVER_FILES` with its stock manifest.
- The features our commits add (device-generated commands, transform
  feedback, sparse resources), which D3D12 and Zink need, are always
  advertised. `MESA_KK_EXPERIMENTAL` keeps only Mesa's own experimental
  flags
  ([`kosmickrisp.rst`](https://gitlab.freedesktop.org/mesa/mesa/-/blob/main/docs/drivers/kosmickrisp.rst));
  the bundle sets none.
- KosmicKrisp reports one memory type, device local and host visible, as
  vkd3d-proton needs to see a UMA device. For the engine `idTech` our
  commit's driconf option `kk_expose_device_local_only_memory_type`
  adds a type that is device local alone before it, on the same memory,
  which DOOM Eternal expects.
- KosmicKrisp reports Apple's vendor ID, and Intel's to Wolfenstein:
  Youngblood, by a `force_vk_vendor` rule in its driconf defaults. The game
  takes host-visible memory in blocks of 32 MiB, or of 40 MiB on Intel, and
  one of its buffers is 36 MiB. A `force_vk_vendor` in the environment wins
  over the rule.
- wined3d (the `wined3d` trees and DirectDraw) keeps its OpenGL
  renderer, which reaches Direct3D 11 on Zink ([OpenGL](#opengl)) and a
  lower feature level on Apple's OpenGL. Its Vulkan renderer is not the
  default because it still crashes in many of Wine's conformance tests and
  does not fall back to OpenGL. A compatdb rule turns it on for one game
  ([`Rule::wined3d`](https://mach9.app/compatdb_core/struct.Rule.html#method.wined3d)).
- DXVK is not covered. A program that wants Vulkan itself gets it.
- KosmicKrisp keeps the MSL text it translates shaders to in Mesa's disk
  cache, so the next start of a game does not translate them again. Metal
  caches what it compiles from that text itself.
  - The cache is `mach9_shader_cache` in `$MESA_SHADER_CACHE_DIR`, else in
    `$XDG_CACHE_HOME`, else in `~/.cache`. It is one per user, for every
    prefix and process, and Zink's shaders are in it too. The name is ours:
    another Mesa of the user has `mesa_shader_cache`.
  - It holds at most 1 GB; past that, entries that were not read for long
    make room. That is approximate: macOS does not update a file's access
    time on every read. `MESA_SHADER_CACHE_MAX_SIZE` sets another limit, such
    as `512M` or `4G`, and `MESA_SHADER_CACHE_DISABLE=true` turns it off.
  - An entry is found only with the same driver build, macOS build, GPU
    family, driver and debug options and disabled workarounds. Entries of an
    earlier build, and damaged ones, stay until they are evicted. Deleting
    the directory while no game runs is safe.
  - Threads of the driver write the entries. `vkDestroyInstance` waits for
    them for at most 2 seconds and drops the rest. The data a program passes
    to `vkCreatePipelineCache` is not stored.
  - Pipeline state or a device feature that a change makes the compiler read
    needs an entry in the key, in `kk_hash_graphics_state` or
    `kk_make_feature_key` of Mesa's `kk_shader.c`. Without one, a game gets
    the shaders of another state.
- GPUs before Apple family 10 (M1 to M4) have no samplers with a min or max
  reduction. KosmicKrisp emulates them there, in every shader of a device
  with `samplerFilterMinmax`, since it learns of a sampler only later.
  `MESA_KK_DEBUG=emulate_minmax` does the same on every GPU, which
  `smoke/vkminmax.c` and deqp-vk's `sampler-minmax` group use.
- A command buffer that has not completed 10 s after it could start (its
  commit to Metal or the previous command buffer's completion, whichever
  is later) loses the device, with a `MESA:` error line that says so. A
  Metal 4 queue lets a compute dispatch that does not end run on with no
  error, and nothing after it signals, so without the limit every wait on
  it hangs. Metal cannot cancel the work: it runs until the process
  exits, and `vkDestroyDevice` waits for it. The time does not count
  while the Mac sleeps. A fragment shader that does not end fails within
  about 50 ms instead and restarts the GPU. The line also gives the age of
  the oldest command buffer, how many are outstanding, and what the queue
  waited for before it: each event with its waited and its signaled value,
  and a drawable. An event below its value holds the work back; with every
  value reached, the drawable or Metal does, or the work does not end. The
  command buffer KosmicKrisp commits for a sparse bind counts like the
  others, and the line says `sparse bind` for it.
- That line and the one of a `Command queue error` end with `last shaders
  with loops:` and up to 16 shaders of the command buffer, the one used last
  at the end. A shader without a loop always ends, so when the work does not
  end, one of these is the first to look at. The list does not say which one
  it is, and one used before the last 16 is missing. A name such as
  `CS 0123456789abcdef.dxil` has the hash that vkd3d-proton writes to its log
  and names the files of `VKD3D_SHADER_DUMP_PATH` with. It says `.dxil` also
  for a shader of model 5 or lower, whose dump ends in `.dxbc`. A name
  without an extension is the start of the file name that
  `MESA_SPIRV_DUMP_PATH` gives the SPIR-V, behind its `0x`. A name of zeros
  is a shader of KosmicKrisp. The kernels it has precompiled, such as those
  that unroll index buffers, are not listed, and neither are shaders whose
  only loops are those KosmicKrisp adds, for its lock for 64-bit atomics and
  for geometry shaders. Only the first loss of a device prints a line, and
  the lines about a query that did not become available and about the lock
  for 64-bit atomics name no shaders.
- A compute shader whose groups wait for each other at a queue in GPU memory,
  as in Unreal Engine 5's Nanite, starts in parts of at most 256 threads and
  32 KB of groupshared memory a GPU core, and of at least one group a core.
  With more groups at one time, those that wait can keep one that has work from
  running, and the dispatch never ends. Metal does not tell how many can run at
  one time, so the size has a margin for all shaders. It is measured on an
  M5 Max only. The first such shader of a process prints a `MESA:` warning with
  its name and the number of groups. `MESA_KK_DISABLE_WORKAROUNDS=28` turns
  this off.
  - A dispatch that is indirect or under a predicate has a fixed number of
    parts, enough for 4096 groups, since its size is known on the GPU only.
    With more groups the parts grow, and may hang again.
  - The dispatches of an `ExecuteIndirect` with root arguments still start
    whole, and so does a dispatch of more than 4096 parts.
  - A shader that reads the number of its group or how many there are is never
    split.
  - A queue that ends when a counter says that all of its groups are idle is
    split too, and then hangs with more groups than a part has. The driver
    cannot tell it from one that counts its work, and no game is known to have
    one.
  - The same holds for a queue in which a group waits for a place that a later
    group claims.
  - `smoke/vkcoherent.c` runs such a queue (`busy`) with a direct, an indirect
    and a predicated dispatch, one whose groups check their numbers
    (`numbers`), and a dispatch whose groups all wait for the last one
    (`meeting`), which must stay whole.
  - The D3D12 form is checked by hand: run Mullion's test program for
    persistent queues, from its own build, on the default D3D12 tree, with and
    without `MESA_KK_DISABLE_WORKAROUNDS=28`.
- A wait for a semaphore that has lasted 10 s prints one `MESA:` warning
  per device with the waited, signaled and pending values, the number of
  outstanding command buffers and what the queue waits for since the last
  commit, and goes on. A pending value at or above the waited one means
  that the signal was committed and the queue has not run it: an event
  listed below its value holds it back, and with no such event and no
  outstanding command buffer Metal does. A pending value below the waited
  one means that KosmicKrisp has not committed a signal for it. A submit
  held back for a value that nothing signaled yet warns the same way, once,
  as a wait "for a semaphore signal to be submitted". Waits for a fence and
  `vkQueueWaitIdle` print the same lines. A wait for any of several objects
  and repeated shorter waits do not warn: each of their waits on an object
  is short. An application may wait that long on purpose.

[`bench/kk.sh`](../bench/kk.sh) builds a native benchmark of KosmicKrisp's
GPU time and runs it on a full bundle or a `MESA_DIST`, so a Mesa change
gets a number before and after; the bundle step does not run it. The cases
and the output are in the header of [`bench/kk.c`](../bench/kk.c).

```bash
bench/kk.sh                                             # on dist/wine
bench/kk.sh ../build/mesa/dist --case dispatch-loads    # one case, on a Mesa build
```

Each timed run starts with a fixed load in the run's command buffer, before
the first timestamp, so the GPU is in its highest performance state whatever
ran before; without it a light arm slows the arms after it. Compare the
difference between the arms of one invocation, not absolute medians across
invocations: the absolute times of one build still move between invocations
while the differences stay put. For a before and after, alternate
invocations of the two stacks with the same `--case` selection.

### Vulkan capture

compatdb's [`vulkan_capture`](https://mach9.app/compatdb_core/struct.Rule.html#method.vulkan_capture)
records frames of a game's Vulkan calls with
[GFXReconstruct](https://github.com/LunarG/gfxreconstruct), so a driver
change gets a before and after on the game's own frames: the replay runs
them natively on KosmicKrisp, without the game, Wine or FEX. The rule's doc
is the spec of the trigger, the frames a capture holds and the file names.

- [`build-gfxreconstruct.sh`](../bin/build-gfxreconstruct.sh), which
  `build-wine.sh` runs, builds the capture layer and the tools from the pin
  in [`redist.env`](../pins/redist.env), with
  [`gfxreconstruct-macos-exports.patch`](../pins/gfxreconstruct-macos-exports.patch);
  its header says what it stages. Besides `gfxrecon-replay` and
  `gfxrecon-info`, it stages `gfxrecon-convert`, which prints the calls of
  a capture as text (JSON, or JSON Lines with `--format jsonl`, to a file
  or with `--output stdout` to standard output), and `gfxrecon-extract`,
  which writes the SPIR-V of each shader module of a capture into a file
  of its own, the form `gfxrecon-replay --replace-shaders` reads back. The
  tools stay out of the bundle.
- The bundle carries the layer in `lib/external`, its manifest in
  `share/vulkan/explicit_layer.d`, which the Vulkan loader does not search
  by itself, so the layer loads only into a process whose rule asks for it,
  and the licences in `share/licenses`. `check_capture_layer` in
  [`bundle-wine.sh`](../bin/bundle-wine.sh) has the bundled loader list
  the layer from that manifest, without a GPU.
- compatdb.so makes the folder `captures` next to the executable, gives
  the process the variables that load the layer
  ([`runtime::vulkan_capture_env`](https://mach9.app/compatdb_core/runtime/fn.vulkan_capture_env.html))
  and tells ntdll through `set_compat_capture`
  ([Wine-side contract](maintenance.md#wine-side-contract)).
- win32u samples the capture chord once per present
  (`win32u_vkQueuePresentKHR` in
  [`dlls/win32u/vulkan.c`](https://github.com/athei/wine/blob/arm64-patched/dlls/win32u/vulkan.c)),
  starts the layer with `GFXRSetTrimmingState` and stops it after the
  presents it counts. It reads the desktop's key state and handles no
  events for it, so no window procedure of the game runs inside a present
  because of the chord ([`smoke/capturekeys.c`](../smoke/capturekeys.c)
  checks it), and a press counts once the game's window thread has taken
  the key events. Without the setting the present path reads no key.
- A capture starts only from a present through win32u: a game's own
  Vulkan, D3D12 on vkd3d-proton and wined3d's Vulkan renderer. mtld3d and
  DXMT do not use Vulkan; Zink loads the layer but presents without win32u,
  so it records nothing.
- While it records, the layer writes the whole of each mapped memory range
  into the capture at every submit (`unassisted`), which makes a capture of
  a game that keeps much memory mapped large and slow: its default
  tracking (`page_guard`) loses a program's writes to mapped memory on
  macOS arm64, and the program reads zeros back.
- A capture is only of the frames, not a measurement: the layer slows the
  game while it is loaded.

[`bench/gfxr-replay.sh`](../bench/gfxr-replay.sh) replays a capture on a
full bundle or a `MESA_DIST` and prints the time of its frames per round;
its header has the options. The replay draws into images of its own, so it
opens no window, and no display paces it. Compare two Mesa builds as for
`bench/kk.sh`, by alternating invocations.

With `--screenshots <dir>` it replays the capture once and writes its frames
into `<dir>` as PNG files instead, to compare what two stacks draw. A
capture recorded on another GPU can fail to replay on this one, for
example with `VK_ERROR_OUT_OF_DEVICE_MEMORY`: `-m rebind` lets the replay
choose the memory types and allocations, and `--remove-unsupported` drops
what the capture enabled that the driver does not have. Both work in
either mode.

```bash
bench/gfxr-replay.sh Game/captures/Game-<pid>_trim_trigger_<time>.gfxr
bench/gfxr-replay.sh ../build/mesa/dist Game/captures/Game-<pid>_trim_trigger_<time>.gfxr
bench/gfxr-replay.sh Game/captures/Game-<pid>_trim_trigger_<time>.gfxr --screenshots frames -m rebind
```

### Metal capture

compatdb's [`metal_capture`](https://mach9.app/compatdb_core/struct.Rule.html#method.metal_capture)
records Metal frame captures, `.gputrace` documents, on the same chord, into
the same `captures` folder. A `.gputrace` shows what a backend emits for a
frame (encoders, barriers, draws, GPU time per pass), and cannot be replayed
through another driver. The rule's doc says which backend records and how
the files are named.

- compatdb.so sets `MTL_CAPTURE_ENABLED` for the process, without which
  Metal loads no capture layer, and the variables of each backend
  ([`runtime::metal_capture_env`](https://mach9.app/compatdb_core/runtime/fn.metal_capture_env.html)).
  The layer then sits under every Metal call of the process, capture or
  not.
- KosmicKrisp starts and stops on the queue labels win32u inserts on the
  chord, for which win32u enables `VK_EXT_debug_utils` on the host
  instance (our Mesa's `kk_device_capture_label`). A capture holds the next
  three presents of the device whose present took the press, and the end
  label goes to the queue of the third. Further presses start nothing until
  it has ended.
- DXMT samples the chord once per frame on its own (our DXMT's
  `dxmt_capture.cpp`).
- Mullion does the same with its own capture (`mullion_capture.cpp`),
  configured by the `MULLION_CAPTURE_*` variables compatdb.so sets: the
  chord, three frames and the folder.
- mtld3d samples it too and writes beside its log file
  ([`docs/ARCHITECTURE.md`](https://github.com/athei/mtld3d/blob/main/docs/ARCHITECTURE.md)).
- Open a `.gputrace` in Xcode, or inspect it with `gpudebug`.

## OpenGL

OpenGL runs on Zink on KosmicKrisp through Mesa's EGL wherever
KosmicKrisp has a GPU, instead of on Apple's OpenGL, which stops at 4.1
core and 2.1 compatibility.

- `build-mesa.sh` builds `libEGL.1.dylib` and the gallium library with
  Zink, without GLES, GLX and GBM; the bundle ships both in
  `lib/external/`, where Zink finds the bundled Vulkan loader
  (`check_egl` in [`bundle-wine.sh`](../bin/bundle-wine.sh)).
- `build-wine.sh` passes `--with-opengl` and configure finds this EGL
  through the `egl.pc` in `MESA_DIST`, so a build without it fails.
  `SONAME_LIBEGL` is patched to `lib/external/` like the Vulkan loader.
- Zink reports OpenGL above 2.1 only with transform feedback, which our
  KosmicKrisp always advertises.
- KosmicKrisp has no 24-bit depth format, so Zink stores such buffers as
  32-bit float. The device would apply a constant `glPolygonOffset` with
  the float rule, whose step depends on the depth, so Zink applies it in
  the fragment shader with the 24-bit step; on a multisampled buffer the
  draw then runs once per sample. When the bias has one sign for every
  fragment, the shader declares its depth greater or less than the
  interpolated one, so the device can still test the depth before the
  shader. The float rule stays for fragment
  shaders that declare early fragment tests, since the depth test runs
  before the shader, for shaders that write depth, for lines, points and
  polygons drawn as lines or points, and on a multisampled buffer for
  shaders that write memory, whose stores would run once per sample, and
  for shaders that read `gl_SampleMaskIn`, which would hold one sample
  instead of the fragment's coverage.
- The Mac driver takes the choice from compatdb's `opengl` setting
  ([`Rule::opengl`](https://mach9.app/compatdb_core/struct.Rule.html#method.opengl)).
- With `egl` it does not fall back: where EGL does not start, as on a Mac
  without a GPU of the Metal 4 family, it logs a `winediag` message and
  the process gets no OpenGL.

[`bench/zink.sh`](../bench/zink.sh) builds a native benchmark of a shadow
map pass on Zink, depth-only draws with polygon offset on 16-bit and
24-bit depth textures, and runs it on a full bundle or a `MESA_DIST` like
`bench/kk.sh` ([Vulkan](#vulkan)), whose method of comparing arms and
alternating stacks it follows. Zink applies the depth bias of some formats
in the fragment shader, which costs early depth testing; the difference
between the offset arms of a format is that cost. With `--restart` every
draw has primitive restart on, which KosmicKrisp unrolls in a compute kernel
per draw of a list (#356); a run with and one without it on one stack show
what that costs. The arms, the checks and the output are in the header of
[`bench/zink.c`](../bench/zink.c).

## GStreamer

`winegstreamer` decodes audio and video for DirectShow, Media Foundation
and the DMOs games use (the WMA decoder of `wmadmod.dll` among them) on a
GStreamer the bundle carries, so no GStreamer needs to be installed.

- [`build-gstreamer.sh`](../bin/build-gstreamer.sh) builds it from source
  for the floor, LGPL only, with just the plugins and FFmpeg decoders
  games need; its header has the lists and the checks it runs on what it
  stages. Homebrew's GStreamer and FFmpeg are GPL and are not used.
- `build-wine.sh` passes `--with-gstreamer` and configure finds it through
  the `.pc` files in `GSTREAMER_DIST`, so a build without it fails.
  `winegstreamer.so` links its libraries directly, by their paths under
  `lib/external/` ([relocation](maintenance.md#relocation)).
- ntdll sets `GST_PLUGIN_SYSTEM_PATH_1_0` to the bundle's
  `lib/external/gstreamer-1.0/` and unsets
  `GST_PLUGIN_PATH` and `GST_PLUGIN_PATH_1_0`, unless the caller set
  `GST_PLUGIN_SYSTEM_PATH` or `GST_PLUGIN_SYSTEM_PATH_1_0`. A plugin of
  another GStreamer would load a second GStreamer into the process.
- In that case it also points `GST_REGISTRY_1_0` at a file of its own
  under `XDG_CACHE_HOME` (or `~/.cache`), unless the caller set
  `GST_REGISTRY` or `GST_REGISTRY_1_0`, so another GStreamer does not
  write the same registry.
- There is no `gst-plugin-scanner`: the first process of a new bundle that
  uses GStreamer reads the plugins itself.

## Icon font

Programs name Segoe MDL2 Assets and Segoe Fluent Icons for window controls
and toolbars. Those fonts are Windows', not Wine's, so without a replacement
the icons draw as boxes.

- The bundle carries Uno Fluent Icons, pinned in
  [`redist.env`](../pins/redist.env), in Wine's data directory. win32u
  loads every font there and lists it in the Fonts key dwrite reads, so
  each prefix has it.
- Its family name is `Symbols`. wine.inf aliases both Windows names to it
  under `HKCU\Software\Wine\Fonts\Replacements`, the key win32u and dwrite
  read; dwrite does not read `FontSubstitutes`.
- The alias reaches an existing prefix when `wine.inf` is reinstalled
  ([upgrade checklist](maintenance.md#upgrade-checklist)).
- An icon the font does not have draws as it does without the font.
- There is no switch: a program that names neither font sees more font
  families.
- Its licences are in [`licenses/`](../licenses), installed into
  `share/licenses/`.

## Wine Mono

Wine's .NET Framework runtime. Without it every .NET Framework program
fails, and so does every installer whose custom actions host the runtime,
such as those built with the WiX Toolset: `CorBindToRuntimeEx` and
`ICLRRuntimeInfo::GetInterface` return `CLR_E_SHIM_RUNTIME`, while
`CLRCreateInstance` and `ICLRMetaHost::GetRuntime` succeed.

- The bundle carries the release [`redist.env`](../pins/redist.env)
  pins, the version `WINE_MONO_VERSION` in the Wine source's
  `dlls/mscoree/mscoree_private.h` names, in
  `share/wine/mono/wine-mono-<version>`, where mscoree looks for it in the
  data directory. The bundle step stops in its preflight when the two
  versions differ.
- It is the release's tarball for ARM64 hosts, with the runtimes of the
  three arches a process can have: mscoree loads
  `bin/libmono-2.0-<arch>.dll`, the x86_64 one in an x86_64 (ARM64EC)
  process, where it runs under FEX.
- When wineboot creates or updates a prefix, it registers mscoree, which
  installs the release's `support/winemono-support.msi` into the prefix
  without a window: the .NET Framework registry keys and the files in
  `C:\windows\Microsoft.NET` installers look for. It adds about 5 MB to a
  prefix and no measurable time to its creation. A rule for
  `rundll32.exe` that disables mscoree keeps it out; the runtime then
  still starts, but installers do not find it.
  An existing prefix gets it at the first start of a bundle with a new
  `wine.inf` ([upgrade checklist](maintenance.md#upgrade-checklist)), and
  a newer release replaces an older one there.
- A prefix that has Microsoft's .NET Framework does not get the package,
  whose `mscorlib.dll`, `csc.exe` and `machine.config` would replace
  Microsoft's. mscoree looks for a `clr.dll`, or a `mscorwks.dll` that is
  not Wine's, below `C:\windows\Microsoft.NET`.
- .NET Framework 4 can be installed into a prefix that has the package. The
  32-bit part of the next prefix update then registers Microsoft's
  `mscoree.dll`, which passes the call on to `DllRegisterServerInternal` of
  the runtime it picks. Unless `OnlyUseLatestCLR` is set, that is Wine's
  `mscorwks.dll` in the package's `v2.0.50727`, so Wine has to implement it.
- In such a prefix Microsoft's `mscoree.dll` also takes a 32-bit program for
  .NET Framework 1.1 to 3.5 to Wine's `mscorwks.dll`, because the package
  claims these versions. `mscorwks.dll` asks for the runtime of .NET
  Framework 4 in the same process and starts the program on it. It writes
  nothing to the registry, where a value would also hold for a .NET
  Framework 3.5 installed later. Its other functions call Wine's
  `mscoree.dll` or that runtime: Microsoft's `mscoree.dll` would pass the
  call back.
- A DLL that crashes in its registration counts as not registered, and
  setupapi goes on with the next one of `wine.inf`. Without that, the first
  start of a new bundle waits until someone closes the crash dialog.
- Wine opens its Mono installer dialog only when it finds no runtime, so a
  prefix of this bundle never shows it.
- Its licence texts are in [`licenses/wine-mono.txt`](../licenses/wine-mono.txt),
  installed into `share/licenses/`, and the source notice names the
  release's source tarball ([licences](#licences)).

## Windows version

Wine reports Windows 11, build 22000, unless a prefix or a program is set to
another version. Upstream reports Windows 10, which on ARM64 never ran x64
programs, so a program can refuse that combination.

- The registry of a new prefix, `RtlGetVersion` and the file version of
  `kernel32.dll` agree. `ProductName` is "Windows 10 Pro", as on Windows 11.
- A version set in winecfg, for the prefix or for one program, decides what
  `RtlGetVersion` returns. The file version of `kernel32.dll`, which Java and
  Python read, does not follow it.
- wine.inf does not overwrite the version values of an existing prefix. When
  wineboot updates one, it moves the values from the old default, build 19045,
  if they are all the ones wine.inf wrote. A version set in winecfg has another
  `ProductName` and stays.

## Licences

The bundle and Mach9.app carry the licence texts of what they ship, taken
from the trees and packages that ship it, so a text follows its pin.

- A component script stages the texts of its component, and of what the
  component links statically, out of its pinned tree into its dist's
  `share/licenses/<component>/`, from the list in the script.
  `stage_licenses` in [`licenses.sh`](../bin/lib/licenses.sh) copies them
  and stops the build when one is gone; a text that is only in a file
  header is cut out of it.
- Step 4c of [`bundle-wine.sh`](../bin/bundle-wine.sh) installs those
  directories and the texts of what the bundle takes from elsewhere: the
  Wine source, downloads, llvm-mingw, the kegs of the Homebrew libraries
  Step 3 copies, and the crates of `compatdb.so`
  ([`rust-licenses.sh`](../bin/rust-licenses.sh)). Its comment is the list.
  The preflight refuses a dist without its texts, a text Step 4c cannot
  find stops it, and Step 5 checks they are in place. Step 4c names each
  text the build scripts stage (`DIST_LICENSES`) and each crate of
  `compatdb.so` (`COMPATDB_CRATES`), so one dropped from a list fails
  Step 5.
- Step 4c also writes `share/licenses/SOURCES.md`, the source notice: for
  each component the bundle ships under a GNU licence (GPL, LGPL or AGPL,
  alone or as one choice), the source it was built from and its licence
  texts (`write_source_notice`; its comment says where each section's data
  comes from). It takes the data the bundle is assembled from:
  - this repository and its commit, since its scripts control how every
    component is compiled and linked, which the LGPL counts as part of the
    source: in a workflow run `GITHUB_REPOSITORY` and `GITHUB_SHA`,
    otherwise the checkout's commit (`mach9_source` in
    [`sources.sh`](../bin/lib/sources.sh));
  - the Wine source's commit;
  - the repository and commit of each LGPL fork and of GStreamer and FFmpeg
    (`GIT_SOURCES` in `sources.sh`, which
    [`package.sh`](../bin/ci/package.sh) prints into the release notes), and
    the patches on [vkd3d-proton](#vkd3d-proton);
  - the tarballs of the GStreamer wraps `build-gstreamer.sh` stages in its
    dist;
  - the source tarball of the [Wine Mono](#wine-mono) release, which
    [`redist.env`](../pins/redist.env) pins next to the binary one;
  - for each Homebrew keg Step 3 copies from whose licence names a GNU
    licence, the source tarball and the patches of the keg's
    `sbom.spdx.json`.

  A section without its data stops the step.
- A commit no public repository has, a local commit or a tree with
  uncommitted changes, is marked in the notice as not published, with a
  warning; `--strict-floor`, which a CI or release build passes, refuses it
  in the preflight. Public is an https repository that serves the commit
  by its hash, which is how the notice tells a recipient to fetch it, so a
  commit no branch has any more counts while the host still serves it. A
  URL is asked for it, which needs the network; a local clone needs it on a
  branch of its origin (`published_repo` in
  [`sources.sh`](../bin/lib/sources.sh)). A repository that cannot be
  reached is marked as not checked. `--strict-floor` refuses both in the
  preflight, and Step 4c, which asks the repositories again, stops the
  bundle on either.
- proxy-libintl is linked statically into glib and GStreamer, which are
  LGPL themselves and built from public sources by these scripts, so a
  recipient can modify it and relink them; the notice says so.
- `make app` and `make install` put the texts of the launcher's parts into
  `Contents/Resources/licenses` (`APP_LICENSES` in the
  [`Makefile`](../launcher/Makefile)) and link the runtime's
  `share/licenses` there as `engine` and its notice as `SOURCES.md`, which
  the Dock menu's Licenses item selects in Finder
  ([`licenses.rs`](../launcher/core/src/licenses.rs)).
- [`licenses/`](../licenses) holds only texts no tree or package carries,
  each naming where it comes from.

## Loader app

The loader needs `com.apple.developer.cross-architecture-support`, and Wine
does not run without it. macOS honours it only through a provisioning
profile embedded in an app bundle and a signature by a certificate of the
profile's team. The entitlement:

- leaves most of the loader's `__PAGEZERO` as a mapping Wine can
  replace, which Wine claims as its low reserved area, for i386 code under
  FEX and for x64 executables built without relocations for an address in
  it;
- lets a process run with 4K pages instead of 16K;
- gates the hardware x86 memory ordering of [FEX](#fex).

The `__PAGEZERO` covers the low 8 GB. An older macOS than the
[floor](maintenance.md#macos-floors) maps the dyld shared cache inside it,
and the loader does not start there, so the app and its loader declare the
floor in `LSMinimumSystemVersion`.

How the loader uses the entitlement:

- It execs itself with 4K pages before Wine sets up its address space
  (`exec_with_4k_pages` in
  [`loader/main.c`](https://github.com/athei/wine/blob/arm64-patched/loader/main.c)),
  and ntdll starts new Wine processes with 4K pages directly
  (`preloader_exec` in
  [`dlls/ntdll/unix/loader.c`](https://github.com/athei/wine/blob/arm64-patched/dlls/ntdll/unix/loader.c)).
- Everything in a Wine process, FEX included, then runs on 4K pages, so
  page protections, guard pages, decommit and FEX's tracking of
  self-modifying code work as on Windows. The wineserver and other plain
  Unix programs keep the default page size.
- A loader without the entitlement would be killed in that exec without a
  message, so it checks first and exits with an error saying it must run
  from the signed `wine.app`. There is no fallback to 16K pages.
- That exec keeps the path the loader was started with, since macOS gives
  a process the bundle, and with it the identifier, of the path it was
  exec'd with. The process an app execs through its copy of `bin/wine`
  stays on the record of that app, with no Dock tile of its own; the
  processes it starts run from `wine.app`.
- Outside a bundle, a process takes its `Info.plist` from the loader's
  `__TEXT,__info_plist` section, which holds the `Info.plist` of
  `wine.app` itself. Every Wine process of the bundle therefore has the
  identifier the profile grants and uses one Metal compiler cache, shared
  with no other Wine. A process without an identifier would use the
  per-user cache every command-line tool shares.
- With 4K pages the kernel does not grow a mapping in place
  (`mach_vm_reallocate` fails), so libmalloc copies a block of over 2 MB
  on every `realloc` that grows it. Metal grows the index of that compiler
  cache in small steps when it opens it, which took seconds for a large
  cache. The loader links `Contents/Frameworks/winerealloc.dylib`, whose
  interposers give a block that grows past 2 MB at least half again its
  old size and keep a block of over 2 MB that shrinks to no less than
  half
  ([`loader/realloc.c`](https://github.com/athei/wine/blob/arm64-patched/loader/realloc.c)).
  dyld applies interposers only from a library loaded at launch, so they
  cannot live in the loader or in ntdll. The smoke test's
  `check_realloc_probe` fails when dyld does not apply them, and once the
  kernel grows such a mapping in place, when the library can be removed.
  The `grow` case of `smoke/ntdll.c` fails when growing a block in many
  steps costs a copy per step.

The app:

- Wine's `make install` builds it as `lib/wine/aarch64-unix/wine.app`,
  with an ad hoc signature: `build-wine.sh` configures Wine without a
  signing identity or a profile. Its `Info.plist` is Mach9's:
  `build-wine.sh` writes it before the build (`write_loader_info_plist` in
  [`loader.sh`](../bin/lib/loader.sh)) and names it in Wine's
  `LOADER_INFO_PLIST`, and make copies it into the app and embeds it in
  the loader.
- The bundle step moves it to the root of the bundle and the Wine tree
  into it, at `Contents/SharedSupport/wine`, where the loader loads
  `ntdll.so` from (`WINE_APP_TREE_DIR` in Wine's `configure.ac`). The root
  holds a link into the tree for each of the tree's top directories and
  nothing else; `bin/wine` and `lib/wine/aarch64-unix/wine` in the tree
  are links to `Contents/MacOS/wine` (Step 2b in
  [`bundle-wine.sh`](../bin/bundle-wine.sh)). The Wine processes ntdll
  starts run from `wine.app/Contents/MacOS/wine`, which it finds from its
  own directory.
- With the tree inside it, the app's signature seals every file of the
  bundle, and one notarization ticket stapled to the app covers all of its
  code. macOS checks each Mach-O file against its own signature when it
  loads it, and Gatekeeper checks the seal of the whole app only on the
  first start of a quarantined copy. A file written into the tree later,
  such as a development build of a module, breaks the seal but does not
  stop Wine.
- It is named Mach9, the launcher this Wine runs under, and carries the
  games category and Game Mode keys. They reach the processes ntdll starts
  through `wine.app/Contents/MacOS/wine`, such as a game a Windows
  launcher or Steam starts. The process the launcher execs runs from
  `bin/wine`, outside `wine.app`, and stays on the record of the app that
  started it. The bundle identifier stays the one the profile grants.
- Its `CFBundleShortVersionString` is the Wine version `wine --version`
  prints, without `wine-`, and its `CFBundleVersion` the first three whole
  numbers of it. Sparkle compares Mach9.app's version, not this one.
- The signature claims only what the loader needs; `package_loader` and
  `LOADER_RUNTIME_ENTITLEMENTS` list each entitlement with its reason.
- The custom x18 ABI is on only while Windows-side code runs: ntdll turns
  it off in its dispatchers and at the start of its signal handlers, since
  Apple's `<os/arch/arm64.h>` forbids macOS library code while it is on.
- It is signed with the hardened runtime and a secure timestamp, as
  notarization and Mach9's install verification require, from the inside
  out: every Mach-O file of the tree, then the dylibs in
  `Contents/Frameworks`, both without entitlements, then the app as a
  whole (`package_loader`). Code Apple signed keeps its signature.
  `LOADER_TIMESTAMP=0` signs without the timestamp for an offline local
  build, which cannot be notarized.
- The runtime-only copy (`--runtime-dest`) is the bundle without its
  development files, which lie inside the app, so the copy's app is sealed
  again and has a CDHash of its own (`copy_runtime`). Mach9.app holds that
  copy, and the ticket of Mach9.app's notarization covers it; a release
  notarizes the full bundle's app on its own
  ([releases](maintenance.md#releases)).
- An app that embeds the bundle leaves `wine.app` as it is: re-signing it
  or editing its `Info.plist` loses the profile or breaks the signature.
  Entitlements take effect only on a main executable, and every Wine
  process runs as this one, so the other Mach-O files of the bundle need
  none.

## What the bundle step checks

The preflight runs before anything is deleted, Step 5 after assembly, and
the smoke test last, in [`bundle-wine.sh`](../bin/bundle-wine.sh), with
`check_pe64_native` in [`profile.sh`](../bin/lib/profile.sh). Each
function's comment says what it checks and why; each program in
[`smoke/`](../smoke) says what it does in its header. `--skip-smoke`
leaves out the smoke test and the preflight checks only it needs: the
validation layers and the llvm-mingw compilers.

| Checks | Where |
|--------|-------|
| macOS SDK, formulae, Wine SDK, each staged component current against its pin or `*_REF` (which needs the network) and with its [licences](#licences), GStreamer's wraps the source notice names, under `--strict-floor` every git source of the source notice published, on a Mac with a Metal 4 GPU the validation layers at their pin, llvm-mingw tools, provisioning profile and identity, the built loader embedding its `wine.app`'s `Info.plist` with the profile's bundle identifier and the Wine source's version, the Wine Mono pin and its licence text at the version the Wine source's mscoree names | Preflight: `check_*_build`, `check_wine_sdk`, `check_wine_mono_pin`, `check_sources_published`, `loader_preflight`, `check_build_loader` |
| No function of FEX's DLLs stores into the stack slot where its prologue saved a callee-saved register ([FEX](maintenance.md#fex)) | Step 4d: `check_fex_save_slots`, [`check-save-slots.pl`](../bin/check-save-slots.pl) |
| Microsoft's root and disallowed lists signed by a certificate that chains to a pinned Microsoft root, each root's SHA-1 the one its entry names, a second fetch served from the cache, a changed list and a root under another hash rejected ([trusted roots](#trusted-roots)) | Step 4d: [`fetch-trust-lists.pl`](../bin/fetch-trust-lists.pl) and its `--self-test` |
| Inherited `com.apple.quarantine` removed, nothing else | Step 4f |
| No reference to `LEAK_PREFIXES`, no `@rpath` dependency outside the bundle, every dylib loads ([`smoke/dlopen.c`](../smoke/dlopen.c)), GStreamer loads only from the bundle | `check_no_leaks`, `check_rpath_deps`, `check_dylibs_load`, `check_gstreamer` |
| Copied-in components and Wine's `winscard` (built only with PCSC), their [licences](#licences) and the source notice in place, the [icon font](#icon-font)'s aliases in `wine.inf`, mtld3d's DLLs the release's, the `d3d12/mullion` tree only Mullion's D3D12, its `mullionmetal.so` with the rpath to the default unix dir, FEX as `xtajit*.dll`, marker machines, no i386 `d3d12.dll` or `d3d12core.dll` in the default dir or any Direct3D tree, native 64-bit PE ([Direct3D trees](maintenance.md#direct3d-trees)) | Step 5, `check_trees_arm64x`, `check_pe64_native` (`profile.sh`) |
| No PE debug sections or symbol tables (stripped by Step 4e; `--keep-symbols` skips the stripping in Step 4e, and Step 5 reports the count of files with symbols instead of failing), no dangling symlinks | Step 5 |
| Vulkan driver and manifest, EGL with Zink, ntdll's compatdb hooks | `check_vulkan`, `check_egl`, `check_compat_hooks` |
| The root of the bundle holding `wine.app` and the links into its tree and nothing else, `wine.app` signature, entitlements and `Info.plist`, the signature of every Mach-O file in it, by the loader's identity with the hardened runtime and its timestamp setting and without `get-task-allow`, the loader linking `winerealloc.dylib` in `Contents/Frameworks`, the same `Info.plist` embedded in its loader, the loader's `__PAGEZERO` size and `LSMinimumSystemVersion`; a process started through `bin/wine` keeping that path, outside `wine.app`, from a loader that embeds `wine.app`'s `Info.plist` ([`smoke/exepath.c`](../smoke/exepath.c)); dyld applying the interposers of `winerealloc.dylib` in a Wine process, and the kernel still refusing to grow a mapping in place with 4K pages, which they work around | `check_loader_app`, `check_exec_path_runs`, `check_realloc_probe` (smoke test) |
| `minos` of every Mach-O at most the floor, no import of `FLOOR_NEWER_FUNCS` ([macOS floors](maintenance.md#macos-floors)) | `check_minos`, `check_floor_newer_imports` |
| No host library exports C++ or LLVM symbols, no Objective-C class name in two of them | `check_host_symbols` |
| After the smoke test, `wine.app` still verifies as a whole; with `--runtime-dest`, the copy is the bundle without its development files, its `wine.app` sealed again passes `check_loader_app` | End of Step 5; Step 6, `copy_runtime` |
| A fresh prefix whose wineserver was started before the first program boots with its drives, the system directories of `C:\windows` and its services, also one whose `dosdevices/c:` points to an empty directory, which gets no `drive_c`, and in which a program ends with an error that names the directory while it is missing, one whose first boot could not run `services.exe` gets its services at the next start, one that `wineboot -i` makes gets a single `services.exe`, with msync and compatdb, with the DLL overrides of the built-in rules alone and no Mono or Gecko dialog, and the programs in `smoke/` run on every arch and tree: Direct3D trees, WGL, on Zink a buffer an i686 program maps through a client pointer range keeping its memory and data, and an unmapped one losing its range, while another thread deletes a context of its share group or exits with one current, Vulkan, D3D12, on both D3D12 trees also a compute shader counting the bits and finding the highest one of sign-extended 16-bit values (FB26113658) and of masks of all ones or zeros, one in DXIL of Mesa's compiler, which writes an `i1` true as 1, storing the right words, and one in DXBC adding two selected values without losing one, `SV_Position` and `SV_Coverage` having Direct3D's values at a centroid and in pixel shaders that run per sample, Direct3D 11 swap chains and a Vulkan surface that a third process creates on the windows of two others, one of them a child window in the other's toplevel, OpenGL on Zink and on Apple's OpenGL that a process and a third one draw in colors of their own into child windows of the first in another process's toplevel, each child showing its color in a capture of that toplevel, GDI drawing of one process into the toplevel of another and into its own child window there, also from i686 into x86_64, each frame read back by the toplevel's process, also after and during resizes and after a move of the container that holds the child, a first frame that the toplevel's process was too busy for and a drawing through a DC from before a resize each followed by a `WM_PAINT`, `GetDC` waiting once for a window whose thread handles no messages and not at all for a toplevel with per-pixel alpha, and the last frame shown in a capture, a popup that another process renders into, and one that holds a child window of its renderer, both showing the renderer's color after `SetParent` made them children of another window of their process, with Direct3D 11 and OpenGL, DXMT's stream output from vertex and geometry shaders, with and without a rasterized stream, and its geometry pipeline without stream output drawing only stream 0 and running a vertex shader's UAV atomics once per strip vertex, and giving its geometry shader no triangles past the end of a triangle strip with adjacency and the adjacent vertices Direct3D gives its triangles, also with an odd count, under Metal shader validation, DXMT's bounds on shader bytecode, its `IDXGIFactory7`, its context state and deferred context lifetimes, the release of its device right after a draw and of a swap chain in a DLL's detach at process exit, its `Flush` waiting for writes of a texture shared with another device and for nothing else, without keeping other threads from the context, its depth bias on D24 targets, depth and stencil in copies between them and staging textures, the typed buffer views it takes, which must be those `CheckFormatSupport` reports and read the right elements, its geometry and tessellation pipelines across index formats and indexed and non-indexed draws, every layer of cube textures whose layer count is no multiple of 6, its occlusion queries that end without a draw, or that a command list leaves open, completing, the initial data of 12800 subresources created without a flush in between, a texture bound as an output leaving its shader resource slots, a dynamic buffer mapped by a command list and by the program, the texture descriptions it refuses, a render pass with more scissor rectangles than Metal's driver keeps, the events of its fences, a depth-only draw after one without a depth test, atomics past the end of a view, buffers of which a shader uses only the counter or the size, initial data at any pitch, updates and copies of staging textures, copies between a format and its sRGB twin, the display modes for 16-bit float buffers, a refused resize and frame latency of a swap chain, a resize while the program holds a back buffer or a view of one, WaitForVBlank, outputs a pixel shader does not write, derivatives in a quad some pixels of which have returned, a LOD halfway between two mips, a sampler's bias with gradients and LOD queries, evaluated inputs that share a register, a centroid with a sample mask, also that of `SV_Position`, writes to unbound UAV slots, a pixel shader's UAV writes under a sample mask and occlusion queries at a forced sample count without a target, reads through views some or all of whose mips `SetResourceMinLOD` takes off, stores of a pixel shader with forced early tests on multisampled targets, integer clears of UAVs in each format, which must store the bits they are given, and textures with unordered access keeping Metal's lossless compression, `ClearView` of UAVs with and without rectangles, a `SetResourceMinLOD` clamp above a sampler's `MaxLOD`, the order of two draws' stores to an element from different tiles, one render pass for draws that build lists of fragments, no writes of a pixel shader with a lock behind a discard or for samples that the sample mask excludes, and the geometry shaders it takes as pass-throughs, also behind tessellation, and those it must not, each of these but the shared registers and the clamped mips also under Metal's API and shader validation, DXMT keeping the last store or atomic of a compute, vertex, hull or domain shader's thread to a texel or a typed buffer's element and having a read after an atomic return its result, on the GPU and by the stores and fences `metal-objdump` counts in the shaders its converter makes, no fence where no later access can change the texel, for typed buffers by that count alone, since the GPU loses a store to one in too few runs ([`smoke/storeorder.c`](../smoke/storeorder.c)), DXMT's NVIDIA extensions on with `nvext` and off without it (vendor ID, NGX registry value, `nvngx.dll` and its entry points, `nvapi64.dll` and `NvAPI_Initialize`), also with `nvext=false` and the variable exported, Direct3D 11 textures shared between two processes through a legacy shared handle and an NT handle with a keyed mutex, the Direct3D 12 programs again under a `dxgi=dxmt-mullion` rule, there with D3D12 on Mullion, its log showing `d3d12.dll`, `d3d12core.dll` and `mullionmetal.dll` loaded and no `winevulkan.dll`, `vulkan-1.dll` or vkd3d-proton, without a Metal 4 GPU also, where it passes or stops at its first device with the HRESULT, D3D12 for i686 failing to load with 126 on either tree, Direct3D 11 and 12 used in one process at once, each presenting to a window of its own, with either one loaded first and under both values, reserved BC textures of D3D12 with the standard tile shape holding what is written to each of their mips and to a tile through `CopyTiles`, also at sizes whose mips Metal loses in a sparse texture (FB26113639), and one of 1024x1024 reading zero in a tile without memory and keeping a mapping when it is copied from a texture without any, and with NGX initializing on a D3D11 and a D3D12 device, the display adapters' `DriverVersion` and `ProviderName` NVIDIA's with `nvext` and Wine's without it, each in a new session, after `dxgi.dll` loads and after a display mode reset rebuilds the display devices, and `WinVerifyTrust` accepting the signed `nvngx.dll` placeholder and rejecting it unsigned, changed or signed by an untrusted key, with its signer chaining to a trusted root, a Direct3D device under each value of the backend keys ([below](#device-runs-by-key)), wined3d's command stream thread catching up with its client in fresh queues, WMA decoding, FEX on code that faults or changes, also from another process, x87 code included and with both x87 precisions, on stores into the code's own page that must not run the instructions before them again, on a page its code keeps storing to, whose code must still change when written, also below code that compiles before it, on code in a view of a section that the program or a child rewrites through another view, with and without flushing the instruction cache, with `WriteProcessMemory`, also once every handle of the section is closed, also with a view mapped without write access, whose writes must not reach the section nor get lost while the page is made copy-on-write again, and with the writer in a process that was ended, in a view that nothing else can write, for which Wine must answer so, and once a flush on one view stops the checks for the whole process (the `alias_view_*` cases, the flushing ones last), on the time a first call takes, which must not grow faster than the code it compiles, in such a view and in private memory (`compile_cost`), on the time stores into a page that also holds code take, against a data page (`store_cost`), on the time calls of compiled code take after file reads, one of them into a NULL buffer, that write no code, against before them (`read_cost`), on the 64-bit stack depth after stores into the code's own page and suspends in a block that spills, on the address of a fault in a mov from a memory offset, on x87 operations, which must keep the callee-saved registers, on x87 integer stores of NaN and out of range values, which must store the integer indefinite value, on the x87 registers in the contexts of exception handlers, which can change them, and of `GetThreadContext`, on locked adds of several threads whose operand crosses a 16-byte, cache line or page boundary, on locked adds and compare-exchanges over the first two while another thread stores to the bytes next to the operand, on locked operations on such an operand that faults in one of its pages or in both, which must report a write of the program's instruction and take place once, or whose writes a write watch or FEX tracks, on the registers a handler sees of a YMM load that faults in its second half, on the memory FEX keeps of terminated threads, on far jumps, which must raise an access violation for a null selector and others that are no code segment, on a fault after a return into a block with more than 1 MB of ARM64 code, on loads of SS with the selectors of Windows' GDT, which take only user data at RPL 3, also through IRETQ and on new threads after its disk cache filled the heap, on the processor count of `GetSystemInfo`, which must match its active processor mask, also with `WINENCPU` set for one process, on a program that reads all memory `VirtualQuery` calls committed, private and writable while its threads run new code, which must not find FEX's own (`scan_memory`), on x86_64 also not while FEX allocates code buffers (`code_buffer_scan`), on code whose pages go away, that this or another process writes or that becomes writable while it compiles also with its disk cache on, alone and with full SMC checks, an i686 and an x86_64 process sharing its disk cache without deleting each other's, and memory and other system calls that write its pages, the EFLAGS exception handlers run with and give back, the exception record and context x64 `KiUserExceptionDispatcher` passes to a hook that x64 code sets in the pointer it calls first, an aarch64 debugger attaching to and detaching from an i386 and an x86_64 process and an x86_64 debugger doing so with an i386 process, each once continuing its break-in and once passing it on, an aarch64 program starting a thread at a 64-bit address in an i386 process, threads terminated while they signal an event, wait on one, on two or alertably, close handles, map new msync pages or query memory, with a handle that takes the value of one a terminated thread used still cached by ntdll, terminated threads leaving no stacks behind, also when another process terminates them, nor other private memory in an aarch64 or i686 program, an i686 program terminating 3000 threads one after another, the stack of a terminated thread staying while a lock's queue of waiters, a pending overlapped read or a fiber uses it, threads terminated in `GetMessage` and at random moments without a stack changing under another thread, a thread started with `CreateThread` getting its own copy of a thread-local variable, its DLL thread attach and detach and its FLS callback, the prefix's `vcruntime140.dll` with the file version of its `msvcp140.dll`, the .NET Framework runtime of the bundle's Wine Mono starting through `CorBindToRuntimeEx` and through `CLRCreateInstance` on every arch, and the .NET Framework 4 `Release` value its support package writes in each arch's registry view, Wine's `mscorwks.dll` answering the registration and the process end that Microsoft's `mscoree.dll` passes to it, and the DLL after one that crashes in its registration still registered ([`smoke/regdlls.c`](../smoke/regdlls.c)), none of the functions `mscorwks.dll` shares with `mscoree.dll` calling Microsoft's, and a program for .NET Framework 2.0 started on version 4 ([`smoke/netshim.c`](../smoke/netshim.c)), `gdi32.dll` exporting `D3DKMTSetProcessSchedulingPriorityClass` and a call of it returning, on every arch, the version resource a program reads from the prefix's `d3d9.dll` on every arch being mtld3d's, and of its i386 `d3d8.dll` being mtld3d's under the built-in rules and Wine's under `d3d8=wined3d` and under `d3d9=wined3d`, an exe whose base relocation directory points into zero fill, as in an NSIS installer with a mingw stub, running at its preferred base, `GetMenuItemRect` and `MenuItemFromPoint` recomputing an invalidated menu bar with an owner-drawn item without holding the user lock, an input context that becomes active after the driver sent the open status of the macOS input method getting it, and one that the program opens or closes itself after that staying as it is when the same status comes again, on a display that lists two rates 1 Hz apart at the desktop's size, such as 59 and 60 Hz, each listed rate set at that size with EmulateModeset off, also each rate of a pair set while the other one is current, reading back as set, the cursor clipped to a fullscreen foreground window right after an emulated display mode change without a button press, and window rects, cursor clips and cursor positions reading back as set in an emulated mode whose edges fall on half a raw pixel, when the display lists such a mode, the Dock and menu bar hidden once for an owned popup that covers the screen while its owner reaches past the screen's edge, on a Mac with one monitor, and the popup staying where the program put it, also when it grew before the program became the active application, the registry link of display source 0, pointed at the key of another display, and the source's position, moved to where it was beside that display, both going back once the sources are written again, with the monitors unchanged, also with a 640x480 mode set, and the position staying when only the emulated mode has it, a reset of the display modes dropping the one of a display that is not attached, a window scaled in an emulated mode transparent where it has the red of its color key and not where it is blue, on a Metal 4 GPU the Metal layers of closed OpenGL windows, also after a frame into a window of another process, and of released Direct3D 11 swap chains freed while the thread that made them runs on ([`smoke/layers.c`](../smoke/layers.c), whose IOSurfaces [`smoke/surfaces.c`](../smoke/surfaces.c) counts), a window whose `WM_SIZING` handler waits for the next frames of its OpenGL thread getting them while its edge is dragged and it destroys OpenGL child windows, LDT selector queries answered as on Windows without an LDT, on every arch a palette growing from 4 to 8 MB in many `ResizePalette` calls, whose memory Wine's native side gets from `realloc`, without a copy for each, `WriteProcessMemory`, through the pseudo handle and a real one and refused through one without `PROCESS_VM_WRITE`, into the program's own writable and executable page after native code ran on it and `ReadFile` into one while another thread runs its code, the program's own code in an aarch64 program and ntdll's ARM64EC code in an x86_64 one, replies of the wineserver, short ones and ones longer than a page, into pages with a write watch, on every arch, and in an aarch64 program into a page that native code ran on, on every arch `WriteProcessMemory` and `NtWriteVirtualMemory` into pages of another process that code ran on, which must then run the new code and report the same protection as before, while a write to a read-only page of it still fails, `ReadFile` of that process into such a page and `NtWriteVirtualMemory` into it working after a `WriteProcessMemory` and another run of the code and failing once either process made the page read-only, the same calls into pages of another process and of the program itself that have a write watch, after which `GetWriteWatch` must report exactly the pages written, also while the other process is suspended or has not run yet, memory calls whose result pointer is not accessible returning an access violation and leaving another thread able to allocate memory, native code of an aarch64 program running without a fault while its page is made writable and back, an aarch64 program's `NtWriteVirtualMemory` from a source that overlaps it from above and from below into a range that runs from a writable page into such a page, on aarch64 and x86_64 the list that hands memory calls of other processes to an x86 emulator ending after its last entry also when a flush was requested while it was empty, overlapped reads on a named pipe and a loopback socket completing with their `OVERLAPPED` at any offset from a 16-byte boundary, on every arch, a thread of an aarch64 program killed by the end of its process or by `TerminateThread`, also while suspended, inside a unix call that holds a lock its thread-local destructor takes ending only when the call returns, its handle signaled only then or after the wineserver's limit of a second, a request from the call that ends the process's other thread leaving the wineserver running, and a call that does not return not keeping the process, the main thread, which runs the Cocoa run loop without a TEB, running on at the end of its process with its server requests failing, the main queue and the main run loop staying on it and waits from another thread for blocks on them ending, a SIGQUIT to it neither ending the unix process nor moving the main queue, and a lingering process whose main thread runs so staying until its child exits, a process whose exit handler sleeps after it closed its server socket ending with its own status, not by the wineserver's SIGKILL, an `abort()` inside a unix call ending the process with the assertion exception and a read of address 0 inside one returning an access violation from the call, on every arch, `VirtualQuery()` returning while a thread is suspended inside `dlopen()` and another loads a builtin's unix library or unloads a builtin whose unix library is loaded, on every arch, a fake i686 `steamclient.dll` and x86_64 `steamclient64.dll` loading as they are without `lsteamclient.dll`, and with a stub `lsteamclient.dll` beside them, for x86_64 also an ARM64EC one, running the stub's code for the exports the stub shares, also when loaded under a file name in capitals, without their DllMain and the x86_64 one without its `tier0_s64.dll`, while their other exports, a data export and the i686 one's link-time base in its header stay as they are, and an ARM64 `steamclient64.dll` in an aarch64 process and an ARM64EC one in an x86_64 process, with a stub `lsteamclient.dll` beside them, left as they are, with ntdll's error line that it does not redirect ARM code, ARM64EC code calling an x64 memmove and memset through imports without an exit thunk, as an LLVM build's DLLs do with Microsoft's vcruntime140, a child that a program starts with an environment block of its own getting the program's x87 precision, from compatdb's built-in rule and from an exported value, a program that starts a child and exits ending at once for that child, its unix process staying until the child exits when `WINE_COMPATDB_APP_PID` names it ([linger at exit](compatdb.md#linger-at-exit)) and not without, a desktop started in a persistent wineserver after the Mac's display switched to a mode of another size while no Wine process ran reading the new size, and the old one after the switch back, when the display takes another mode ([`smoke/hostmode.c`](../smoke/hostmode.c) switches it), every process of a session with waiting programs of every arch ending within a second of a SIGKILL of its wineserver, with msync and with `WINEMSYNC=0`, a running program reading each mode the Mac's display switches to and back from, of another size and of another rate, as its current and its registry display mode, with EmulateModeset off and on, and with it on a smaller mode the program set with `CDS_FULLSCREEN` staying current across such a switch while a reset with no mode goes to the mode switched to, and outside Wine, GStreamer, KosmicKrisp reading data written through one buffer or image back through another bound to the same memory and giving the same depth from two vertex shaders that compute the same position, with and without `Invariant`, writing the right depth from a pipeline that differs from an earlier one of the same pipeline cache only in its depth clip state, also when the earlier one comes from saved cache data, covering with a subgroup operation before a break only the invocations that leave the loop with it, taking the upper of two equally near mips in samples and in the LOD queries of compute shaders, counting the depth bias of a D24 target in D3D's unit at every depth, keeping the other aspect of a combined depth and stencil image when only its depth or only its stencil is copied, also with 2, 4 and 8 samples, storing the right samples of attachments with 8 samples that a render pass loads and resolves, also when a barrier splits the pass, and of those that a pass clears and goes on with after a barrier or after it was suspended, and under Metal's API validation too, keeping the last of a compute, fragment, vertex or tessellation evaluation shader invocation's stores to a texel in write-only images, also through two views of one and, in compute and fragment shaders only, as it does not order them in the other two, of stores to the texel of a loop's next turn and to that of this one, with a texture fence in the MSL for each store but the last where the second of these is behind the loop, and the last of its stores to a texel buffer, with such fences too, a read after a store to an image giving the stored value, with no fence in a loop of a vertex function that stores one value, and the last of two stores of a loop's turns to a texel of an image the shader also reads in all four stages, taking every shader of a second process from Mesa's disk cache, in this program and in the D3D12 one, and none with another driver option or, the driver's own blit shaders included, with robust buffer access, without storing the pipeline cache data a program loads there, copying a multisampled image only after the render passes before the copy, keeping the bits in copies between multisampled images of different color formats, these copies also under Metal's API validation, holding back the command buffers behind one that ends with a barrier or a wait for an event, sparse images of BC formats with the standard block shape, whose mapped tiles and mip tails hold what is copied to them while the rest reads as zero and non-resident, keeping the colors and depth of render passes that follow each other on the same memory without a barrier under the engine name of vkd3d-proton, in one command buffer, in many, in secondary ones, in many submissions and in resumed passes, also through other views, layers and images on that memory, with a dispatch between the passes or timestamps inside them, after multisample resolves and after more passes than KosmicKrisp keeps track of, with Metal's barriers for the passes that share memory and hardly any for those that do not, drawing right in render passes that have more or fewer color attachments than the pipeline names or lack its depth and stencil attachment, also from indirect command buffers, under queries and with 4 samples, drawing every pixel of a render pass whose draws or clears set more scissors for several viewports than Metal takes in one encoder (FB26113657), also with 4 samples, with rasterizer discard, and in clears of views that do not start at the first, these also under conditional rendering, reporting one host-visible memory type, and to the idTech engine a DEVICE_LOCAL-only type before it that a buffer and an image copy through, and Intel's vendor ID to Wolfenstein: Youngblood alone, warning once that a 64-bit view of an image without atomic usage takes the lock for 64-bit atomics, adding up 64-bit image atomics on one texel through two views of it and, in bounded time, from 65536 compute invocations through one, 64-bit adds, maximums and compare-exchanges of a compute dispatch on one buffer word, shared word or texel ending right and returning values that fit a serial order of all of them, also with lanes that leave a loop one after another, return early or fill only part of a subgroup, and, in a separate check that pins KosmicKrisp's subgroup lock and changes with it, in lane order within each subgroup, 64-bit image maximums with an unused result, as Unreal Engine 5's Nanite uses them, every lane on one texel, leaving the largest value both natively, on an image with atomic usage of a device whose other atomics take no lock, and under the lock, on an image without, its warning following only that image's descriptor, an invocation's atomics, stores and reads of one texel, and those of its group on the two sides of a barrier, keeping their order, on images and texel buffers, finishing dispatches whose workgroups wait for each other's stores to a coherent buffer, as Nanite's culling does, with a subgroup prefix sum in the loop, with only barriers of the workgroup's memory, and with much to compute in each turn and robust buffer access, and a dispatch whose workgroups all wait for the last one to start, and those that wait for stores to a coherent image or texel buffer in a loop without a barrier, also when the loop reads the image, texel buffer or storage buffer through a second, read-only binding, with and without the Vulkan memory model, and whose invocations wait for a lock that each releases before it leaves the loop with a break, which Metal can do after the loop (FB26119372), or count up a word with a compare-exchange in a loop and use its result after the loop, fragment shaders on a target with 4 samples loading what they just stored to an image, also a coherent one, which Metal can load ahead of the store (FB26119374), writing memory once per pixel, not writing after a discard, and ending loops that repeat a compare-exchange on a texel, after a discard and at sample rate too, and, also on a target with one sample, loops that wait for the pixel's own atomic through a read-only binding of the image, and counting each run once with 64-bit atomics on one word and with a statistics query, at sample rate and per pixel, the query also with blending, with sample masks, with `early_fragment_tests` at sample rate and with a depth test that part of a pixel fails, not running for the samples that the sample mask leaves out, which keep their color, also with `early_fragment_tests` and a discard, a cull distance or a coverage that the shader returns, and having `FragCoord` at the pixel's center also with a `Centroid` decoration, fragment shaders with `early_fragment_tests` on targets with 1 to 8 samples keeping their writes to images and texel buffers, with and without a depth test, changing nothing outside of their views, and an occlusion query counting the samples of the pixels they discard, timestamps that read after the dispatches, draws and copies recorded before them, also inside render passes, and that are all written (FB26115560), a long run at NONE included, render passes split by such timestamps keeping their attachments, resolves and queries, and one split by an indirect-count draw keeping a read-only depth attachment it samples, these also under Metal's API validation, triangle lists drawn with primitive restart in a pass and after a geometry shader draw in the next keeping that draw's output and drawing as without restart, draws still sampling the texture pushed to descriptor set 0 before a blit or a resolve by shader, statistics queries ended outside a render pass becoming available only with their full count, render pipelines keeping each shader's MSL text once and at its length and drawing from it, also under a fragment shader invocations query and when created from pipeline cache data, samplers with a min or max reduction reading the right texels where KosmicKrisp emulates them, with at most 2 KB of MSL text a sample, and keeping its device through presents to windows that are ordered out right after they were shown, each swapchain destroyed right after its present, losing the device 10 s into a compute dispatch that does not end, with its shader named in the error line, which also ends the creation of a pipeline with a 64-bit image atomic and a submit that wait for the dispatch, and, in a process started after that one ended, not for a submit held 12 s for a host signal, each printing what the wait is for, losing it also when the Metal command buffer of a sparse bind fails, with Metal's error in the log, and `vkDestroyDevice` waiting for that command buffer, ending a fragment and a compute shader whose bounded loops compare against a never-written element of a private array, with the MSL scratch array that holds it initialized, and running a compute shader that uses the texel and the residency code of a sparse read after the branch that made it, also of a sparse image smaller than a tile and of a small level of narrow, tall ones, and reading 0 from such a level without memory right after a copy to it, and reading through one sparse image what a render pass or a copy wrote through another one on the same memory, reading 0 from sparse buffer and image tiles that were unmapped last (FB26119371) and dropping writes to them, and a compute dispatch reading what a `vkCmdUpdateBuffer` before it wrote, with only a COPY barrier between them, in four processes at once, and reading a constant table and a storage buffer, writing a storage buffer, counting atomically in one, and counting in and reading one through its address, at the right place with an index that a selection with a subtraction on one side computes, with and without robust buffer access, and giving 0 for a robust load of a coherent vector whose later components pass 4 GiB, and with robust buffer access no access to a texel buffer at an index up to 16 texels before or after its view reaching the buffer, for views that start at each word of 16 bytes, and counting the bits and finding the highest one of sign-extended 16-bit values (FB26113658) and of masks of all ones or zeros, also of 64-bit values and of values that stay in 16 or 8 bits, and computing the right values in two shaders with 300 nested ifs, one of them with a loop around and one between the ifs, and in one with a branch that never runs, on which Metal's compiler would crash (FB26117193), and compiling a shader library, a compute and a render pipeline that Metal's compiler service was interrupted at once more while no other compile runs, but not after another error, nor again for one that was interrupted both times, and compiling at the same time the pipelines that a command buffer uses right after they are created, with the results of the recorded order (all built against the Vulkan headers in `MESA_BUILD_DIR`, so a bundle step on a Mac with a Metal 4 GPU needs that tree), and EGL with Zink's depth bias on 24-bit depth buffers, multisampled ones included, also on draws that pass the depth test only with their offset, its pixel buffer object transfers of float and signed normalized texels, programs drawn over many frames without color writes or with a point size and no points, through the variants Zink compiles for them in the background, its queries: statistics queries that are active together, occlusion queries over many frames with query objects that are not begun again, more live query objects than KosmicKrisp allows memory allocations and more occlusion queries alive at once than KosmicKrisp has slots for, the queries also under Khronos' validation layers, which may report no error | `smoke_test` and the `check_*` functions it calls |

On a Mac without a Metal 4 GPU, such as a hosted CI runner, the checks
that need a KosmicKrisp device or Zink change or are left out, and so are
the stream output and `dxmt.exe` runs on both Metal trees, which are for
the path for Apple GPUs, the runs of `storeorder.exe` on the GPU, and the
`otherwindow.exe`, `clientview.exe` and `sharedres.exe` runs, except the
GDI runs of `otherwindow.exe`. So are the checks that
need Apple's accelerated OpenGL on a Mac without it
([`smoke/metal4.m`](../smoke/metal4.m),
[`smoke/opengl.m`](../smoke/opengl.m)). The step says which, also for
the OpenGL runs of [`smoke/otherwindow.c`](../smoke/otherwindow.c) on
Zink and on Apple's OpenGL. Without the Screen Recording permission of
the app that runs the step, those runs and the ones of
[`smoke/clientview.c`](../smoke/clientview.c) cannot capture the window,
and the step says that it did not check the colors, and without the
Accessibility permission it leaves out the programs that need posted
input, [`smoke/sizing.c`](../smoke/sizing.c),
[`smoke/rawmotion.c`](../smoke/rawmotion.c) and
[`smoke/capturekeys.c`](../smoke/capturekeys.c). Mullion's D3D12 still runs
without a Metal 4 GPU (`check_d3d12_mullion_no_metal4`, see
[Mullion](#mullion)): its log must show Mullion's DLLs and no
vkd3d-proton, and the run must pass or stop at its first device with the
HRESULT.

Each run of the smoke test has a time limit (`run_limited`). A run that
reaches it fails the step, which first prints the pid and command line of
the run's process and of every process of its prefix, the wineserver
included, and a `sample` of each. These and the program's log are all that
is left of it: the prefix goes when the step ends.

### Device runs by key

`check_d3d_devices` runs [`smoke/d3ddevice.c`](../smoke/d3ddevice.c) once
per row below and arch, with a `WINE_COMPATDB` rule for it. Each run
creates its device, clears an 8-bit UNORM target to `0xff3366cc`, reads
that pixel back, and matches its `compatdb:` lines and the DLLs it loads.
`check_wgl_runs`, `check_nvext_runs` and `check_default_resets` run the
other programs the table names.

| Key | Values and runs |
|-----|-----------------|
| `d3d9` | None (mtld3d), and `wined3d` on Zink, on Apple's OpenGL and on wined3d's Vulkan renderer: D3D9 on i686, x86_64 and aarch64 |
| `dxgi` | None and `dxmt-mullion` (DXMT): D3D10 and D3D10.1 on every arch, D3D11 on aarch64 (`dxmt.exe` covers the others). `wined3d`: D3D11 on Zink (11_1), Apple's OpenGL (9_3) and Vulkan; D3D10 and D3D10.1 on Zink and Vulkan; D3D10.1 at 9_3 on Apple's OpenGL |
| `d3d8` | i686 only. None and `mtld3d`: mtld3d. `wined3d`, `default`, and under `d3d9=wined3d`, `d3d9=wined3d;d3d8=mtld3d` and `d3d9=default`: Wine's, on Zink; `wined3d` also on Apple's OpenGL and Vulkan |
| `opengl` | None (`egl`, Zink) and `cgl` under each wined3d API above, DirectDraw's HAL device on every arch included. `wgl.exe` on x86_64 with `egl` (Zink) and `default` (Apple's OpenGL, upstream's choice) |
| `wined3d` | `vulkan` under each wined3d API; `gl` over an exported `WINE_D3D_CONFIG=renderer=vulkan`, D3D9 on x86_64 |
| `nvext` | `nvext.exe` on x86_64 and aarch64, under `dxmt-vkd3d` (DLSS in D3D11) and `dxmt-mullion` (D3D11 and D3D12): `true`, none, and `false` over an exported `DXMT_ENABLE_NVEXT=1` |
| `default` of `dxgi`, `d3d9`, `wined3d` and `nvext` | `hello.exe` on x86_64 and aarch64, which must get the wined3d trees |

Without a Metal 4 GPU the DXMT, Mullion and Vulkan runs are skipped, and
the wined3d runs on the built-in `opengl` must fail with winemac.drv's
line that Mesa's EGL did not start, then find no adapter. Without an
accelerated Apple renderer the `opengl=cgl` runs must fail with CGL's
`kCGLBadPixelFormat` and wined3d's missing context, then find no adapter.
The mtld3d runs need only an Apple GPU family 2 device and run
everywhere.

## Homebrew libraries and the floor

The libraries in `lib/external/` other than Mesa's, GStreamer's and
GFXReconstruct's are Homebrew's: `BUNDLED_FORMULAE` and their runtime
closure. Homebrew pours the bottle of the host's macOS major version, and
a bottle's `minos` is the deployment target of the Homebrew that built it:

- Since the release that sets `MACOSX_DEPLOYMENT_TARGET` in its compiler
  shim, Homebrew compiles at the build host's major version, so its
  bottles, and what it builds from source, have the `.0` release of that
  version as `minos`, unless the formula's build sets a target of its own.
- Earlier Homebrew set no deployment target, and clang on the floor's
  major version took a minor version above the `.0` release. A bottle
  built that way is above a floor at the `.0` release on its own major
  version, and stays until Homebrew bottles the formula again. The
  bottle's tab (the `sh.brew.tab` annotation on ghcr.io) names the Xcode
  and Command Line Tools it was built with.
- A local build takes the host's kegs as they are, and the bundle step
  warns about each one above the floor. That is expected for a local
  build, which is not distributed.

A CI build brings the bundled formulae to the floor in its Homebrew step
([`brew.sh`](../bin/ci/brew.sh), [Homebrew formulae](maintenance.md#homebrew-formulae)):

- It reads the `minos` of every dylib in their kegs and builds each
  formula with one above `MACOS_FLOOR` from source
  (`brew reinstall --build-from-source`).
- The step fails, naming the dylibs, when one is still above the floor.
- The keg cache keeps the kegs built from source, so a formula is built
  again only when a new version's bottle is above the floor too.
- The bundle step checks every Mach-O again; a CI or release build passes
  `--strict-floor` ([releases](maintenance.md#releases)).

Before moving the build to another macOS version, check that version's
bottles: `formulae.brew.sh/api/formula/<name>.json` lists every tag's
bottle (`brew fetch --bottle-tag` may know only the host's). Unpack each
and read its dylibs' `minos` with `vtool -show-build`.

Static linking:

- Nothing from Homebrew is linked statically into a file the bundle
  ships.
- Wine's unix modules load Homebrew's libraries by soname.
- The libraries that are linked (GStreamer's, DXMT's LLVM, DXMT's and
  Mesa's own archives, and GFXReconstruct's LZ4, Zstandard and zlib) are
  built here for the floor, with Homebrew off `PATH` for Mesa and
  GStreamer and out of CMake's search for GFXReconstruct.
- `minos` does not show a static object that needs a newer macOS; only
  the linker's warning that an object `was built for newer` macOS does.
  After adding a static dependency, search a clean build's log for it.

## Limitations

- A native ARM64 program cannot load a Direct3D name whose marker in
  `aarch64-windows` is AMD64: the loader fails with error 193
  (`ERROR_BAD_EXE_FORMAT`). The bundle step therefore stamps hybrid
  markers and requires every 64-bit module of every tree to be ARM64X
  ([Direct3D trees](maintenance.md#direct3d-trees)).
- A tree changed after the bundle step, such as by a development install
  of mtld3d, has to keep to that, or a native ARM64 program cannot load
  its module. Which tree such a program gets is compatdb's choice
  ([native ARM64 programs](compatdb.md#native-arm64-programs)).
- Metal's depth bias on a 16-bit depth buffer stores one step further in
  the direction of a constant bias than the fixed-point rule, two for a
  negative constant at a depth on a half step, and its slope term misses
  by up to a step. This reaches OpenGL through Zink, wined3d's Direct3D 8
  and DirectDraw, DXMT and Vulkan programs alike. Zink passes the D16 bias
  to Metal. Applying it in the fragment shader instead, as Zink does for
  emulated D24, is exact, but the shader then writes the depth, so every
  fragment of a biased draw is shaded; [`bench/zink.sh`](../bench/zink.sh)
  measures what that costs a shadow map pass on either format.
- In Direct3D 11 a `GatherCmp` from a mip that `SetResourceMinLOD` takes off
  returns 0. Direct3D compares the reference with 0 there.
- `ClearUnorderedAccessViewUint` of Direct3D 11 stores the lowest value of an
  SNORM format as the one above it, which is -1 as well, and a NaN of a float
  shorter than 32 bits without its payload. A copy of the texture shows the
  bits. An integer view would store them, but its usage flag costs every
  texture with unordered access its lossless compression.
- Metal drops the stores to textures and typed buffers of a fragment function
  that forces early tests on a target with more than one sample
  (FB26124360). In Direct3D 11 they arrive in `R32_UINT` and `R32_SINT`, and
  in every format where no depth or stencil test can fail and the shader's
  samples all stay. A shader with a loop that is not known to end loses all
  of them.

## Pinned inputs

A `*-src.ref` file names a branch, tag or commit of the component's
`*_REPO`; its `*_REF` overrides it ([paths](#paths)). Each script
resolves the ref itself when it runs (`src_ref_commit`). A run of
[`release.yml`](../.github/workflows/release.yml) resolves each fork's ref
once, in its step "Resolve the fork refs", and passes the commit as the
`*_REF` of the steps that key, build and bundle the dists, so a push to a
fork branch during the run changes nothing it builds or checks. Its
release notes still name the branch, with that commit.

| Input | Pinned in |
|-------|-----------|
| FEX | [`fex-src.ref`](../pins/fex-src.ref) |
| Mesa (KosmicKrisp) | [`mesa-src.ref`](../pins/mesa-src.ref) |
| DXMT | [`dxmt-src.ref`](../pins/dxmt-src.ref) |
| vkd3d-proton | [`vkd3d-proton-src.ref`](../pins/vkd3d-proton-src.ref); its submodules at the commits that ref records, with the patches in [`vkd3d-proton-patches`](../pins/vkd3d-proton-patches) on top |
| Mullion | [`mullion-src.ref`](../pins/mullion-src.ref); its submodules at the commits that ref records |
| mtld3d | [`redist.env`](../pins/redist.env): URL and SHA-256 of the release tarball |
| Icon font | [`redist.env`](../pins/redist.env): URL at a commit of its repository and SHA-256 |
| Wine Mono | [`redist.env`](../pins/redist.env): URL and SHA-256 of the release's tarball for ARM64 hosts and of its source tarball, at the version the Wine source's mscoree names ([Wine Mono](#wine-mono)) |
| LLVM for `winemetal.so` | [`redist.env`](../pins/redist.env): tag and commit |
| Vulkan loader and headers | [`redist.env`](../pins/redist.env): tag and commit of each, from one SDK release |
| Python modules of Mesa's build scripts, and the meson that builds Mesa and runs them | [`redist.env`](../pins/redist.env): pip requirements with exact versions |
| GStreamer, glib and FFmpeg | [`redist.env`](../pins/redist.env): the monorepo's tag and commit, and the branch and commit of GStreamer's meson port of FFmpeg, which `build-gstreamer.sh` puts in place of the monorepo's FFmpeg wrap; the other wraps pin their tarballs by checksum |
| Wine | Not pinned: whatever `WINE_SRC` has checked out. A CI build checks out the branch [`wine-src.ref`](../pins/wine-src.ref) names. The SDK and DXMT record the commit, and the bundle step refuses either when it is not the current one. All uncommitted states count as one (`-dirty`), so the bundle step cannot tell them apart: rebuild after changing uncommitted changes |
| Homebrew libraries | Not pinned ([Homebrew libraries and the floor](#homebrew-libraries-and-the-floor)); a CI build installs [`brew-formulae`](../pins/brew-formulae) at Homebrew's newest versions ([Homebrew formulae](maintenance.md#homebrew-formulae)) |
| llvm-mingw | A CI build: [`redist.env`](../pins/redist.env), version and SHA-256. A local build: `MINGW_DIR` |
| Rust toolchains | [`rust.env`](../pins/rust.env): the stable toolchain the workflows build, test and lint with, and the nightly whose rustfmt formats the code, in the workflows and through [`bin/fmt.sh`](../bin/fmt.sh) locally ([Rust toolchains](maintenance.md#rust-toolchains)). A local build: whatever toolchain rustup or `PATH` selects |
| Provisioning profile | [`signing/loader.provisionprofile`](../signing/loader.provisionprofile); replace it when it expires or the App ID changes |
| Sparkle, Mach9.app's updater | [`redist.env`](../pins/redist.env): version and SHA-256 of the release tarball |
| VK-GL-CTS, for the [deqp-vk suite](#deqp-vk-suite) | [`redist.env`](../pins/redist.env): tag and commit; the sources it builds on at the commits and checksums its `external/fetch_sources.py` pins |
| Vulkan validation layers, for the [bundle step](#what-the-bundle-step-checks) and the runner's [`--validation`](#validation-layers) | [`redist.env`](../pins/redist.env): tag and commit; the sources they build on at what the tag's `scripts/known_good.json` names |
| GFXReconstruct, for the [Vulkan capture](#vulkan-capture) | [`redist.env`](../pins/redist.env): tag and commit; its submodules at the commits the tag records; LZ4 1.10.0, Zstandard 1.5.7 and zlib 1.3.2 at the commits the tag's `cmake/FindLZ4.cmake`, `FindZSTD.cmake` and `FindZLIB.cmake` pin; [`gfxreconstruct-macos-exports.patch`](../pins/gfxreconstruct-macos-exports.patch) on top |
