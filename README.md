<p align="center">
  <img src="docs/images/mach9.png" width="128" alt="Mach9 icon">
</p>

<h1 align="center">Mach9</h1>

To play Windows games on your Apple silicon Mac, download Mach9.app from
[mach9.app](https://mach9.app).

A relocatable, signed Wine for games on Apple silicon Macs, made to be
embedded in a launcher. Direct3D 9 runs on
[mtld3d](docs/internals.md#mtld3d), its own Direct3D 9 implementation,
which draws straight on Metal. The launcher configures the engine
with rules that match processes, passed in the environment variable
`WINE_COMPATDB`, in a file `WINE_COMPATDB_FILE` names, or both, so each
game gets the Direct3D implementation
([backends](docs/compatdb.md#direct3d-backends)) and the settings it
needs. The API that writes the rules is [published][spec], so a launcher
generates them in code.

## Mach9.app

The easy way to play games on Mach9 today, until other launchers embed it.
It runs D3D9 games with mtld3d, and everything else in the engine is
included, so D3D10, D3D11 and D3D12 games run as well.

**[Download Mach9.app](https://github.com/athei/mach9/releases/latest/download/Mach9.dmg)**

- Runs the Windows version of Steam, so Steam games install and start
  from there.
- Wine is built in: nothing else to download, no Rosetta.
- Notarized, and updates itself.
- Pick and start games from its Dock menu.

Setup and use: [docs/app.md](docs/app.md).

The app's source, and what builds and releases it, is in
[`launcher/`](launcher) ([building](docs/building.md#mach9app)); the
engine does not depend on it. Each release of the engine is a release of
the app too.

## The engine

A launcher that wants one game's D3D9 on wined3d, for example, sets:

```bash
export WINE_COMPATDB='exe=game.exe;d3d9=wined3d'
```

`game.exe` then gets the wined3d D3D9 tree while every other process keeps
mtld3d; the [format][format] and the [recipes][recipes] show the rest.

- Wine is built for arm64 and runs without Rosetta.
  [FEX](docs/internals.md#fex) runs the x86 code of Windows programs.
- D3D9 runs on [mtld3d](docs/internals.md#mtld3d), a D3D9 on Metal, and
  x87 code runs fast because FEX's reduced x87 precision is on by default
  ([`builtin::fex_reduced_x87_precision`][x87]).
- D3D10 and D3D11 run on [DXMT](docs/internals.md#dxmt), D3D12 on
  [vkd3d-proton](docs/internals.md#vkd3d-proton). A rule with
  `dxgi=dxmt-mullion` gives a program D3D12 on
  [Mullion](docs/internals.md#mullion) instead, which translates it to Metal
  directly. D3D12 is 64-bit only. x64 programs run as ARM64EC: Wine and
  the graphics stack are ARM64X and run natively, and only the game's own
  code is emulated.
  Unlike upstream FEX, our FEX runs the x86_64 code of these programs
  without AFP: AFP needs a floating-point mode switch at every call
  between x86 and native code, and measurements showed that switch costs
  more than AFP saves ([FEX](docs/internals.md#fex)).

Other defaults that differ from Wine, besides the built-in rules
([`builtin::defaults`][defaults]):

- msync ([runtime](docs/internals.md#runtime))
- the hardware x86 memory ordering ([FEX](docs/internals.md#fex))
- the bundled Vulkan driver with its features always on
  ([Vulkan](docs/internals.md#vulkan))
- D3D12 frame latency handles released when the GPU is done
  ([vkd3d-proton](docs/internals.md#vkd3d-proton))

## Using it from a launcher

- Get a bundle from a `v*`
  [release](https://github.com/athei/mach9/releases)
  ([releases](docs/maintenance.md#releases)) or a local build
  ([building](docs/building.md)). Builds from before the app joined the
  releases are the `arm64-*` releases.
  - `wine-<tag>-macos-arm64.tar.xz` is the runtime to ship.
  - `wine-<tag>-macos-arm64-dev.tar.xz` adds the headers, the link
    libraries and Wine's tests, to build PE code against the bundle or to
    run the tests. It is not for shipping.
- The `wine/` tree holds `wine.app` and links into it, nothing else. The
  Wine tree lies in `wine.app/Contents/SharedSupport/wine`, and `bin`,
  `lib` and `share` at the root lead there
  ([bundle layout](docs/building.md#bundle-layout)).
- Copy the `wine/` tree into the app with its links, as `ditto` does.
- Start Wine through `bin/wine`, which lies outside `wine.app`, not
  through `wine.app/Contents/MacOS/wine`: a process started from inside
  `wine.app` leaves the launcher's launch record
  ([loader app](docs/internals.md#loader-app)).
- Sign the app without touching `wine.app`
  ([loader app](docs/internals.md#loader-app)).
- `wine.app` is signed and notarized as a whole, the ticket stapled to it.
  A file written into the tree breaks its seal. Wine still starts, since
  macOS checks each binary against its own signature, but `codesign
  --verify` on `wine.app` fails, and so does Gatekeeper's check of a
  quarantined copy.
- A tarball downloaded by a browser carries the quarantine attribute, and
  the first start of Wine from it asks once for confirmation to open it. A
  download without the attribute, by `curl` or a launcher's own updater,
  starts without asking.
- Keep `share/licenses/` in the copy: it has the licence texts of what the
  bundle ships and `SOURCES.md`, the source of each component under a GNU
  licence
  ([licences](docs/internals.md#licences)).
- The bundle carries no Steam bridge. ntdll redirects Valve's
  `steamclient` and overlay DLLs to `lsteamclient.dll` when that DLL
  loads, and the bundle's smoke test covers the redirect with stub DLLs
  only. A launcher that brings a port of Proton's lsteamclient keeps it
  outside `wine.app`, in a directory named by `WINEDLLPATH`:
  - the 64-bit PE half in `aarch64-windows/`, built as ARM64X, not in
    `x86_64-windows/`, and the 32-bit one in `i386-windows/`;
  - the unix half, an arm64 library, in `aarch64-unix/`;
  - a copy or placeholder of the 64-bit PE half in the prefix's
    `system32` and of the 32-bit one in its `syswow64`.

  A DLL override that disables `lsteamclient` turns the redirect off.
- Minimum macOS: [macOS floors](docs/maintenance.md#macos-floors).
- Prefixes after an upgrade:
  [upgrade checklist](docs/maintenance.md#upgrade-checklist).

## Per-program configuration

The rules in `WINE_COMPATDB` are written with the `compatdb-core` crate,
used at the same release as the bundle:

```toml
[dependencies]
compatdb-core = { git = "https://github.com/athei/mach9", tag = "<the bundle's v* tag>" }
```

- The [crate documentation][spec] is the spec; it has only a Rust API.
- A complete example: [Quick start][quick-start].
- What a launcher must do: [launcher responsibilities][launcher].
- Each process logs its configuration
  ([logging](docs/compatdb.md#logging-and-verification)).

## Environment variables

Variables the bundle reads besides `WINE_COMPATDB`:

| Variable | Explained in |
|----------|--------------|
| `WINE_COMPATDB_FILE` | [format][format], [launcher responsibilities][launcher] |
| `WINE_PROF_SERVICE` | [profiler check-in](docs/compatdb.md#profiler-check-in) |
| `WINE_COMPATDB_APP_PID` | [linger at exit](docs/compatdb.md#linger-at-exit), [launcher responsibilities][launcher] |
| `WINEMSYNC`, `WINENCPU` | [runtime](docs/internals.md#runtime) |
| `FEX_HARDWARE_TSO`, `FEX_HOSTFEATURES` | [FEX](docs/internals.md#fex) |
| `VK_DRIVER_FILES`, `VK_ICD_FILENAMES`, `VK_ADD_DRIVER_FILES`, `MESA_KK_EXPERIMENTAL` | [Vulkan](docs/internals.md#vulkan) |
| `GST_PLUGIN_SYSTEM_PATH_1_0`, `GST_REGISTRY_1_0`, each also without `_1_0` | [GStreamer](docs/internals.md#gstreamer) |
| `VKD3D_CONFIG`, `VKD3D_DEBUG` and vkd3d-proton's other variables | [upstream](https://github.com/HansKristian-Work/vkd3d-proton#readme) |
| `WINE_D3D_CONFIG` | [`Rule::wined3d`][wined3d] |

## Building

- [docs/building.md](docs/building.md): building the bundle locally.
- [docs/internals.md](docs/internals.md): how the build works.
- [docs/compatdb.md](docs/compatdb.md): how `compatdb.so` applies the
  rules.
- [docs/maintenance.md](docs/maintenance.md): maintaining the build.

[spec]: https://mach9.app/compatdb_core/
[format]: https://mach9.app/compatdb_core/#format
[recipes]: https://mach9.app/compatdb_core/#recipes
[quick-start]: https://mach9.app/compatdb_core/#quick-start
[launcher]: https://mach9.app/compatdb_core/#launcher-responsibilities
[defaults]: https://mach9.app/compatdb_core/builtin/fn.defaults.html
[x87]: https://mach9.app/compatdb_core/builtin/fn.fex_reduced_x87_precision.html
[wined3d]: https://mach9.app/compatdb_core/struct.Rule.html#method.wined3d
