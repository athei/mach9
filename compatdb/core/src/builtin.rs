//! The built-in rules, compiled into `compatdb.so`.
//!
//! This is static data the library owns, so it never travels through the
//! environment. Only the caller's rules are serialized into `WINE_COMPATDB`;
//! the library appends them to these, and every rule that matches a process
//! applies.
//!
//! Each rule for one program ([`programs`]) names an executable and pins its
//! version fingerprint, or names a Steam app id, so none of them can catch an
//! unrelated program that happens to share a file name. Only a rule for one
//! of Wine's own programs ([`WINE_PROGRAMS`]), which Wine builds without a
//! version resource, or for a game that has no company or product name in
//! its own ([`UNVERSIONED_GAMES`]), may name the executable alone. The
//! [`defaults`] name no executable and match every process on purpose: each
//! is a default that a built-in rule for one program, or any `WINE_COMPATDB`
//! rule that sets the same key, overrides. A rule for one program folds after
//! a `*` rule from `WINE_COMPATDB`, so its fix survives launch-wide settings;
//! a `WINE_COMPATDB` rule for that program changes it (see
//! [`Table::resolve`]).

use std::fmt;

#[cfg(doc)]
use crate::Table;
use crate::{
    Arch, Argument, D3d8, D3d9, DllOverride, Dxgi, EnvEntry, Exe, Fingerprint, Key, OpenGl, Rule,
    Setting,
};

/// The rules the bundle ships with: the [`defaults`] for every process, then
/// the rules for one program each ([`programs`]). [`Table::builtin`] is the
/// table of them.
#[must_use]
pub fn rules() -> Vec<Rule> {
    defaults().into_iter().chain(programs()).collect()
}

/// The rules that match every process, each turning on one behaviour that
/// differs from upstream Wine.
#[must_use]
pub fn defaults() -> Vec<Rule> {
    vec![
        dxgi_dxmt(),
        d3d9_mtld3d(),
        d3d8_mtld3d(),
        dpi_aware(),
        gcmouse(),
        emulate_modeset(),
        fex_reduced_x87_precision(),
        opengl_egl(),
        force_nx(),
        no_gecko(),
        native_d3dx_and_d3dcompiler(),
    ]
}

/// The executables of Wine's own programs that a rule may name without a
/// fingerprint, in lowercase.
///
/// Wine builds its programs without a version resource, so a rule for one
/// cannot pin one and names the executable alone; the copy in a prefix is
/// Wine's builtin. A launcher need not ask for a fingerprint on a rule for
/// one of them, such as `exe=rundll32.exe;dll_overrides=mscoree=`, which
/// keeps wineboot from registering mscoree, and with it from installing
/// Wine Mono's support package into a prefix. [`is_wine_program`] compares
/// a name against them.
pub const WINE_PROGRAMS: &[&str] = &["rundll32.exe"];

/// Whether `exe` is one of [`WINE_PROGRAMS`], compared
/// ASCII-case-insensitively as an `exe` matches.
#[must_use]
pub fn is_wine_program(exe: &str) -> bool {
    WINE_PROGRAMS
        .iter()
        .any(|program| program.eq_ignore_ascii_case(exe))
}

/// The executables of games that a built-in rule names without a fingerprint,
/// because they carry no company or product name. Each name has to be one that
/// no other program is likely to have.
pub const UNVERSIONED_GAMES: &[&str] = &["gta_sa.exe"];

/// Whether `exe` is one of [`UNVERSIONED_GAMES`], compared
/// ASCII-case-insensitively as an `exe` matches. A launcher need not ask for a
/// fingerprint on a rule for one of them.
#[must_use]
pub fn is_unversioned_game(exe: &str) -> bool {
    UNVERSIONED_GAMES
        .iter()
        .any(|game| game.eq_ignore_ascii_case(exe))
}

/// The rules for one program each, which beat the [`defaults`] for it.
#[must_use]
pub fn programs() -> Vec<Rule> {
    vec![
        social_club_helper(),
        steam_web_helper(),
        bitwarden_arm64(),
        webview2_arm64(),
        webview2_no_software_dcomp(),
        gta_san_andreas(),
        gta_iv(),
        gta_v_enhanced(),
        nostale(),
        age_of_empires_ii_hd(),
        dungeon_siege_2(),
        world_of_warcraft(),
        world_of_warcraft_x64(),
        half_life_2(),
        team_fortress_2(),
        superposition_launcher(),
        superposition_benchmark(),
    ]
    .into_iter()
    .chain(ea_app_no_overlay())
    .collect()
}

/// DXMT for D3D10, D3D11 and D3D12 in every process.
///
/// D3D10, D3D11 and D3D12 go through DXMT, which translates them to Metal
/// directly, instead of through wined3d, upstream Wine's implementation,
/// which draws through OpenGL or Vulkan and reaches a lower feature level and
/// frame rate on a Mac. D3D12 is vkd3d-proton in the same tree, which presents
/// through DXMT's dxgi.dll; the wined3d tree has no D3D12 at all. A rule for
/// one program with `dxgi = wined3d` gives it wined3d, and a `*` rule with it
/// gives wined3d to every process that no built-in rule for one program pins
/// to a tree.
#[must_use]
pub fn dxgi_dxmt() -> Rule {
    Rule {
        exe: Exe::Any,
        dxgi: Setting::Set(Dxgi::DxmtVkd3d),
        ..Rule::default()
    }
}

