# compatdb.so

- Built from two crates of the Cargo workspace at the repository root:
  `compatdb-core` ([`compatdb/core`](../compatdb/core)) holds the rules,
  their format, the built-in rules and the API a launcher uses;
  `compatdb` ([`compatdb/src`](../compatdb/src)) is the cdylib around it.
- The [rustdoc of `compatdb-core`][spec] is the spec of the rules and of
  every setting. This page covers what the library does in a process.
- Installed as `lib/wine/aarch64-unix/compatdb.so`, next to ntdll's unix
  half. Wine's ntdll dlopens `<ntdll_dir>/compatdb.so` in every process
  before any PE code runs, the slot CrossOver's own compat database uses.
- At load it reads the process's image name, version resource and Steam
  app id ([matching][matching]), takes the built-in rules
  (`Table::builtin`) and the caller's rules (`Table::parse_lenient`,
  `Table::parse_file_lenient`), resolves those that match and applies them
  through ntdll's hooks
  ([Wine-side contract](maintenance.md#wine-side-contract)).
- The caller's rules are the value of `WINE_COMPATDB`, then the rules of
  the file `WINE_COMPATDB_FILE` names, after the built-in rules
  ([format][format], [folding][folding],
  [launcher responsibilities][launcher],
  [`rules_file.rs`](../compatdb/src/rules_file.rs)). A launcher may send its
  own rules in the variable and point a stable file at the rules that
  change.

## Direct3D backends

| Family | APIs | Rule value | Tree |
|--------|------|------------|------|
| `dxgi` | D3D10, D3D11, and D3D12 in 64-bit processes | `dxmt-vkd3d` ([DXMT](internals.md#dxmt), D3D12 from [vkd3d-proton](internals.md#vkd3d-proton)) | `lib/wine/dxgi/dxmt/` |
| `dxgi` | D3D10, D3D10.1, D3D11 | `wined3d` | `lib/wine/dxgi/wined3d/` |
| `dxgi` | D3D10, D3D11, and D3D12 in 64-bit processes | `dxmt-mullion` (DXMT, D3D12 from [Mullion](internals.md#mullion)) | `lib/wine/d3d12/mullion/`, then `lib/wine/dxgi/dxmt/` |
| `d3d9` | D3D9 | `mtld3d` ([mtld3d](internals.md#mtld3d)) | `lib/wine/d3d9/mtld3d/` |
| `d3d9` | D3D9 | `wined3d` | `lib/wine/d3d9/wined3d/` |
| `d3d8` | D3D8, 32-bit only | `mtld3d` ([mtld3d](internals.md#mtld3d)) | `lib/wine/d3d8/mtld3d/` |
| `d3d8` | D3D8, 32-bit only | `wined3d` | `lib/wine/d3d8/wined3d/` |

- Which tree a process gets is [`Rule::dxgi`][dxgi], [`Rule::d3d9`][d3d9]
  and [`Rule::d3d8`][d3d8]. compatdb.so prepends the family's tree to
  the process's builtin search path, so a process sees one coherent set of
  modules.
- `dxmt-mullion` prepends two trees in a 64-bit process, Mullion's D3D12 in
  front of DXMT's tree. A 32-bit process gets DXMT's alone, without D3D12.
- `dxmt` is another name for `dxmt-vkd3d`. The log and the launcher print the
  latter. `mullion`, which selected Mullion for every API, is an error that
  names `dxmt-mullion`.
- The default directories hold only fake-module markers for these DLLs
  ([Direct3D trees](maintenance.md#direct3d-trees)), so a process gets
  Direct3D only through the tree compatdb.so prepends, and a process
  without compatdb.so has none.
- D3D10, D3D11 and D3D12 form one family because they create their device
  or swapchain through one `dxgi.dll`. DXMT's makes the swapchains of its own
  D3D11, of vkd3d-proton and of Mullion.
- Under `dxmt-mullion` a program can use D3D11 and D3D12 at once, but cannot
  share a texture or a fence between the two, and has no D3D11On12.
- A second D3D12 swapchain on a window that has one fails with
  `E_ACCESSDENIED` under `dxmt-mullion`, as on Windows, and works under
  `dxmt-vkd3d`. DXMT's D3D11 allows a second one under both and logs it
  ([#583](https://github.com/athei/mach9/issues/583)).
- `dxmt-mullion` is never the default. Two built-in rules set it for one
  program each, and a user's rule sets it for any other program, or for every
  process:
  - [`builtin::world_of_warcraft_x64`][wow-x64], for the x64 World of
    Warcraft client, which reaches its login screen with it. That client uses
    D3D12 unless it is started with `-d3d11`. Under D3D12 it starts with a
    low graphics preset; raise it in the game's settings.
  - [`builtin::gta_v_enhanced`][gta-v], for GTA V Enhanced, which flickers
    ([#660](https://github.com/athei/mach9/issues/660)) and keeps growing in
    memory ([#659](https://github.com/athei/mach9/issues/659)) on
    vkd3d-proton.
- A tree the bundle lacks is not replaced by another one: the process gets
  no Direct3D of that family, and its line in the log says that the tree is
  missing. Every bundle `bundle-wine.sh` makes has all of them.
- A game that can use both D3D12 and D3D11 and prefers D3D12 gets
  the tree's D3D12 instead of DXMT's D3D11, unless a [recipe][recipes] hides
  D3D12 from it. Under that rule `d3d12.dll` fails to load with error
  126; the smoke test checks that it does and that `dxgi.dll` still
  loads.
- DXMT's `dxgi.dll` reports Apple's vendor ID, `0x106B`. A program that
  accepts only NVIDIA, AMD and Intel finds no GPU on DXMT;
  `env=DXMT_CONFIG=dxgi.customVendorId=1002` in a rule for it makes DXMT
  report AMD's. The programs it starts inherit the variable.
  The built-in rule [`builtin::superposition_launcher`][superposition]
  does so for the launcher of Unigine Superposition, and a second one
  removes it from the benchmark the launcher starts.
- Only an i386 process gets a `d3d8` tree, after its `d3d9` tree: neither
  implementation has a 64-bit `d3d8.dll`. The built-in rule
  [`builtin::d3d8_mtld3d`][d3d8-mtld3d] gives every process mtld3d's.
- mtld3d's `d3d8.dll` runs on mtld3d's `d3d9.dll`. A process whose `d3d9`
  is wined3d gets the wined3d `d3d8` tree even under `d3d8=mtld3d`, and
  its `d3d8` line says why.
- DirectDraw stays on wined3d.

### DLSS and NVAPI

- DXMT and Mullion each have a 64-bit `nvngx.dll` (DLSS on MetalFX) and
  `nvapi64.dll`; under `dxmt-mullion` a process gets Mullion's. A rule turns
  them on with [`Rule::nvext`][nvext], which compatdb.so turns into
  `DXMT_ENABLE_NVEXT=1` in the process's environment, placed as the Metal
  HUD's variables. DXMT's `dxgi.dll` reads it and answers both DLLs, which
  fail to load without it.
- Under `dxmt-vkd3d` DLSS is D3D11 only: D3D12 games run on vkd3d-proton,
  which DXMT's `nvngx.dll` does not serve. Under `dxmt-mullion` Mullion's
  serves DXMT's D3D11 and its own D3D12.
- The variable also makes `dxgi.dll` report NVIDIA's vendor ID, `0x10DE`, to
  every caller in the process, instead of Apple's, so put the key on the game
  that uses DLSS, not on `*`.
- A game that checks the driver against its minimum for NVIDIA reads
  `DriverVersion` and `ProviderName` from the display adapter's key under
  `HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}`.
  With `nvext` they are `35.0.15.6094`, the version Wine gives an NVIDIA
  GPU, and `NVIDIA`; without it Wine writes Apple's `35.0.10.1000` and no
  `ProviderName`.
  - DXMT's 64-bit `dxgi.dll` writes them when it loads.
  - win32u writes the keys again each time the process rebuilds its display
    devices: on its activation and after its display mode changes. It takes
    the values from the rule, which compatdb.so hands to ntdll's
    `set_compat_nvext`, not from the variable, and does so for every
    `dxgi` tree and arch.
  - The keys are the prefix's. A process without the key reads the values
    of the last process that rebuilt them; the desktop writes Wine's when it
    starts and when the Mac's display changes.
- Unset, the process keeps the variable it was started with. No built-in
  rule sets it.
- `nvext=false` removes `DXMT_ENABLE_NVEXT`.
- An existing prefix gets the `system32` placeholders of the two DLLs from
  `wineboot -u`, as for any new name in a tree
  ([Direct3D trees](maintenance.md#direct3d-trees)).
- The DLSS SDK accepts only a signed `nvngx.dll`. The certificate the
  bundle signs both copies with is a trusted root in every prefix
  and process, with or without `nvext` ([internals](internals.md#dxmt)).
- The NVIDIA registry values a game with `nvext` writes stay in the prefix.
  A program without the key that finds them gets a `nvngx.dll` that fails
  to load.

### Native ARM64 programs

- A native ARM64 program gets the same trees as every program and loads
  the ARM64 half of their ARM64X modules. Whether it can load a Direct3D
  name at all depends on the name's marker
  ([limitations](internals.md#limitations)).
- `default_dxgi`, `default_d3d9`, `default_d3d8` and their `effective_`
  counterparts in the crate's [`runtime`][runtime] module decide the tree
  when no rule names one, and `d3d8_tree` the `d3d8` tree beside the
  `d3d9` one.
- A 64-bit process loads the Direct3D trees from `aarch64-windows`, as Wine
  on an arm64 host loads its builtins from there. An i386 process uses
  `i386-windows`.

## Profiler check-in

The hardened `wine.app` drops `DYLD_INSERT_LIBRARIES`, so a profiler gets a
process through the library instead. It registers a bootstrap service,
starts Wine with the service's name in `WINE_PROF_SERVICE`, and each
process sends that service one message with its task control port and image
name ([`prof.rs`](../compatdb/src/prof.rs) has the message).

- Without the variable, or with an empty one, the library makes no
  bootstrap call.
- Every process that inherits the variable checks in, Wine's own such as
  `services.exe` too, so a profiler receives until it has the one it wants.
  A message that waits in the queue of the service can outlive its process.
- The send has a timeout. A process that cannot check in logs why and runs
  unprofiled.
- The variable also turns on FEX's extended debug info, an `env` entry with
  the source `WINE_PROF_SERVICE`
  ([`Resolution::fold_profiler_env`][fold-profiler]). It goes into the
  environment block, where FEX reads its options. A value in the block and
  a rule's entry win, and a FEX without the option ignores the variable.
- A child usually inherits both variables with the block. A child started
  with a block of its own still has them in the unix environment, so it
  checks in, and the library puts the unix value of the FEX option into its
  block.
- The control port gives full control of the process, so a launch must not
  take the variable from where the launcher was started. A launcher clears
  it when it inherited it ([launcher responsibilities][launcher]). Setting
  it in Mach9.app's `[env]`, or a launcher's own equivalent, is the
  deliberate route, and it reaches Wine.

## Linger at exit

A launch from Finder or the Dock execs Wine in the process Launch Services
started, so the first Windows program runs in the app's main process. When
that program starts a game and exits, as a game's own launcher does, macOS
ends the app and terminates its other processes, wineserver and the game
included.

- The launcher sets `WINE_COMPATDB_APP_PID` to its own pid for such a launch
  ([`APP_PID_VAR`][app-pid]). The library turns the linger on in the
  process with that pid ([`runtime::linger_at_exit`][linger]) through
  ntdll's `set_compat_linger_at_exit`
  ([Wine-side contract](maintenance.md#wine-side-contract)). Every other
  process inherits the variable and has another pid.
- When that process exits while another user process runs, its Windows
  process ends as usual: its handle is signalled and its exit code set, so
  a program that waits for it goes on. Its unix process stays until no user
  process runs other than Wine's system processes and the desktop's
  `explorer.exe`, then exits with the same status.
- It closes the fds of its sockets and files before it waits, so a
  connection or a listening port of the program ends with the Windows
  process.
- A launch from a terminal sets no variable, and the process exits as in
  upstream Wine.
- Only a process that ends itself lingers. One that another process
  terminates exits at once, as in upstream Wine.
- While it stays, it keeps its memory, its Metal objects and its windows: a
  window the program left open stays on screen, and the app quits only when
  the game exits.
- The other user processes are those of the wineserver session, not of the
  app: a second Mach9 instance started in the same session stays until the
  first instance's processes have exited too.

## Display mode changes

The built-in `emulate_modeset` rule keeps the display mode changes of every
process virtual ([`Rule::emulate_modeset`][emulate-modeset]). compatdb.so
hands the value to ntdll's `set_compat_emulate_modeset`, and win32u takes it
over the registry's `EmulateModeset` when it starts in the process. The
launcher writes no `EmulateModeset` and removes the one earlier launchers
wrote before a session boots, so `emulate_modeset=default` gives upstream
Wine's off.

The mode list a program reads is the wineserver session's. The process that
last refreshed it built it: `explorer.exe` when the desktop starts and on
each change of the Mac's display mode, and a program after its own mode
change. Measured on a MacBook Pro's panel at 1728x1117 points, 120 Hz, in a
session whose desktop has the built-in `true`:

| Program's value | A mode the display has | A size the display lacks | Mode list it reads |
|-----------------|------------------------|--------------------------|--------------------|
| `true` | Virtual; the display keeps its mode | Virtual | Wine's virtual modes, or the display's after a program with `false` changed the mode |
| `false` | Set on the display; a reset sets the desktop's mode back | `DISP_CHANGE_BADMODE` | Wine's virtual modes until its first mode change, then the display's |

- A program with `false` follows a switch of the Mac's display mode in its
  current and registry mode, as in a session where every process has
  `false`.
- A launch that needs real mode changes sets `exe=*;emulate_modeset=false`
  (`emulate_modeset = false` at the top level of a game's config), so the
  desktop builds the display's list too.
- Mach9 restarts a running session whose desktop got another value, as it
  does for retina mode and DPI
  ([`session.rs`](../launcher/app/src/session.rs)). A Steam game runs in
  Steam's session: the first launch decides, and a later launch with
  another value restarts the session, Steam included.

## Logging and verification

The library writes to Wine's stderr, once in every process at load, a
block that is the whole configuration of the process. Every line starts
with `compatdb:`.

- Each setting gets a line with its value and its source. Where no rule
  set it, the line says `unset (upstream: ...)` with what upstream Wine
  does instead ([`Key::upstream`][upstream]), followed by
  `reset by <source>` when the last rule for it set it to `default`.
- A source is `built-in` for a built-in rule for every process,
  `built-in for <exe> [<arch>] (<fingerprint values>)` for a built-in rule
  for one program (the `[<arch>]` only when the rule pins one),
  `WINE_COMPATDB line <n>` for a rule from that variable,
  `WINE_COMPATDB_FILE line <n>` for a rule from the file that variable
  names and `WINE_PROF_SERVICE` for what a
  [profiler](#profiler-check-in) turns on. Each counts its own lines
  ([format][format]).

| Line | What it shows |
|------|---------------|
| `<exe> [<arch>]` | The image name, arch and version fingerprint. The arch is `x86_64 (arm64ec)` for an x86_64 program, `aarch64` for a native ARM64 one and `i386` for a wow64 one; a rule's `arch` takes only the word before the parenthesis, `x86_64` |
| `SteamAppId = <id>` | The Steam app id rules can match ([matching][matching]); only when the process has one |
| `WINE_COMPATDB_FILE = <path>` | The file that adds rules; only when the variable is set |
| `warning: WINE_COMPATDB_FILE not read: <reason>; ...` | The file cannot be used and adds no rules; `WINE_COMPATDB` and the built-in rules still apply |
| `warning: WINE_COMPATDB line <n>: ...`, `warning: WINE_COMPATDB_FILE line <n>: ...` | A field or line of the rules it ignored, in the variable or the file; a matcher field it cannot read drops the whole line ([parsing][parsing]) |
| `WINE_PROF_SERVICE = <name>: ...` | Whether the process [checked in](#profiler-check-in), or why it did not; only when the variable is set |
| `dxgi = <impl> (from <path>), <source>`, `d3d9 = ...`, `d3d8 = ...` | The trees it prepended; a family no rule chose gets `wined3d`. `dxgi = dxmt-mullion` names two paths, `(from <path> and <path>)`, in the order they are searched |
| `d3d8 = wined3d (from <path>), <source>: mtld3d needs d3d9 = mtld3d, ...` | The built-in rule or the caller's asked for mtld3d's D3D8, which the process's wined3d D3D9 cannot run |
| `d3d8 = <impl>, <source>: no tree, ...` | A 64-bit process, which gets no `d3d8` tree |
| `wined3d = ...` | The wined3d renderer a rule set, or the one a `WINE_D3D_CONFIG` from a rule's `env` or inherited asks for; unset, wined3d's registry settings or its default decide |
| `metal_hud = <value>, <source>` | The HUD setting; its variables are in the `env` lines |
| `nvext = <value>, <source>` | The NVIDIA extensions of DXMT and Mullion and the display adapters' driver values ([DLSS and NVAPI](#dlss-and-nvapi)); its `DXMT_ENABLE_NVEXT` is in the `env` lines |
| `nvext = <value>, <source>: ntdll lacks set_compat_nvext, ...` | The variable applies, but win32u writes Wine's driver values when the process rebuilds its display devices |
| `vulkan_capture = true, <source>: Ctrl+Shift+P records into <folder>` | The capture layer is loaded and the chord armed; its variables are in the `env` lines ([Vulkan capture](internals.md#vulkan-capture)) |
| `vulkan_capture = true, <source>: error: <reason>; no capture` | The folder cannot be made or written to, the layer is missing, or ntdll lacks a hook; the process runs without the layer |
| `vulkan_capture = unset ...; GFXRECON_CAPTURE_PROCESS_NAME=<name> inherited: ...` | The process inherited the capture variables from the program that started it: the layer loads and records nothing |
| `vulkan_capture, <source>: ignored, ...` | A rule for `*` or a Steam app id set it, which only a rule that names one program may |
| `metal_capture = ...` | The same lines for the Metal capture ([Metal capture](internals.md#metal-capture)); its inherited note names `MTL_CAPTURE_ENABLED` and `MESA_KK_GPU_CAPTURE` |
| `dll_overrides`, `arguments` | Each entry with its source; for an argument, whether it was appended or already present, or `skipped: Chromium crashpad handler` in a `--type=crashpad-handler` process. A `--disable-features=` or `--enable-features=` entry is appended as that switch with the entry's missing names ahead of the list the command line already gave it, and is already present when the list has each of them ([`Rule::arguments`][arguments]) |
| `debug_channels` | Each entry with its source; only logged. Wine gives an entry of a rule for `game.exe` to a process whose command line starts with a path that ends in the component `game.exe`, in any case, whatever its image name, so a program started as `wine game` misses it ([`Table::winedebug`][winedebug]) |
| `dll_overrides <module>=default, <source>: ...` | The overrides an entry with the order `default` removed, or that there was none |
| `arguments_override, <source>: dropped ...` | The arguments it dropped, each with its source |
| `arguments_override, <source>: ignored, ...` | The rule is for a Steam app id, where the override does not apply ([`Rule::arguments_override`][arguments-override]) |
| `dpi_aware`, `large_address_aware`, `gcmouse`, `emulate_modeset`, `force_nx`, `opengl` | The value; `large_address_aware` and `force_nx` note that they do nothing in a 64-bit process. Unset, `emulate_modeset` leaves it to the registry's `EmulateModeset` |
| `linger_at_exit = on, ...`, `linger_at_exit = off, ...` | Whether the process [lingers at exit](#linger-at-exit): `WINE_COMPATDB_APP_PID` unset, or the pid it names and whether that is this process |
| `env NAME=value, <source>: ...` | Whether the entry was set, removed, left alone because the process had the variable ([`Rule::env`][env]), and then whether the value of its unix environment went into its environment block, or replaced by a later entry, with the sources involved |
| `<setting> = <value>, <source>: ntdll lacks <hook>, ignored` | ntdll lacks the hook; the setting is ignored |

To confirm a tree took effect, look at the running process's mapped files,
for example `lsof -p <pid> | grep -i dxgi.dll`. A path under
`lib/wine/dxgi/<impl>/`, `lib/wine/d3d9/<impl>/` or `lib/wine/d3d8/<impl>/`
proves it, and for Mullion's `d3d12core.dll` one under
`lib/wine/d3d12/mullion/`.

[spec]: https://mach9.app/compatdb_core/
[format]: https://mach9.app/compatdb_core/#format
[parsing]: https://mach9.app/compatdb_core/#strict-and-lenient-parsing
[matching]: https://mach9.app/compatdb_core/#matching
[folding]: https://mach9.app/compatdb_core/#folding
[launcher]: https://mach9.app/compatdb_core/#launcher-responsibilities
[recipes]: https://mach9.app/compatdb_core/#recipes
[upstream]: https://mach9.app/compatdb_core/enum.Key.html#method.upstream
[runtime]: https://mach9.app/compatdb_core/runtime/index.html
[dxgi]: https://mach9.app/compatdb_core/struct.Rule.html#method.dxgi
[d3d9]: https://mach9.app/compatdb_core/struct.Rule.html#method.d3d9
[d3d8]: https://mach9.app/compatdb_core/struct.Rule.html#method.d3d8
[d3d8-mtld3d]: https://mach9.app/compatdb_core/builtin/fn.d3d8_mtld3d.html
[wow-x64]: https://mach9.app/compatdb_core/builtin/fn.world_of_warcraft_x64.html
[gta-v]: https://mach9.app/compatdb_core/builtin/fn.gta_v_enhanced.html
[superposition]: https://mach9.app/compatdb_core/builtin/fn.superposition_launcher.html
[env]: https://mach9.app/compatdb_core/struct.Rule.html#method.env
[nvext]: https://mach9.app/compatdb_core/struct.Rule.html#method.nvext
[emulate-modeset]: https://mach9.app/compatdb_core/struct.Rule.html#method.emulate_modeset
[arguments]: https://mach9.app/compatdb_core/struct.Rule.html#method.arguments
[arguments-override]: https://mach9.app/compatdb_core/struct.Rule.html#method.arguments_override
[fold-profiler]: https://mach9.app/compatdb_core/struct.Resolution.html#method.fold_profiler_env
[app-pid]: https://mach9.app/compatdb_core/constant.APP_PID_VAR.html
[linger]: https://mach9.app/compatdb_core/runtime/fn.linger_at_exit.html
[winedebug]: https://mach9.app/compatdb_core/struct.Table.html#method.winedebug