/// mtld3d for D3D9 in every process.
///
/// D3D9 goes through mtld3d, which translates it to Metal directly, instead
/// of through wined3d, for the same reason as [`dxgi_dxmt`]. A rule for one
/// program with `d3d9 = wined3d` gives it wined3d, and a `*` rule with it
/// gives every process wined3d.
#[must_use]
pub fn d3d9_mtld3d() -> Rule {
    Rule {
        exe: Exe::Any,
        d3d9: Setting::Set(D3d9::Mtld3d),
        ..Rule::default()
    }
}

/// mtld3d for D3D8 in every 32-bit process.
///
/// mtld3d's `d3d8.dll` runs on mtld3d's `d3d9.dll` and draws on Metal
/// directly, as [`d3d9_mtld3d`] does, instead of through wined3d on OpenGL. A
/// process whose D3D9 is wined3d still gets Wine's `d3d8.dll` (see
/// [`runtime::d3d8_tree`](crate::runtime::d3d8_tree)), so a rule that moves a
/// game's D3D9 to wined3d moves its D3D8 too. A rule for one program with
/// `d3d8 = wined3d` gives it Wine's D3D8 alone, and a `*` rule with it gives
/// every process Wine's. A 64-bit process gets no `d3d8` tree.
#[must_use]
pub fn d3d8_mtld3d() -> Rule {
    Rule {
        exe: Exe::Any,
        d3d8: Setting::Set(D3d8::Mtld3d),
        ..Rule::default()
    }
}

/// Every process is DPI-aware.
///
/// Programs under this Wine are treated as DPI-aware unless a rule says
/// otherwise. An unaware program on a scaled desktop gets its window and
/// mouse coordinates scaled while display modes are not, so a game that sizes
/// itself from the mode list draws and reads the pointer in two different
/// coordinate spaces.
#[must_use]
pub fn dpi_aware() -> Rule {
    Rule {
        exe: Exe::Any,
        dpi_aware: Setting::Set(true),
        ..Rule::default()
    }
}

/// Mouse movement from GameController in every process.
///
/// The Mac driver takes the mouse movement of raw input (`WM_INPUT`) and
/// DirectInput from GameController's `GCMouse`, which reports the device's
/// own counts. Otherwise that movement is the cursor's, which macOS has
/// already accelerated and, on a retina display, scaled, so mouselook in a
/// game that reads raw input or DirectInput turns further the faster the
/// hand moves. winemac.drv reads the value through ntdll when it reads its
/// settings, and without one keeps upstream Wine's behaviour, which also
/// takes the movement from GameController.
///
/// It matches every process, like the other [`defaults`]. A rule for one
/// game with `gcmouse = false` gives it the cursor's movement again: for a
/// game whose sensitivity was tuned to that, a mouse that GameController
/// reports twice, or a regression. A `*` rule with it does the same for every
/// process.
#[must_use]
pub fn gcmouse() -> Rule {
    Rule {
        exe: Exe::Any,
        gcmouse: Setting::Set(true),
        ..Rule::default()
    }
}

/// Virtual display mode changes in every process.
///
/// A fullscreen game sets its mode through `ChangeDisplaySettings`, as on
/// Windows, and Direct3D does so for a game that picks a fullscreen mode.
/// With the setting on, win32u leaves the display as it is, scales the
/// game's window onto it and maps the mouse into the mode, so the desktop
/// and the other windows keep their size. Upstream Wine's default is off:
/// the Mac driver sets the mode on the display and the whole desktop
/// switches resolution. win32u reads the value through ntdll after the
/// registry's `EmulateModeset`, and without one the registry decides.
///
/// It matches every process, like the other [`defaults`], the desktop's
/// `explorer.exe` included. A game that needs real mode changes, for
/// example one whose timing follows its presents and that needs the display
/// at the refresh rate it asks for, gets `emulate_modeset = false` in a `*`
/// rule of its launch; a rule for the game alone leaves the session's mode
/// list to the desktop ([`Rule::emulate_modeset`] says what that gives). A
/// `*` rule with `default` hands every process back to the registry.
#[must_use]
pub fn emulate_modeset() -> Rule {
    Rule {
        exe: Exe::Any,
        emulate_modeset: Setting::Set(true),
        ..Rule::default()
    }
}

/// FEX's reduced x87 precision in every process.
///
/// x86 code runs under FEX, which by default emulates x87 floating-point
/// code, which games built for 32-bit x86 use heavily, at its full 80-bit
/// precision, and such games run slowly that way. Its `X87ReducedPrecision`
/// option computes with 64-bit doubles instead, which is fast at some cost in
/// accuracy (FEX warns of possible rendering bugs). Our FEX still rounds to
/// single precision when the x87 precision control asks for 24 bits, as D3D9
/// sets it when it creates a device. FEX takes the option from
/// `FEX_X87REDUCEDPRECISION`, parsed as an integer (so "1", not "true"), and
/// reads it from the Windows environment block when its process init runs,
/// after this library has written its env there.
///
/// It matches every process, native ARM64 ones included. FEX is not loaded in
/// those, so the variable does nothing there, but a child they start inherits
/// it, and that child may be x86. A rule for one game with
/// `env=FEX_X87REDUCEDPRECISION=` removes it again, and the variable exported
/// where the process starts wins over it. A child that a program starts with
/// an environment block of its own gets the program's value in its block too
/// ([`Rule::env`]).
#[must_use]
pub fn fex_reduced_x87_precision() -> Rule {
    Rule {
        exe: Exe::Any,
        env: vec![EnvEntry::literal("FEX_X87REDUCEDPRECISION", "1")],
        ..Rule::default()
    }
}

/// Mesa's EGL for OpenGL in every process.
///
/// OpenGL goes through Mesa's EGL with Zink on KosmicKrisp, which reaches
/// OpenGL 4.6 and the compatibility profile, instead of Apple's OpenGL,
/// upstream Wine's, which stops at 4.1 core and 2.1 compatibility.
/// winemac.drv reads the `opengl` setting through ntdll when a process first
/// uses OpenGL, long after compatdb has handed it over; unset, it uses
/// Apple's OpenGL. With egl it does not fall back: where Zink has no GPU, as
/// on a Mac without a Metal 4 GPU, the process gets no OpenGL, and
/// `opengl = cgl` gives it Apple's.
///
/// It matches every process, like the other [`defaults`]. A rule for one
/// program with `opengl = cgl` gives that program Apple's OpenGL, and only
/// that program: the value is the process's own, so the programs it starts
/// keep this default. A `*` rule with it gives every process Apple's.
#[must_use]
pub fn opengl_egl() -> Rule {
    Rule {
        exe: Exe::Any,
        opengl: Setting::Set(OpenGl::Egl),
        ..Rule::default()
    }
}

/// No-execute stays on in every 32-bit process.
///
/// i386 code runs under FEX. Wine turns no-execute off for a 32-bit process
/// when its executable or a DLL it loads lacks the `NX_COMPAT` flag, as many
/// older games do, and FEX then has to retranslate code whenever writable
/// memory changes. With `force_nx`, our ntdll keeps no-execute permanently on
/// instead; it turns it on as soon as compatdb has handed the value over,
/// before any PE code runs. A 64-bit process always has no-execute on, so the
/// setting does nothing there.
///
/// A program that runs code from memory it did not make executable crashes
/// with it. That includes programs built with the ATL of Visual Studio 2003,
/// such as game configurators and launchers, whose window thunks live on the
/// heap: Windows emulates such thunks, but in a WoW64 process under FEX
/// neither Wine nor FEX does, so the first window message faults.
///
/// It matches every process, like the other [`defaults`]. A rule for one
/// program with `force_nx = false` gives that program Wine's behaviour
/// again, and only that program: the value is the process's own, so the
/// programs it starts keep this default. A `*` rule with it does that for
/// every process.
#[must_use]
pub fn force_nx() -> Rule {
    Rule {
        exe: Exe::Any,
        force_nx: Setting::Set(true),
        ..Rule::default()
    }
}

/// Keeps Wine from prompting to install Gecko, in every process.
///
/// mshtml prompts when a process first uses it, so the override disables it
/// in every process, not only the prompt. ntdll consults the overrides
/// compatdb adds before the registry `DllOverrides` keys, so an installed
/// Gecko selected there stays disabled too. A prefix that needs it adds a
/// later entry, such as `mshtml=b`, or hands it back to the registry with
/// `mshtml=default`, in a `*` rule or a rule for the program.
#[must_use]
pub fn no_gecko() -> Rule {
    Rule {
        exe: Exe::Any,
        dll_overrides: vec![DllOverride::literal("mshtml=")],
        ..Rule::default()
    }
}

/// Native, then builtin, for the D3DX and D3DCompiler DLLs in every process.
///
/// Wine's builtins of these DLLs are incomplete. Its d3dx9 returns
/// `E_NOTIMPL` from `ID3DXEffect::SetRawValue` for a vector with fewer than 4
/// columns, so Need for Speed: ProStreet, which sets its sun and ambient
/// colours that way, renders a black scene. Microsoft's copies, which a
/// game's DirectX redistributable installs into the prefix or the game ships
/// next to its executable, have what Wine's lack. Without an override Wine
/// never loads them: it loads a DLL whose version resource names Microsoft
/// as its company builtin first, wherever the file is.
///
/// The order is `n,b`, never `n`. Where no native copy exists, the prefix
/// holds Wine's placeholder DLL, and ntdll loads the builtin for a placeholder
/// under `n,b`; under `n` the DLL would fail to load. The entry names every
/// D3DX and D3DCompiler DLL Wine builds, since `WINEDLLOVERRIDES` has no
/// wildcards: `d3dx9_24` to `d3dx9_43`, `d3dx10_33` to `d3dx10_43`,
/// `d3dx11_42` and `d3dx11_43`, `d3dcompiler_33` to `d3dcompiler_43`,
/// `d3dcompiler_46` and `d3dcompiler_47`.
///
/// Steam's and the Social Club's web helpers ship `d3dcompiler_47` in their
/// own folders, so they load that copy native too.
///
/// It matches every process, like the other [`defaults`]. ntdll keeps the
/// last entry for a module, so a later entry for one of these DLLs, in a `*`
/// rule or a rule for the program, such as `d3dx9_43=b`, replaces this one
/// for that DLL. `d3dx9_43=default` hands it back to the registry and
/// `WINEDLLOVERRIDES`, as for [`no_gecko`]: otherwise this entry
/// wins over their entries for the same name.
#[must_use]
pub fn native_d3dx_and_d3dcompiler() -> Rule {
    let modules: Vec<String> = d3dx_and_d3dcompiler_modules().collect();
    Rule {
        exe: Exe::Any,
        dll_overrides: vec![DllOverride::literal(&format!("{}=n,b", modules.join(",")))],
        ..Rule::default()
    }
}

/// The D3DX and D3DCompiler DLLs Wine builds a builtin of, without `.dll`.
fn d3dx_and_d3dcompiler_modules() -> impl Iterator<Item = String> {
    let d3dx9 = (24..=43).map(|v| format!("d3dx9_{v}"));
    let d3dx10 = (33..=43).map(|v| format!("d3dx10_{v}"));
    let d3dx11 = (42..=43).map(|v| format!("d3dx11_{v}"));
    let d3dcompiler = (33..=43)
        .chain([46, 47])
        .map(|v| format!("d3dcompiler_{v}"));
    d3dx9.chain(d3dx10).chain(d3dx11).chain(d3dcompiler)
}

/// DXMT and no Metal HUD for the Rockstar Games Launcher's Social Club
/// helper.
///
/// The helper is the launcher's embedded browser (CEF). It is pinned to DXMT
/// to match Steam's CEF helper ([`steam_web_helper`]), which embeds the
/// browser the same way.
///
/// The Metal HUD is for games and is noise on the launcher UI. It is turned
/// off here and not on Launcher.exe because games started from the launcher
/// would inherit the variables. `metal_hud=false` removes the `MTL_HUD_`
/// variables, a launcher `*` rule's `metal_hud=true` included, so the
/// resolution reports the HUD off; the `env` entry `MTL_HUD_ENABLED=0` after
/// it then turns the HUD off explicitly rather than leaving the variable
/// unset.
#[must_use]
pub fn social_club_helper() -> Rule {
    Rule {
        exe: Exe::literal("SocialClubHelper.exe"),
        company: Some(Fingerprint::literal("Take-Two Interactive Software")),
        product: Some(Fingerprint::literal("Social Club UI")),
        dxgi: Setting::Set(Dxgi::DxmtVkd3d),
        metal_hud: Setting::Set(false),
        env: vec![EnvEntry::literal("MTL_HUD_ENABLED", "0")],
        ..Rule::default()
    }
}

/// DXMT and no Metal HUD for Steam's web helper.
///
/// The helper is Steam's embedded browser (CEF). Its GPU rendering goes
/// through DXMT, which the Steam client runs well on; the dxgi pin keeps it
/// there over the `*` rules, built-in or from `WINE_COMPATDB`, while a
/// `WINE_COMPATDB` rule for the helper that selects another tree moves it.
///
/// The Metal HUD is off, through `metal_hud=false` and the `env` entry
/// `MTL_HUD_ENABLED=0`, for the same reason and in the same way as on the
/// Social Club helper ([`social_club_helper`]); steam.exe, which starts the
/// games, has no rule.
#[must_use]
pub fn steam_web_helper() -> Rule {
    Rule {
        exe: Exe::literal("steamwebhelper.exe"),
        company: Some(Fingerprint::literal("Valve Corporation")),
        product: Some(Fingerprint::literal("Steam Client WebHelper")),
        dxgi: Setting::Set(Dxgi::DxmtVkd3d),
        metal_hud: Setting::Set(false),
        env: vec![EnvEntry::literal("MTL_HUD_ENABLED", "0")],
        ..Rule::default()
    }
}

/// No sandbox for the ARM64 build of the Bitwarden desktop app.
///
/// Chromium's sandbox, which Bitwarden has through Electron, patches on ARM64
/// the ntdll `Nt*` exports it intercepts only when each is a Windows syscall
/// stub, `svc #n; ret` followed by eight zero bytes
/// (`ServiceResolverThunk::IsFunctionAService`). Wine's aarch64 stubs call
/// its dispatcher instead, and a Windows-shaped stub cannot work on macOS,
/// where `svc` is a host syscall. Every sandboxed GPU process then
/// fails to start with `SBOX_ERROR_CANNOT_SETUP_INTERCEPTION_THUNK`, and the
/// browser process stops at a fatal-log breakpoint ("GPU process isn't
/// usable"). `--no-sandbox` turns the sandbox off.
///
/// The x64 build has the same name and version strings, and its sandbox
/// works: its ntdll exports have the Windows x64 stub layout. So the rule
/// pins `arch`, and the x64 build keeps its sandbox.
#[must_use]
pub fn bitwarden_arm64() -> Rule {
    Rule {
        exe: Exe::literal("Bitwarden.exe"),
        company: Some(Fingerprint::literal("Bitwarden Inc.")),
        product: Some(Fingerprint::literal("Bitwarden")),
        arch: Some(Arch::Aarch64),
        arguments: vec![Argument::literal("--no-sandbox")],
        ..Rule::default()
    }
}

/// No sandbox for the ARM64 build of Microsoft's WebView2 runtime.
///
/// The runtime is Chromium, and every program that embeds WebView2 starts
/// its `msedgewebview2.exe`. Its ARM64 build meets the sandbox check of
/// [`bitwarden_arm64`]: each sandboxed child process stops before it runs,
/// and after several the browser process stops at a breakpoint a few seconds
/// after start. `--no-sandbox` turns the sandbox off, as on Bitwarden.
///
/// The rule matches the `--type=crashpad-handler` child too, since a rule
/// cannot match a child by its command line, but compatdb appends nothing
/// to a crashpad handler ([`runtime::is_crashpad_handler`]): the handler
/// runs without a sandbox and exits at a switch it does not know.
///
/// A launcher could pass the switch only through
/// `WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS`, which reaches every WebView2
/// runtime it starts. The x64 runtime is the same program under the same
/// name, and Wine's x64 ntdll exports have the Windows stub layout its
/// sandbox checks for, so the rule pins `arch` and the x64 runtime keeps its
/// sandbox.
///
/// [`runtime::is_crashpad_handler`]: crate::runtime::is_crashpad_handler
#[must_use]
pub fn webview2_arm64() -> Rule {
    Rule {
        exe: Exe::literal("msedgewebview2.exe"),
        company: Some(Fingerprint::literal("Microsoft Corporation")),
        product: Some(Fingerprint::literal("Microsoft Edge WebView2")),
        arch: Some(Arch::Aarch64),
        arguments: vec![Argument::literal("--no-sandbox")],
        ..Rule::default()
    }
}

/// No software DirectComposition output in the WebView2 runtime.
///
/// When the GPU process composites in software, Edge's
/// `ForceSWDCompWhenDCompFallbackRequired` feature presents the frames
/// through a DirectComposition swap chain
/// (`viz::SoftwareOutputDeviceWinSwapChain`). Wine's `dcomp.dll` creates no
/// device, and the GPU process stops at a `CHECK` that accepts only
/// `E_ACCESSDENIED`; after six GPU processes the browser stops, and the
/// program's WebView2 control fails. With the feature off the GPU process
/// draws through GDI. Chromium's own switch `--disable-direct-composition`
/// does not reach this check.
///
/// The entry adds the feature to the `--disable-features` list the program
/// passes, rather than replacing it ([`Rule::arguments`]). Every process of
/// the runtime is `msedgewebview2.exe`, so in a child the entry adds the
/// feature to the list the browser passed on, or finds it there; the
/// crashpad handler gets nothing ([`runtime::is_crashpad_handler`]). The
/// check is in Chromium's shared compositor code, so the rule pins no
/// `arch`, and it stays apart from [`webview2_arm64`], which does.
///
/// [`runtime::is_crashpad_handler`]: crate::runtime::is_crashpad_handler
#[must_use]
pub fn webview2_no_software_dcomp() -> Rule {
    Rule {
        exe: Exe::literal("msedgewebview2.exe"),
        company: Some(Fingerprint::literal("Microsoft Corporation")),
        product: Some(Fingerprint::literal("Microsoft Edge WebView2")),
        arguments: vec![Argument::literal(
            "--disable-features=ForceSWDCompWhenDCompFallbackRequired",
        )],
        ..Rule::default()
    }
}

/// The executables of the EA app that load its 64-bit overlay,
/// `IGO64.dll`. Each is an x64 program whose version resource names
/// `Electronic Arts`, `EA` and its own file name.
pub const EA_OVERLAY_HOSTS: &[&str] = &[
    "EADesktop.exe",
    "EASteamLauncher.exe",
    "EAEgsLauncher.exe",
    "PolicyProxy64.exe",
];

/// No EA app overlay in the app's 64-bit processes, one rule for each of
/// [`EA_OVERLAY_HOSTS`].
///
/// The overlay, `IGO64.dll`, loads into these processes and injects itself
/// into each x64 game they start, through a thread in the game that
/// starts at `kernel32!LoadLibraryW`. It finds that address by reading
/// `kernel32.dll` from disk as a flat file, not as a mapped image, and adding
/// the export's RVA to the DLL's base in the game. Wine's 64-bit
/// `kernel32.dll` is ARM64X: the export directory in its file is that of
/// the ARM64 code, and an x64 process sees the ARM64EC one, which Wine
/// patches into the header when it maps the DLL. The thread starts at the
/// ARM64 code of `LoadLibraryW`, which the emulator runs as x86-64 code,
/// and the game stops with an access violation in `kernel32.dll`.
///
/// The `igo64=` override disables the DLL in these processes, so the
/// overlay never loads and never injects, and games start without it. A
/// 32-bit process cannot load `IGO64.dll`, and the 32-bit `kernel32.dll` is
/// a plain i386 DLL whose file and image agree, so the rules leave `IGO32.dll`
/// alone. A rule for one of these executables with `igo64=default` hands the
/// DLL back to the registry.
#[must_use]
pub fn ea_app_no_overlay() -> Vec<Rule> {
    EA_OVERLAY_HOSTS
        .iter()
        .map(|exe| Rule {
            exe: Exe::literal(exe),
            company: Some(Fingerprint::literal("Electronic Arts")),
            product: Some(Fingerprint::literal("EA")),
            original_filename: Some(Fingerprint::literal(exe)),
            dll_overrides: vec![DllOverride::literal("igo64=")],
            ..Rule::default()
        })
        .collect()
}

/// The video memory GTA IV assumes.
///
/// GTA IV (Complete Edition). The switch overrides the game's own
/// video-memory detection, which mis-reads the reported figure and falls back
/// to 512 MB; 2048 unlocks every quality tier while staying inside the 32-bit
/// address space. Nothing else is needed here: the D3D9 quirks this game
/// wants are backend behaviour, so they live in mtld3d's own built-in profile
/// for GTAIV.exe and apply whichever launcher started it.
#[must_use]
pub fn gta_iv() -> Rule {
    Rule {
        exe: Exe::literal("GTAIV.exe"),
        company: Some(Fingerprint::literal("Rockstar Games")),
        product: Some(Fingerprint::literal("Grand Theft Auto IV")),
        arguments: vec![Argument::literal("-availablevidmem 2048.0")],
        ..Rule::default()
    }
}

/// D3D12 on Mullion for GTA V Enhanced.
///
/// The game's D3D12 runs on Mullion, and D3D11 stays on DXMT, as by default.
/// In a reporter's runs of about 10 minutes each on an M3 Pro ([#336]), the
/// picture flickers ([#660]) and the process grows to 19.5 GB ([#659]) with
/// the default D3D12, vkd3d-proton on KosmicKrisp. On Mullion it did neither,
/// at 62 instead of 52 fps. The older `GTA5.exe` uses D3D11 and is not
/// matched.
///
/// The rule goes when Mullion is the default for D3D12 or both issues are
/// fixed. A rule for the program with `dxgi = dxmt-vkd3d` gives it
/// vkd3d-proton back.
///
/// [#336]: https://github.com/athei/mach9/issues/336
/// [#659]: https://github.com/athei/mach9/issues/659
/// [#660]: https://github.com/athei/mach9/issues/660
#[must_use]
pub fn gta_v_enhanced() -> Rule {
    Rule {
        exe: Exe::literal("GTA5_Enhanced.exe"),
        company: Some(Fingerprint::literal("Rockstar Games")),
        product: Some(Fingerprint::literal("Grand Theft Auto V")),
        original_filename: Some(Fingerprint::literal("GTA5_Enhanced.exe")),
        arch: Some(Arch::X86_64),
        dxgi: Setting::Set(Dxgi::DxmtMullion),
        ..Rule::default()
    }
}

/// The NosTale client is DPI-unaware.
///
/// NosTale rasterises its text with GDI into fixed-grid glyph atlases and
/// fixed-size UI boxes laid out for 96 DPI. Marked DPI-aware at 192 DPI
/// (retina), GDI hands it fonts twice as large, so wide glyphs overrun their
/// atlas slots (clipped "m" and "w") and text overflows its boxes. Left
/// DPI-unaware, Wine gives it 96 DPI fonts and scales its window, as Windows
/// does at 200%. The client's version resource names only the company, so
/// that is the whole fingerprint.
#[must_use]
pub fn nostale() -> Rule {
    Rule {
        exe: Exe::literal("NostaleClientX.exe"),
        company: Some(Fingerprint::literal("Entwell")),
        dpi_aware: Setting::Set(false),
        ..Rule::default()
    }
}

/// Age of Empires II HD is DPI-unaware.
///
/// Age of Empires II HD draws its UI at a fixed size in pixels. Marked
/// DPI-aware at 192 DPI (retina), it runs at the display's full resolution
/// and its UI comes out too small to use; left DPI-unaware, Wine scales its
/// window, as Windows does at 200%, and the UI has its intended size. Its
/// manifest does not declare DPI awareness, but the game looks up
/// `SetProcessDPIAware` and likely calls it at run time. The rule still wins:
/// win32u sets the process awareness from it when it initializes, and
/// refuses every later change. The fingerprint is the company alone: the
/// product name of the build this was checked with, `age2_x1`, is the
/// original game's, and newer Steam builds may have changed it.
#[must_use]
pub fn age_of_empires_ii_hd() -> Rule {
    Rule {
        exe: Exe::literal("AoK HD.exe"),
        company: Some(Fingerprint::literal("Microsoft Corporation")),
        dpi_aware: Setting::Set(false),
        ..Rule::default()
    }
}

/// No forced no-execute for Grand Theft Auto: San Andreas (2004).
///
/// Mods for this game run code in memory that is not executable, as CLEO's
/// autosave script does at the end of a mission. With [`force_nx`] the game
/// crashes there; the reporter played about 40 missions without a crash with
/// `force_nx = false`, Wine's behaviour. The executable is not marked as
/// compatible with no-execute.
///
/// It has no company or product name, so the rule names it alone
/// ([`UNVERSIONED_GAMES`]).
#[must_use]
pub fn gta_san_andreas() -> Rule {
    Rule {
        exe: Exe::literal("gta_sa.exe"),
        force_nx: Setting::Set(false),
        ..Rule::default()
    }
}

/// No forced no-execute for Dungeon Siege II.
///
/// Reported for the Steam build: with [`force_nx`], the game stops with an
/// unhandled page fault on execute access during loading and cutscenes. With
/// `force_nx = false`, Wine's behaviour, the reporter's crash is gone. Which
/// code faults is not known.
#[must_use]
pub fn dungeon_siege_2() -> Rule {
    Rule {
        exe: Exe::literal("DungeonSiege2.exe"),
        company: Some(Fingerprint::literal("Gas Powered Games")),
        product: Some(Fingerprint::literal("Gas Powered Games Dungeon Siege II")),
        force_nx: Setting::Set(false),
        ..Rule::default()
    }
}

/// The 4 GB address space for 32-bit World of Warcraft clients.
///
/// Every 32-bit WoW client with these version strings gets the 4 GB address
/// space. Under Wine the client shares its 2 GB with Wine itself and the
/// Direct3D layers, so it runs out long before it would on Windows. The
/// clients checked are 1.12.1 and 3.3.5a: both carry these three strings, and
/// their unpatched builds lack the large-address-aware flag. The matcher
/// cannot pin `FileVersion`, so other 32-bit clients with the same strings get
/// it too. Patched private-server clients, such as Turtle WoW's, already
/// have the flag and need no rule; a client that has it loses nothing. A
/// 64-bit client is not affected; the x64 one has a rule of its own,
/// [`world_of_warcraft_x64`].
#[must_use]
pub fn world_of_warcraft() -> Rule {
    Rule {
        exe: Exe::literal("WoW.exe"),
        company: Some(Fingerprint::literal("Blizzard Entertainment")),
        product: Some(Fingerprint::literal("World of Warcraft")),
        original_filename: Some(Fingerprint::literal("WoW.exe")),
        large_address_aware: Setting::Set(true),
        ..Rule::default()
    }
}

/// D3D12 on Mullion for the x64 World of Warcraft client.
///
/// The client's D3D12 runs on Mullion and its D3D11 on DXMT, as by default.
/// It was checked with these two and reaches its login screen with both.
///
/// Without an argument the client creates a D3D12 device, also when its
/// `Config.wtf` has `GxApi "D3D11"`, which `OctoWoW`'s launch helper writes
/// before every start. `-d3d11` makes it use D3D11.
///
/// The one client checked is the `OctoWoW` server's 1.60.1.70938. The
/// matcher cannot pin `FileVersion`, so every other x64 client with these
/// version strings gets Mullion's D3D12 as well. The 32-bit clients, 1.12.1
/// and 3.3.5a among them, have the same strings, so the rule pins `arch`.
///
/// A rule for the program with `dxgi = dxmt-vkd3d` gives it vkd3d-proton
/// back.
#[must_use]
pub fn world_of_warcraft_x64() -> Rule {
    Rule {
        exe: Exe::literal("WoW.exe"),
        company: Some(Fingerprint::literal("Blizzard Entertainment")),
        product: Some(Fingerprint::literal("World of Warcraft")),
        original_filename: Some(Fingerprint::literal("WoW.exe")),
        arch: Some(Arch::X86_64),
        dxgi: Setting::Set(Dxgi::DxmtMullion),
        ..Rule::default()
    }
}

/// No assert dialog when Half-Life 2 (Steam app 220) quits.
///
/// Valve's `~CThread` checks once, while server.dll unloads, that the
/// achievement-save thread has exited, and thread exit under Wine and FEX
/// loses that race, so tier0 shows "Illegal termination of worker thread";
/// with `-noassert`, tier0's `DoNewAssertDialog` returns without the dialog
/// ([source-1-games#7391]). The rule matches the app id because `hl2.exe`
/// has no version resource.
///
/// [source-1-games#7391]: https://github.com/ValveSoftware/source-1-games/issues/7391
#[must_use]
pub fn half_life_2() -> Rule {
    source_noassert("steam:220")
}

/// No assert dialog when Team Fortress 2 (Steam app 440) quits.
///
/// The same race as in [`half_life_2`], with TF2's file-writer thread
/// ([source-1-games#7391] reports it on Windows and Linux too). The rule
/// matches the app id because `tf.exe` and `tf_win64.exe` have no version
/// resource.
///
/// [source-1-games#7391]: https://github.com/ValveSoftware/source-1-games/issues/7391
#[must_use]
pub fn team_fortress_2() -> Rule {
    source_noassert("steam:440")
}

/// The rule that appends `-noassert` to the command line of the processes
/// with the Steam app id `app`, a `steam:<appid>` literal.
fn source_noassert(app: &str) -> Rule {
    Rule {
        exe: Exe::literal(app),
        arguments: vec![Argument::literal("-noassert")],
        ..Rule::default()
    }
}

/// AMD's vendor ID on DXMT for the launcher of Unigine Superposition.
///
/// The launcher lists the adapters of DXGI and skips each whose vendor is
/// not NVIDIA, AMD or Intel. DXMT reports Apple's vendor ID, `0x106B`, so
/// the list stays empty, and the launcher then writes through the first
/// entry of it without a check and stops with an access violation before
/// its window can be used. With `dxgi.customVendorId=1002` DXMT reports
/// AMD's.
///
/// The entry replaces a `DXMT_CONFIG` the launcher was started with, and one
/// from a caller's `*` rule: a frame cap set there is lost for the launcher
/// and the benchmark. A user's rule for `launcher.exe` with a `DXMT_CONFIG`
/// of its own replaces this whole value, so it has to repeat
/// `dxgi.customVendorId=1002`. A `dxmt.conf` in the working directory still
/// applies.
///
/// The benchmark, which the launcher starts, does not need the entry and has
/// a rule that takes it away again ([`superposition_benchmark`]). The
/// version resource has no original file name to pin.
#[must_use]
pub fn superposition_launcher() -> Rule {
    superposition("launcher.exe", "dxgi.customVendorId=1002")
}

/// No `DXMT_CONFIG` from its launcher for Unigine Superposition.
///
/// The benchmark would inherit the vendor ID that [`superposition_launcher`]
/// gives the launcher. Without the variable it gets the adapter every other
/// program gets. A `DXMT_CONFIG` exported where Wine starts, or set by a
/// caller's `*` rule, goes too; a `WINE_COMPATDB` rule for the program with
/// an `env` entry sets one.
///
/// `Superposition.exe` in the program's top directory has the same version
/// strings, so the rule matches it as well. It only starts the launcher.
#[must_use]
pub fn superposition_benchmark() -> Rule {
    superposition("superposition.exe", "")
}

/// The rule that sets `DXMT_CONFIG` to `config` for the executable `exe` of
/// Unigine Superposition, or removes it when `config` is empty.
fn superposition(exe: &str, config: &str) -> Rule {
    Rule {
        exe: Exe::literal(exe),
        company: Some(Fingerprint::literal("UNIGINE")),
        product: Some(Fingerprint::literal("UNIGINE Superposition Benchmark")),
        env: vec![EnvEntry::literal("DXMT_CONFIG", config)],
        ..Rule::default()
    }
}

/// A name a built-in rule had while each had one.
///
/// A launcher's settings written for those rules may still use one to
/// extend a rule or turn it off. The rules have no names any more, so such
/// a name reaches nothing; [`former`] gives what does the same now.
///
/// Its `Display` form says that, for example `"dxmt" was the name of a
/// built-in rule, and built-in rules can no longer be extended or turned off
/// by name`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Former {
    /// The name, in lowercase.
    name: &'static str,
    /// What the rule of that name did, and so what does it now.
    did: Did,
}

/// What a former built-in rule did.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Did {
    /// Set the scalar setting of this key in every process.
    Setting(Key),
    /// Anything else: what to do instead of extending it, if that differs
    /// from what to do instead of turning it off, and that.
    Other {
        /// The sentence that says what to do instead of extending the rule.
        extend: Option<&'static str>,
        /// The sentence that says what to do instead of turning it off.
        off: &'static str,
    },
}

/// What to do instead of extending a former built-in rule for one program.
const EXTEND_PROGRAM_RULE: &str = "Add an `exe` with a `company`, `product` or \
                                   `original_filename` to make it a rule for that program, or \
                                   remove it";

/// What to do instead of turning off a former built-in rule that sets
/// nothing any more.
const RULE_GONE: &str = "That rule no longer exists; remove this one";

/// What changes what a former built-in rule for one program set.
const PROGRAM_RULE: Did = Did::Other {
    extend: Some(EXTEND_PROGRAM_RULE),
    off: "To undo what it set, give the program's `exe` a rule that sets those keys to `default`",
};

/// What replaces a former built-in rule for one program that is gone from
/// [`programs`]: it sets nothing any more, so there is nothing to undo.
const REMOVED_PROGRAM_RULE: Did = Did::Other {
    extend: Some(EXTEND_PROGRAM_RULE),
    off: RULE_GONE,
};

/// The former names of the built-in rules.
const FORMER: &[Former] = &[
    Former {
        name: "dxmt",
        did: Did::Setting(Key::Dxgi),
    },
    Former {
        name: "mtld3d",
        did: Did::Setting(Key::D3d9),
    },
    Former {
        name: "dpi-aware",
        did: Did::Setting(Key::DpiAware),
    },
    Former {
        name: "force-nx",
        did: Did::Setting(Key::ForceNx),
    },
    Former {
        name: "gcmouse",
        did: Did::Setting(Key::Gcmouse),
    },
    Former {
        name: "opengl-egl",
        did: Did::Setting(Key::OpenGl),
    },
    Former {
        name: "no-mono-gecko",
        did: Did::Other {
            extend: Some(
                "Set `dll_overrides` in a rule for every process or for one program instead",
            ),
            off: "Set `dll_overrides` to `mshtml=default` in a rule for every process to take \
                  away the built-in override of Gecko; Mono has no built-in override",
        },
    },
    Former {
        name: "fex-x87-reduced-precision",
        did: Did::Other {
            extend: Some(
                "Set `FEX_X87REDUCEDPRECISION` in the `env` of a rule for every process or for \
                 one program instead",
            ),
            off: "For FEX's full x87 precision, start Wine with `FEX_X87REDUCEDPRECISION=0`, or \
                  remove the variable in the `env` of a rule for every process",
        },
    },
    Former {
        name: "vkd3d-proton-min-latency",
        did: Did::Other {
            extend: None,
            off: RULE_GONE,
        },
    },
    Former {
        name: "large-address-aware",
        did: Did::Other {
            extend: None,
            off: "The executable's large-address-aware flag now decides; set \
                  `large_address_aware` to `true` for 4 GB, in a rule for every process or for \
                  one program",
        },
    },
    Former {
        name: "rockstar-launcher",
        did: REMOVED_PROGRAM_RULE,
    },
    Former {
        name: "rockstar-social-club-ui",
        did: PROGRAM_RULE,
    },
    Former {
        name: "steam-web-helper",
        did: PROGRAM_RULE,
    },
    Former {
        name: "gta-iv",
        did: PROGRAM_RULE,
    },
    Former {
        name: "nostale",
        did: PROGRAM_RULE,
    },
    Former {
        name: "aoe2-hd",
        did: PROGRAM_RULE,
    },
];

/// The former built-in rule called `name`, compared
/// ASCII-case-insensitively as `compatdb.so` compared the names, or `None`
/// when no built-in rule had that name.
#[must_use]
pub fn former(name: &str) -> Option<Former> {
    FORMER
        .iter()
        .find(|former| former.name.eq_ignore_ascii_case(name))
        .copied()
}

/// Every former name of a built-in rule, in lowercase: the names for which
/// [`former`] gives a [`Former`].
pub fn former_names() -> impl Iterator<Item = &'static str> {
    FORMER.iter().map(|former| former.name)
}

impl Former {
    /// The name, in lowercase.
    #[must_use]
    pub const fn name(self) -> &'static str {
        self.name
    }

    /// What to do instead of extending the rule by its name, a sentence
    /// without the final period that a launcher can print after its own, for
    /// example ``Set `dxgi` in a rule for every process or for one program
    /// instead``.
    #[must_use]
    pub fn instead_of_extending(self) -> String {
        match self.did {
            Did::Setting(key) => {
                format!("Set `{key}` in a rule for every process or for one program instead")
            }
            Did::Other {
                extend: Some(extend),
                ..
            } => extend.to_owned(),
            Did::Other { extend: None, off } => off.to_owned(),
        }
    }

    /// What to do instead of turning the rule off by its name, a sentence
    /// like [`Former::instead_of_extending`].
    #[must_use]
    pub fn instead_of_turning_off(self) -> String {
        match self.did {
            Did::Setting(key) => format!(
                "Set `{key}` to `default` in a rule for every process to get upstream Wine's \
                 behaviour, except where a built-in rule for one program sets it"
            ),
            Did::Other { off, .. } => off.to_owned(),
        }
    }
}

impl fmt::Display for Former {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(
            f,
            "{:?} was the name of a built-in rule, and built-in rules can no longer be extended \
             or turned off by name",
            self.name
        )
    }
}

#[cfg(test)]
mod tests;
