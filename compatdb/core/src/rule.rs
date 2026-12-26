//! A rule: the processes it matches and the settings it applies to them.

use crate::{
    Arch, Argument, D3d8, D3d9, DebugChannel, DllOverride, Dxgi, EnvEntry, Exe, Fingerprint,
    OpenGl, Scalar, ScalarValue, Specificity, VersionInfo, Wined3d,
};
#[cfg(doc)]
use crate::{NVEXT_VARS, Origin, Resolution, Source, Table, builtin, metal_hud_env, nvext_env};

/// One rule of the table: what it matches, and the settings it applies to a
/// process that matches. A rule has no name; `exe` is its only required
/// matcher, and everything else is optional.
///
/// [`Rule::new`] makes one for an `exe`, and the `with_` methods add what it
/// matches on and sets. A rule is its content alone: where it comes from is
/// the [`Source`] the [`Table`] keeps beside it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Rule {
    /// The executable it matches.
    pub(crate) exe: Exe,
    /// Substring the image's version `CompanyName` must contain.
    pub(crate) company: Option<Fingerprint>,
    /// Substring the image's version `ProductName` must contain.
    pub(crate) product: Option<Fingerprint>,
    /// Substring the image's version `OriginalFilename` must contain.
    pub(crate) original_filename: Option<Fingerprint>,
    /// See [`Rule::arch`].
    pub(crate) arch: Option<Arch>,
    /// See [`Rule::dxgi`].
    pub(crate) dxgi: Setting<Dxgi>,
    /// See [`Rule::d3d9`].
    pub(crate) d3d9: Setting<D3d9>,
    /// See [`Rule::d3d8`].
    pub(crate) d3d8: Setting<D3d8>,
    /// See [`Rule::wined3d`].
    pub(crate) wined3d: Setting<Wined3d>,
    /// See [`Rule::opengl`].
    pub(crate) opengl: Setting<OpenGl>,
    /// See [`Rule::dpi_aware`].
    pub(crate) dpi_aware: Setting<bool>,
    /// See [`Rule::large_address_aware`].
    pub(crate) large_address_aware: Setting<bool>,
    /// See [`Rule::gcmouse`].
    pub(crate) gcmouse: Setting<bool>,
    /// See [`Rule::emulate_modeset`].
    pub(crate) emulate_modeset: Setting<bool>,
    /// See [`Rule::force_nx`].
    pub(crate) force_nx: Setting<bool>,
    /// See [`Rule::metal_hud`].
    pub(crate) metal_hud: Setting<bool>,
    /// See [`Rule::vulkan_capture`].
    pub(crate) vulkan_capture: Setting<bool>,
    /// See [`Rule::metal_capture`].
    pub(crate) metal_capture: Setting<bool>,
    /// See [`Rule::nvext`].
    pub(crate) nvext: Setting<bool>,
    /// See [`Rule::dll_overrides`].
    pub(crate) dll_overrides: Vec<DllOverride>,
    /// See [`Rule::arguments`].
    pub(crate) arguments: Vec<Argument>,
    /// See [`Rule::arguments_override`].
    pub(crate) arguments_override: Option<Vec<Argument>>,
    /// See [`Rule::debug_channels`].
    pub(crate) debug_channels: Vec<DebugChannel>,
    /// See [`Rule::env`].
    pub(crate) env: Vec<EnvEntry>,
}

/// The value of a scalar setting that resets it (see [`Setting::Reset`]),
/// and of a `dll_overrides` entry that removes the overrides of its modules.
///
/// Like every word of the format it is matched ASCII-case-insensitively and
/// written in lowercase.
pub const DEFAULT_VALUE: &str = "default";

/// What a rule says about a setting that holds one value.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub enum Setting<T> {
    /// Nothing: a rule folded earlier decides, and with none upstream Wine.
    #[default]
    Unset,
    /// This value, which beats that of every rule folded earlier.
    Set(T),
    /// `default`: from this rule on the setting is unset again, so upstream
    /// Wine decides unless a rule folded later sets it.
    Reset,
}

impl<T> Setting<T> {
    /// The value it sets, or `None` when it is unset or reset.
    #[must_use]
    pub fn value(self) -> Option<T> {
        match self {
            Self::Set(value) => Some(value),
            Self::Unset | Self::Reset => None,
        }
    }

    /// Whether it says nothing.
    #[must_use]
    pub const fn is_unset(&self) -> bool {
        matches!(self, Self::Unset)
    }

    /// The same setting with the value, if any, passed through `f`.
    #[must_use]
    pub fn map<U>(self, f: impl FnOnce(T) -> U) -> Setting<U> {
        match self {
            Self::Unset => Setting::Unset,
            Self::Set(value) => Setting::Set(f(value)),
            Self::Reset => Setting::Reset,
        }
    }
}

impl<T> From<T> for Setting<T> {
    /// The setting that sets `value`.
    fn from(value: T) -> Self {
        Self::Set(value)
    }
}

impl Default for Rule {
    /// The rule for every process that sets nothing, [`Rule::new`] of
    /// [`Exe::Any`].
    fn default() -> Self {
        Self::new(Exe::Any)
    }
}

impl Rule {
    /// The rule for the processes `exe` matches, with no fingerprint and no
    /// setting.
    #[must_use]
    pub const fn new(exe: Exe) -> Self {
        Self {
            exe,
            company: None,
            product: None,
            original_filename: None,
            arch: None,
            dxgi: Setting::Unset,
            d3d9: Setting::Unset,
            d3d8: Setting::Unset,
            wined3d: Setting::Unset,
            opengl: Setting::Unset,
            dpi_aware: Setting::Unset,
            large_address_aware: Setting::Unset,
            gcmouse: Setting::Unset,
            emulate_modeset: Setting::Unset,
            force_nx: Setting::Unset,
            metal_hud: Setting::Unset,
            vulkan_capture: Setting::Unset,
            metal_capture: Setting::Unset,
            nvext: Setting::Unset,
            dll_overrides: Vec::new(),
            arguments: Vec::new(),
            arguments_override: None,
            debug_channels: Vec::new(),
            env: Vec::new(),
        }
    }

    /// The rule that also pins `company` on the image's `CompanyName`.
    #[must_use]
    pub fn with_company(mut self, company: Fingerprint) -> Self {
        self.company = Some(company);
        self
    }

    /// The rule that also pins `product` on the image's `ProductName`.
    #[must_use]
    pub fn with_product(mut self, product: Fingerprint) -> Self {
        self.product = Some(product);
        self
    }

    /// The rule that also pins `original_filename` on the image's
    /// `OriginalFilename`.
    #[must_use]
    pub fn with_original_filename(mut self, original_filename: Fingerprint) -> Self {
        self.original_filename = Some(original_filename);
        self
    }

    /// The rule that also pins the program's architecture to `arch`.
    #[must_use]
    pub const fn with_arch(mut self, arch: Arch) -> Self {
        self.arch = Some(arch);
        self
    }

    /// The rule with `dxgi` for [`Rule::dxgi`].
    #[must_use]
    pub fn with_dxgi(mut self, dxgi: impl Into<Setting<Dxgi>>) -> Self {
        self.dxgi = dxgi.into();
        self
    }

    /// The rule with `d3d9` for [`Rule::d3d9`].
    #[must_use]
    pub fn with_d3d9(mut self, d3d9: impl Into<Setting<D3d9>>) -> Self {
        self.d3d9 = d3d9.into();
        self
    }

    /// The rule with `d3d8` for [`Rule::d3d8`].
    #[must_use]
    pub fn with_d3d8(mut self, d3d8: impl Into<Setting<D3d8>>) -> Self {
        self.d3d8 = d3d8.into();
        self
    }

    /// The rule with `wined3d` for [`Rule::wined3d`].
    #[must_use]
    pub fn with_wined3d(mut self, wined3d: impl Into<Setting<Wined3d>>) -> Self {
        self.wined3d = wined3d.into();
        self
    }

    /// The rule with `opengl` for [`Rule::opengl`].
    #[must_use]
    pub fn with_opengl(mut self, opengl: impl Into<Setting<OpenGl>>) -> Self {
        self.opengl = opengl.into();
        self
    }

    /// The rule with `aware` for [`Rule::dpi_aware`].
    #[must_use]
    pub fn with_dpi_aware(mut self, aware: impl Into<Setting<bool>>) -> Self {
        self.dpi_aware = aware.into();
        self
    }

    /// The rule with `laa` for [`Rule::large_address_aware`].
    #[must_use]
    pub fn with_large_address_aware(mut self, laa: impl Into<Setting<bool>>) -> Self {
        self.large_address_aware = laa.into();
        self
    }

    /// The rule with `on` for [`Rule::gcmouse`].
    #[must_use]
    pub fn with_gcmouse(mut self, on: impl Into<Setting<bool>>) -> Self {
        self.gcmouse = on.into();
        self
    }

    /// The rule with `on` for [`Rule::emulate_modeset`].
    #[must_use]
    pub fn with_emulate_modeset(mut self, on: impl Into<Setting<bool>>) -> Self {
        self.emulate_modeset = on.into();
        self
    }

    /// The rule with `on` for [`Rule::force_nx`].
    #[must_use]
    pub fn with_force_nx(mut self, on: impl Into<Setting<bool>>) -> Self {
        self.force_nx = on.into();
        self
    }

    /// The rule with `on` for [`Rule::metal_hud`].
    #[must_use]
    pub fn with_metal_hud(mut self, on: impl Into<Setting<bool>>) -> Self {
        self.metal_hud = on.into();
        self
    }

    /// The rule with `on` for [`Rule::metal_capture`].
    #[must_use]
    pub fn with_metal_capture(mut self, on: impl Into<Setting<bool>>) -> Self {
        self.metal_capture = on.into();
        self
    }

    /// The rule with `on` for [`Rule::vulkan_capture`].
    #[must_use]
    pub fn with_vulkan_capture(mut self, on: impl Into<Setting<bool>>) -> Self {
        self.vulkan_capture = on.into();
        self
    }

    /// The rule with `on` for [`Rule::nvext`].
    #[must_use]
    pub fn with_nvext(mut self, on: impl Into<Setting<bool>>) -> Self {
        self.nvext = on.into();
        self
    }

    /// The rule with `entry` after its other [`Rule::debug_channels`].
    #[must_use]
    pub fn with_debug_channel(mut self, entry: DebugChannel) -> Self {
        self.debug_channels.push(entry);
        self
    }

    /// The rule with `entry` after its other [`Rule::dll_overrides`].
    #[must_use]
    pub fn with_dll_override(mut self, entry: DllOverride) -> Self {
        self.dll_overrides.push(entry);
        self
    }

    /// The rule with `argument` after its other [`Rule::arguments`].
    #[must_use]
    pub fn with_argument(mut self, argument: Argument) -> Self {
        self.arguments.push(argument);
        self
    }

    /// The rule whose [`Rule::arguments_override`] is `arguments`, which
    /// may be empty to clear the arguments.
    #[must_use]
    pub fn with_arguments_override(
        mut self,
        arguments: impl IntoIterator<Item = Argument>,
    ) -> Self {
        self.arguments_override = Some(arguments.into_iter().collect());
        self
    }

    /// The rule with `entry` after its other [`Rule::env`] entries.
    #[must_use]
    pub fn with_env(mut self, entry: EnvEntry) -> Self {
        self.env.push(entry);
        self
    }

    /// The executable the rule matches.
    #[must_use]
    pub const fn exe(&self) -> &Exe {
        &self.exe
    }

    /// The substring the image's version `CompanyName` must contain, if the
    /// rule pins one.
    #[must_use]
    pub const fn company(&self) -> Option<&Fingerprint> {
        self.company.as_ref()
    }

    /// The substring the image's version `ProductName` must contain, if the
    /// rule pins one.
    #[must_use]
    pub const fn product(&self) -> Option<&Fingerprint> {
        self.product.as_ref()
    }

    /// The substring the image's version `OriginalFilename` must contain, if
    /// the rule pins one.
    #[must_use]
    pub const fn original_filename(&self) -> Option<&Fingerprint> {
        self.original_filename.as_ref()
    }

    /// The architecture the program must be built for, if the rule pins one:
    /// that of its main image, as [`Arch::of_process`] reads it, so an
    /// ARM64EC executable counts as [`Arch::X86_64`]. It tells apart the
    /// builds of a program that ships one per architecture with the same
    /// name and version resource. A process whose architecture is not known
    /// ([`VersionInfo::arch`] `None`, as in [`Table::preview`] without one)
    /// does not match.
    ///
    /// A `compatdb.so` that does not know the key ignores the field with a
    /// warning and applies the rule to every architecture. The built-in
    /// rules ship with the library that reads them, so only a launcher's
    /// rules sent to an older bundle meet that.
    #[must_use]
    pub const fn arch(&self) -> Option<Arch> {
        self.arch
    }

    /// The DXGI-family implementation to load, for D3D10, D3D10.1, D3D11
    /// and D3D12 (see [`Dxgi`]): `compatdb.so` prepends its trees
    /// ([`dxgi_trees`](crate::runtime::dxgi_trees)) to ntdll's builtin DLL
    /// search path when the process loads. [`Dxgi::DxmtVkd3d`] has D3D12
    /// through vkd3d-proton and [`Dxgi::DxmtMullion`] through Mullion, both
    /// for 64-bit processes only: a 32-bit process gets no `d3d12.dll` on any
    /// tree, and the same DXMT under both. Under [`Dxgi::Wined3d`]
    /// `d3d12.dll` does not load, so a game that only has D3D12 does not
    /// start.
    ///
    /// With no rule setting it, the process gets wined3d, as in upstream
    /// Wine. [`builtin::dxgi_dxmt`] sets it for every process.
    #[must_use]
    pub const fn dxgi(&self) -> Setting<Dxgi> {
        self.dxgi
    }

    /// The D3D9 implementation to load (see [`D3d9`]): `compatdb.so`
    /// prepends its tree, `lib/wine/d3d9/<name>`, to ntdll's builtin DLL
    /// search path when the process loads.
    ///
    /// With no rule setting it, the process gets wined3d, as in upstream
    /// Wine. [`builtin::d3d9_mtld3d`] sets it for every process.
    #[must_use]
    pub const fn d3d9(&self) -> Setting<D3d9> {
        self.d3d9
    }

    /// The D3D8 implementation a 32-bit process loads (see [`D3d8`]):
    /// `compatdb.so` prepends its tree, `lib/wine/d3d8/<name>`, to ntdll's
    /// builtin DLL search path when an i386 process loads, after the tree
    /// of [`Rule::d3d9`]. A 64-bit process gets no tree, since neither
    /// implementation has a 64-bit `d3d8.dll`; its log line says so.
    ///
    /// [`D3d8::Mtld3d`] runs on mtld3d's `d3d9.dll`, so it needs the
    /// process's D3D9 to be [`D3d9::Mtld3d`], from this rule or another.
    /// Where the D3D9 is wined3d, `compatdb.so` gives the process Wine's
    /// `d3d8.dll` instead and its log line says why (see
    /// [`runtime::d3d8_tree`](crate::runtime::d3d8_tree)).
    ///
    /// With no rule setting it, the process gets wined3d, as in upstream
    /// Wine. [`builtin::d3d8_mtld3d`] sets it for every process. `DirectDraw`
    /// stays on wined3d.
    #[must_use]
    pub const fn d3d8(&self) -> Setting<D3d8> {
        self.d3d8
    }

    /// The renderer of wined3d, for every wined3d user in the process (see
    /// [`Wined3d`]): the wined3d trees of [`Rule::dxgi`], [`Rule::d3d9`] and
    /// [`Rule::d3d8`], and `DirectDraw` share one wined3d, which reads its
    /// settings once. It chooses no tree.
    ///
    /// Set, `compatdb.so` names the renderer in `WINE_D3D_CONFIG`, after
    /// the rules' own `env` entries: the options a rule's `env` gives the
    /// variable are kept and its `renderer` is replaced (see
    /// [`Resolution::fold_derived_env`]), and a value the process was
    /// started with is replaced as by any `env` entry. wined3d reads the
    /// variable from the environment block, and it takes precedence over
    /// wined3d's registry settings.
    ///
    /// With no rule setting it, `compatdb.so` sets nothing: a
    /// `WINE_D3D_CONFIG` from a rule's `env` or inherited from the process
    /// that started this one applies as it is, and without one wined3d's
    /// registry settings or its default, OpenGL.
    #[must_use]
    pub const fn wined3d(&self) -> Setting<Wined3d> {
        self.wined3d
    }

    /// Which OpenGL the Mac driver gives the process (see [`OpenGl`]).
    /// winemac.drv reads the value through ntdll when the process first
    /// uses OpenGL. [`OpenGl::Egl`] does not fall back: where Zink has no
    /// GPU, as on a Mac without a Metal 4 GPU, the process gets no OpenGL.
    ///
    /// With no rule setting it, the Mac driver gives Apple's OpenGL, as
    /// upstream Wine does. [`builtin::opengl_egl`] sets it for every
    /// process. The value is the process's own: the programs it starts get
    /// the value of their own rules.
    #[must_use]
    pub const fn opengl(&self) -> Setting<OpenGl> {
        self.opengl
    }

    /// Whether the process is DPI-aware (`true`, system-aware) or unaware
    /// (`false`). win32u applies the value before the `AppCompatFlags`
    /// `Layers` registry value and the manifest, and the first setting
    /// wins, so the rule beats both. `true` also caps a program that asks
    /// for per-monitor awareness at system-aware.
    ///
    /// With no rule setting it, Wine decides: the registry value, then the
    /// manifest, and otherwise unaware. So `default` differs from `false`
    /// here. [`builtin::dpi_aware`] sets it for every process.
    #[must_use]
    pub const fn dpi_aware(&self) -> Setting<bool> {
        self.dpi_aware
    }

    /// Whether a 32-bit process gets the 4 GB address space whatever its
    /// executable's `IMAGE_FILE_LARGE_ADDRESS_AWARE` flag says. ntdll
    /// applies it after `compatdb.so` returns. `false` does not take the
    /// space away from an executable that has the flag; it only stops
    /// forcing it, so it is the same as unset. Has no effect on a 64-bit
    /// process.
    ///
    /// With no rule setting it, the executable's flag decides, as in
    /// upstream Wine.
    #[must_use]
    pub const fn large_address_aware(&self) -> Setting<bool> {
        self.large_address_aware
    }

    /// Whether the Mac driver takes the mouse movement of raw input
    /// (`WM_INPUT`) and `DirectInput` from GameController's `GCMouse`, in the
    /// device's own counts, instead of from the cursor's movement, which macOS
    /// accelerates and scales for retina. winemac.drv reads the value
    /// through ntdll when it reads its settings. Movement that a program posts,
    /// such as a remote desktop, is not in GameController's and comes from the
    /// cursor with either value.
    ///
    /// With no rule setting it, the Mac driver takes GameController's
    /// movement, as `true` does and upstream Wine too.
    /// [`builtin::gcmouse`] sets it for every process.
    #[must_use]
    pub const fn gcmouse(&self) -> Setting<bool> {
        self.gcmouse
    }

    /// Whether win32u keeps the display mode changes of the process virtual,
    /// what Wine's registry value `EmulateModeset` turns on. With `true`, a
    /// `ChangeDisplaySettings` leaves the display as it is: win32u scales the
    /// game's window onto it and maps the mouse into the mode. With `false`,
    /// the Mac driver sets the mode on the display, refresh rate included,
    /// and the desktop switches with it. win32u reads the value through
    /// ntdll after the registry's, once per process, and takes it instead.
    ///
    /// With no rule setting it, the registry's `EmulateModeset` decides, and
    /// without that value the display switches, as in upstream Wine.
    /// [`builtin::emulate_modeset`] sets it for every process. The value is
    /// the process's own: the programs it starts get their own rules' value.
    ///
    /// The display's mode list is the wineserver session's, built by the
    /// process that last refreshed it, the desktop's `explorer.exe` at
    /// session start and on each change of the Mac's display mode included.
    /// A process with `true` builds Wine's list of virtual modes, one with
    /// `false` the display's own. In a session whose desktop has `true`, a
    /// program with `false`:
    ///
    /// - sets a mode the display has on the display, and a reset sets the
    ///   desktop's mode back;
    /// - gets `DISP_CHANGE_BADMODE` for a size the display lacks, such as
    ///   `800x600` on a Mac laptop's built-in display, though it lists such
    ///   sizes until its own first mode change rebuilds the list;
    /// - leaves the display's list behind for the programs with `true` it
    ///   runs beside, until the desktop rebuilds it.
    ///
    /// So for one game, `emulate_modeset=false` in a rule for every process
    /// of its launch, in a session started for it, gives a session that
    /// lists only the display's modes.
    #[must_use]
    pub const fn emulate_modeset(&self) -> Setting<bool> {
        self.emulate_modeset
    }

    /// Whether no-execute stays permanently on in a 32-bit process, even when
    /// its executable or a DLL lacks the `NX_COMPAT` flag, for which Wine
    /// turns it off, and whether the process cannot turn it off. ntdll applies
    /// the value as soon as compatdb has handed it over, before any PE code
    /// runs. Has no effect on a 64-bit process, which always has no-execute
    /// on.
    ///
    /// `false` is the same as unset: Wine's behaviour. [`builtin::force_nx`]
    /// sets it for every process. Unlike an `env` entry, the value is the
    /// process's own: the processes it starts get their own rules' value.
    #[must_use]
    pub const fn force_nx(&self) -> Setting<bool> {
        self.force_nx
    }

    /// Whether the Metal performance HUD shows in the process. `compatdb.so`
    /// turns the value into the environment entries of [`metal_hud_env`],
    /// before this rule's own `env` entries (see
    /// [`Resolution::fold_derived_env`]), so an `env` entry for one of the
    /// variables wins: `true` sets the variables that show the HUD, `false`
    /// removes them. Like [`Rule::wined3d`] and unlike the other scalar
    /// settings it reaches the programs the process starts, which inherit
    /// the variables. With no rule setting it, the process keeps the
    /// variables it was started with.
    #[must_use]
    pub const fn metal_hud(&self) -> Setting<bool> {
        self.metal_hud
    }

    /// Whether `GFXReconstruct`'s capture layer, which the bundle carries,
    /// records the Vulkan calls of the process into a capture file that
    /// `gfxrecon-replay` replays without the game, Wine or FEX. What records
    /// is what goes through Wine's `vkQueuePresentKHR`: a game's own Vulkan,
    /// D3D12 on vkd3d-proton and wined3d's Vulkan renderer. D3D9, D3D10 and
    /// D3D11 on mtld3d and DXMT do not use Vulkan. OpenGL on Zink loads the
    /// layer through the same loader, but Zink presents without Wine's
    /// `vkQueuePresentKHR`, so no capture starts and no file is written.
    ///
    /// With `true`, `compatdb.so` makes the folder `captures` next to the
    /// executable and loads the layer through the bundled Vulkan loader
    /// with the settings of [`runtime::vulkan_capture_env`], which adds the
    /// layer to the layers the process has, behind them. The layer records
    /// nothing until the capture chord:
    ///
    /// - Ctrl+Shift+P, sampled once per present: P going down while Control
    ///   and Shift are held and Alt is not, as mtld3d samples it. On a Mac
    ///   keyboard that is Control, not Command, which Wine reports as Alt.
    ///   There is no focus check: the keys are the desktop's, so a press in
    ///   any Wine window of the session counts, the game's or another's.
    /// - A press records until three more `vkQueuePresentKHR` calls of the
    ///   process, on any queue and swapchain, so a game that presents two
    ///   swapchains one after the other records one and a half frames of
    ///   each. The layer counts frames the same way. The capture goes into a
    ///   file of its own,
    ///   `captures/<exe without .exe>-<pid>_trim_trigger_<time>.gfxr`, the
    ///   time the second the capture started in (see
    ///   [`runtime::vulkan_capture_file`]).
    /// - A press while a capture records, or in the second the last capture
    ///   started in or the second after it, starts nothing: the layer names
    ///   a capture after the second it starts in, at the end of the frame
    ///   after the press, so no capture takes the name of another.
    ///
    /// When the folder cannot be made or written to, `compatdb.so` logs an
    /// error and the process runs without the layer; nothing is written
    /// anywhere else. A program the process starts inherits the variables
    /// and loads the layer, but records nothing, and its log line says so.
    ///
    /// The layer sits under every Vulkan call of the process while the rule
    /// is on, whether or not it records, so the rule is for a capture
    /// session and not for every run. Only a rule that names one program may
    /// set it ([`Key::needs_program`](crate::Key::needs_program)). With no
    /// rule setting it, or `false`, the process gets no layer, as in
    /// upstream Wine.
    ///
    /// [`runtime::vulkan_capture_env`]: crate::runtime::vulkan_capture_env
    /// [`runtime::vulkan_capture_file`]: crate::runtime::vulkan_capture_file
    #[must_use]
    pub const fn vulkan_capture(&self) -> Setting<bool> {
        self.vulkan_capture
    }

    /// Whether the Metal backend of the process records Metal frame
    /// captures, `.gputrace` documents that Xcode opens: the encoders,
    /// barriers, draws and GPU time of each pass of a frame.
    ///
    /// With `true`, `compatdb.so` makes the folder `captures` next to the
    /// executable and gives the process the variables of
    /// [`runtime::metal_capture_env`]. Metal loads its capture layer only
    /// when `MTL_CAPTURE_ENABLED` is set at launch, and the layer then sits
    /// under every Metal call of the process, so the rule is for a capture
    /// session and not for every run. What records:
    ///
    /// - KosmicKrisp, under a game's own Vulkan and D3D12 on vkd3d-proton:
    ///   on the capture chord of [`Rule::vulkan_capture`], the next three
    ///   presents of the device whose present took the press (the driver
    ///   keeps the capture per device; presents of other devices do not
    ///   count), into `captures/<process name>-<pid>-<n>.gputrace`, `n`
    ///   counting its captures from 1 for the process. The process name is
    ///   what Wine gives `getprogname()`, the executable's file name as the
    ///   path it was started by spells it (`wine game` gives `game.exe`),
    ///   without a trailing `.exe`. The capture ends with the device when
    ///   the game destroys it first. Until it has ended, further presses
    ///   start nothing for either key, so in a game that presents from two
    ///   devices, a press taken by a device that then stops presenting keeps
    ///   the capture open until that device presents three times or is
    ///   destroyed.
    /// - DXMT, under D3D10 and D3D11: on the same chord, which it samples
    ///   itself once per frame, three of its frames, into
    ///   `captures/<exe without .exe>-<pid>-dxmt-<n>.gputrace`. It starts on
    ///   every press while no capture records, without the pause of two
    ///   seconds, which its numbered files do not need.
    /// - Mullion, under D3D12: on the same chord, three of its frames, into
    ///   `captures/<exe without .exe>_F.<frame>_<time>.gputrace`.
    /// - mtld3d records on the same chord with the capture of its own,
    ///   beside its log file.
    /// - OpenGL on Zink does not record: its presents do not go through
    ///   Wine's `vkQueuePresentKHR`.
    /// - KosmicKrisp's timestamp queries read 0 for the whole process:
    ///   Metal's capture does not take its counter heaps.
    ///
    /// Metal records one capture at a time in a process: in a process that
    /// uses two of these backends, a press records with the backend that
    /// starts first, and the other one's start fails.
    ///
    /// Both keys may be set for one process, and each records at its own
    /// level; one capture distorts the other's timing. When the folder cannot
    /// be made or written to, `compatdb.so` logs an error and sets nothing.
    /// A program the process starts inherits `MTL_CAPTURE_ENABLED` and
    /// `MESA_KK_GPU_CAPTURE`, so Metal's capture layer loads there too, but
    /// records nothing on the chord, and its log line says so.
    /// Only a rule that names one program may set it
    /// ([`Key::needs_program`](crate::Key::needs_program)). With no rule
    /// setting it, or `false`, the process gets no capture layer, as in
    /// upstream Wine.
    ///
    /// [`runtime::metal_capture_env`]: crate::runtime::metal_capture_env
    #[must_use]
    pub const fn metal_capture(&self) -> Setting<bool> {
        self.metal_capture
    }

    /// Whether DXMT turns on its NVIDIA extensions, and with them Mullion's,
    /// in the process, which give a game DLSS Super Resolution on `MetalFX`'s
    /// temporal upscaler. `compatdb.so` turns the value into the environment
    /// entries of [`nvext_env`], placed as those of [`Rule::metal_hud`]:
    /// `true` sets each of [`NVEXT_VARS`] to `1`, `false` removes each. With
    /// the variable, DXMT's 64-bit `dxgi.dll`, which both DXMT values of
    /// [`Rule::dxgi`] load:
    ///
    /// - reports NVIDIA's PCI vendor ID, `0x10DE`, for its adapter instead
    ///   of Apple's, `0x106B`, unless a DXMT config sets
    ///   `dxgi.customVendorId`. Every game in the process that reads the
    ///   adapter through that `dxgi.dll` sees it, a D3D12 game included, and
    ///   may take code paths for NVIDIA GPUs beyond DLSS;
    /// - writes the values NVIDIA's driver has under
    ///   `HKLM\SOFTWARE\NVIDIA Corporation\Global` and
    ///   `HKLM\SYSTEM\ControlSet001\Services\nvlddmkm`, among them
    ///   `NGXCore\FullPath`, `C:\Windows\System32`, where the DLSS SDK looks
    ///   for `nvngx.dll`. They stay in the prefix: a process without the
    ///   variable leaves them alone, and the `nvngx.dll` it finds there fails
    ///   to load;
    /// - lets `nvngx.dll` and `nvapi64.dll` start, Mullion's under
    ///   [`Dxgi::DxmtMullion`] and DXMT's otherwise. `nvngx.dll`
    ///   upscales with `MetalFX` on a GPU that has its temporal scaler;
    ///   `nvapi64.dll` answers NVAPI for an NVIDIA GPU. Without the variable
    ///   both fail to load (`ERROR_DLL_INIT_FAILED`), as on Windows without
    ///   NVIDIA's driver;
    /// - writes the driver values of an NVIDIA GPU into the display
    ///   adapters' keys under
    ///   `HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}`
    ///   when it loads: `DriverVersion` `35.0.15.6094`, the version Wine
    ///   gives an NVIDIA GPU, instead of Apple's `35.0.10.1000`, and
    ///   `ProviderName` `NVIDIA`, which Wine does not write. A game that
    ///   checks the driver against its minimum for NVIDIA reads them.
    ///
    /// Wine writes those keys again each time a process rebuilds its display
    /// devices, as the process does on its own activation and display mode
    /// changes. `compatdb.so` also hands the value to ntdll, so win32u
    /// writes the NVIDIA values then for `true` and Wine's for `false`,
    /// whatever the `dxgi` tree and the arch of the process. The keys are
    /// the prefix's: a process without the key reads the values of the last
    /// process that rebuilt them, and the desktop writes Wine's when it
    /// starts and when the Mac's display changes.
    ///
    /// The DLSS SDK checks the Authenticode signature of `nvngx.dll` before
    /// it loads it. The bundle signs the file of each tree with a key made
    /// for that build and deleted after it, and the build's certificate is
    /// a trusted root in every prefix and process, with or without this key.
    ///
    /// DXMT's `nvngx.dll` has only the `NVSDK_NGX_D3D11_` entry points, so
    /// under [`Dxgi::DxmtVkd3d`] DLSS is D3D11 only: D3D12 games run on
    /// vkd3d-proton. Mullion's has the `NVSDK_NGX_D3D12_` ones for its D3D12
    /// and the `NVSDK_NGX_D3D11_` ones for DXMT's D3D11. Neither tree has a
    /// 32-bit build of the two DLLs, and DXMT's 32-bit `dxgi.dll` ignores the
    /// variable, so in a 32-bit process only win32u's driver values follow the
    /// key. Under `dxgi=wined3d` too only the driver values follow the key.
    /// Like [`Rule::metal_hud`] it reaches the programs the process starts, which
    /// inherit the variable; the driver values win32u writes do not, as each
    /// process gets them from its own rules. With no rule setting it, the
    /// process keeps the variable it was started with, and without that the
    /// extensions are off, and win32u writes Wine's driver values; no
    /// built-in rule sets it.
    #[must_use]
    pub const fn nvext(&self) -> Setting<bool> {
        self.nvext
    }

    /// `WINEDEBUG` entries for the processes the rule names. Wine reads
    /// `WINEDEBUG` before `compatdb.so` loads, so the library only logs
    /// them; a launcher puts them into the variable it starts Wine with
    /// (see [`Table::winedebug`], which says which processes Wine gives
    /// them). Those of a rule for a Steam app id are only logged:
    /// `WINEDEBUG` has no scope for an app id, so they reach no process.
    #[must_use]
    pub fn debug_channels(&self) -> &[DebugChannel] {
        &self.debug_channels
    }

    /// `WINEDLLOVERRIDES` elements, which `compatdb.so` adds through ntdll's
    /// load-order hook. ntdll consults them before the registry
    /// `DllOverrides` keys, and one for a module replaces the
    /// `WINEDLLOVERRIDES` entry for it, so neither can undo them.
    ///
    /// An entry whose order is `default` sets no load order: it removes the
    /// entries that the rules folded before it gave its modules, so the
    /// registry and `WINEDLLOVERRIDES` decide for them again (see
    /// [`DllOverride::is_default`]). An entry's module names are split at
    /// `,`, spaces and tabs, as ntdll splits them, and match
    /// ASCII-case-insensitively, with or without `.dll`.
    ///
    /// With no entry, `WINEDLLOVERRIDES` and the registry decide, as in
    /// upstream Wine. [`builtin::no_gecko`] and
    /// [`builtin::native_d3dx_and_d3dcompiler`] add entries for every
    /// process.
    #[must_use]
    pub fn dll_overrides(&self) -> &[DllOverride] {
        &self.dll_overrides
    }

    /// Text appended to the command line when the process loads, each
    /// entry unless the command line the process started with already holds
    /// it: the entry's arguments occur there in a row, as whole arguments
    /// after the program name, compared case-sensitively
    /// ([`runtime::append_cmdline`] has the splitting). That leaves a
    /// Chromium `--type=` child that inherited its parent's switches alone.
    /// Entries that are not feature lists never hold each other back, so a
    /// value that repeats is appended each time. Entries go in before a `--`
    /// argument, which ends the switches, and at the end without one.
    ///
    /// Write a switch and its value as one entry (`+r_SSDO 0`): they are
    /// then held only together, while a value on its own is held whenever
    /// the command line has that value as an argument anywhere.
    ///
    /// An entry that is Chromium's `--disable-features=<names>` or
    /// `--enable-features=<names>` alone adds its names to the list the
    /// command line gives that switch, since Chromium reads only the last
    /// occurrence of a switch: it is held when the list has each feature,
    /// and otherwise appends the switch with the missing names ahead of the
    /// list, since Chromium keeps the first entry for a feature
    /// ([`runtime::FEATURE_LIST_SWITCHES`]). So the entry keeps the features
    /// the program itself disables, and those a parent passes to a child.
    ///
    /// A Chromium crashpad handler (`--type=crashpad-handler`) gets no entry
    /// ([`runtime::is_crashpad_handler`]).
    ///
    /// [`runtime::append_cmdline`]: crate::runtime::append_cmdline
    /// [`runtime::FEATURE_LIST_SWITCHES`]: crate::runtime::FEATURE_LIST_SWITCHES
    /// [`runtime::is_crashpad_handler`]: crate::runtime::is_crashpad_handler
    #[must_use]
    pub fn arguments(&self) -> &[Argument] {
        &self.arguments
    }

    /// When set, the arguments that replace the list the rules folded before
    /// this one accumulated (see [`Table::resolve`]); `Some` with no entries
    /// clears it. This rule's own [`Rule::arguments`] and those of the rules
    /// folded after it still append.
    ///
    /// In a rule for a Steam app id it is ignored, and `compatdb.so` logs
    /// that: such a rule folds after the built-in rules for a program and
    /// matches every program that holds the id, so it would take away the
    /// arguments they need ([`Resolution::arguments_override_ignored`]).
    #[must_use]
    pub fn arguments_override(&self) -> Option<&[Argument]> {
        self.arguments_override.as_deref()
    }

    /// Environment entries. The library sets them in the process's
    /// environment block and unix environment when it loads, before any PE
    /// code runs, and the programs the process starts inherit them. The
    /// entries of a built-in rule that matches every process
    /// (`exe` `*`, no fingerprint) are defaults: such an entry sets its
    /// variable only where the process does not have it, so a value the
    /// caller exported wins, an empty one included (see
    /// [`Origin::env_is_default`]). A value the process has only in its unix
    /// environment, as a child that a program started with an environment
    /// block of its own has it, goes into the block too, where FEX reads its
    /// options, unless it is empty
    /// ([`runtime::env_to_apply`](crate::runtime::env_to_apply)). So a
    /// default must not name a variable that Wine keeps out of the block it
    /// builds from the unix environment, or renames to `WINE_HOST_<name>`
    /// there (`is_ignored_env_var` and `is_special_env_var` in Wine's
    /// `dlls/ntdll/unix/env.c`): a value exported for the unix side would
    /// then go into the block of every process. Every other entry replaces
    /// the variable, or removes it when it has no value.
    #[must_use]
    pub fn env(&self) -> &[EnvEntry] {
        &self.env
    }

    /// Whether the rule sets nothing beyond its matchers: no scalar setting
    /// is set or reset and every list is empty, `arguments_override`
    /// included. Such a rule changes nothing in any process, so a launcher
    /// can leave it out of the table, for example the rule for every process
    /// that its launch-wide settings make when they set nothing.
    #[must_use]
    pub fn sets_nothing(&self) -> bool {
        Scalar::ALL
            .iter()
            .all(|&scalar| self.scalar(scalar).is_unset())
            && self.dll_overrides.is_empty()
            && self.arguments.is_empty()
            && self.arguments_override.is_none()
            && self.debug_channels.is_empty()
            && self.env.is_empty()
    }

    /// What this rule says about the scalar setting `scalar`.
    #[must_use]
    pub fn scalar(&self, scalar: Scalar) -> Setting<ScalarValue> {
        match scalar {
            Scalar::Dxgi => self.dxgi.map(ScalarValue::Dxgi),
            Scalar::D3d9 => self.d3d9.map(ScalarValue::D3d9),
            Scalar::D3d8 => self.d3d8.map(ScalarValue::D3d8),
            Scalar::Wined3d => self.wined3d.map(ScalarValue::Wined3d),
            Scalar::OpenGl => self.opengl.map(ScalarValue::OpenGl),
            Scalar::DpiAware => self.dpi_aware.map(ScalarValue::Bool),
            Scalar::LargeAddressAware => self.large_address_aware.map(ScalarValue::Bool),
            Scalar::Gcmouse => self.gcmouse.map(ScalarValue::Bool),
            Scalar::EmulateModeset => self.emulate_modeset.map(ScalarValue::Bool),
            Scalar::ForceNx => self.force_nx.map(ScalarValue::Bool),
            Scalar::MetalHud => self.metal_hud.map(ScalarValue::Bool),
            Scalar::VulkanCapture => self.vulkan_capture.map(ScalarValue::Bool),
            Scalar::MetalCapture => self.metal_capture.map(ScalarValue::Bool),
            Scalar::Nvext => self.nvext.map(ScalarValue::Bool),
        }
    }

    /// Make this rule say `setting` about the scalar setting `scalar`. A
    /// value of another setting leaves the rule as it is.
    pub(crate) fn put_scalar(&mut self, scalar: Scalar, setting: Setting<ScalarValue>) {
        /// Put `setting` into `slot`, its value taken out by `pick`, which
        /// gives `None` for a value of another setting.
        fn put<T>(
            slot: &mut Setting<T>,
            setting: Setting<ScalarValue>,
            pick: impl FnOnce(ScalarValue) -> Option<T>,
        ) {
            *slot = match setting {
                Setting::Unset => Setting::Unset,
                Setting::Reset => Setting::Reset,
                Setting::Set(value) => match pick(value) {
                    Some(value) => Setting::Set(value),
                    None => return,
                },
            };
        }
        let on = |value| match value {
            ScalarValue::Bool(on) => Some(on),
            _ => None,
        };
        match scalar {
            Scalar::Dxgi => put(&mut self.dxgi, setting, |value| match value {
                ScalarValue::Dxgi(dxgi) => Some(dxgi),
                _ => None,
            }),
            Scalar::D3d9 => put(&mut self.d3d9, setting, |value| match value {
                ScalarValue::D3d9(d3d9) => Some(d3d9),
                _ => None,
            }),
            Scalar::D3d8 => put(&mut self.d3d8, setting, |value| match value {
                ScalarValue::D3d8(d3d8) => Some(d3d8),
                _ => None,
            }),
            Scalar::Wined3d => put(&mut self.wined3d, setting, |value| match value {
                ScalarValue::Wined3d(wined3d) => Some(wined3d),
                _ => None,
            }),
            Scalar::OpenGl => put(&mut self.opengl, setting, |value| match value {
                ScalarValue::OpenGl(opengl) => Some(opengl),
                _ => None,
            }),
            Scalar::DpiAware => put(&mut self.dpi_aware, setting, on),
            Scalar::LargeAddressAware => put(&mut self.large_address_aware, setting, on),
            Scalar::Gcmouse => put(&mut self.gcmouse, setting, on),
            Scalar::EmulateModeset => put(&mut self.emulate_modeset, setting, on),
            Scalar::ForceNx => put(&mut self.force_nx, setting, on),
            Scalar::MetalHud => put(&mut self.metal_hud, setting, on),
            Scalar::VulkanCapture => put(&mut self.vulkan_capture, setting, on),
            Scalar::MetalCapture => put(&mut self.metal_capture, setting, on),
            Scalar::Nvext => put(&mut self.nvext, setting, on),
        }
    }

    /// Whether this rule applies to a process with the given image basename,
    /// version resource and architecture, and Steam app id, if it has one.
    /// `exe` matches the basename case-insensitively, every basename when it
    /// is [`Exe::Any`], or the app id when it is [`Exe::Steam`]; a
    /// fingerprint field, when present, is an additional case-insensitive
    /// substring constraint on the corresponding version string, and `arch`
    /// one on the architecture (so a rule with none of them matches on its
    /// `exe` alone).
    #[must_use]
    pub fn matches(&self, exe: &str, version: &VersionInfo, steam_app: Option<u32>) -> bool {
        let pin = |pin: Option<&Fingerprint>, actual: &str| pin.is_none_or(|p| p.matches(actual));
        self.exe.matches(exe, steam_app)
            && pin(self.company.as_ref(), &version.company)
            && pin(self.product.as_ref(), &version.product)
            && pin(self.original_filename.as_ref(), &version.original_filename)
            && self.arch.is_none_or(|arch| version.arch == Some(arch))
    }

    /// How specific this rule is: a wildcard rule (a launch-wide default),
    /// one naming an executable, each with or without a version
    /// fingerprint or an `arch`. [`Table::resolve`] folds a wildcard rule
    /// before one naming an executable whatever their source, and within each
    /// the built-in rules before the others, a rule without a fingerprint or
    /// `arch` before one with. A rule for a Steam app id ([`Exe::Steam`])
    /// counts as naming an executable.
    #[must_use]
    pub const fn specificity(&self) -> Specificity {
        let narrowed = self.is_fingerprinted() || self.arch.is_some();
        match (self.exe.is_any(), narrowed) {
            (true, false) => Specificity::Any,
            (true, true) => Specificity::AnyWithFingerprint,
            (false, false) => Specificity::Exe,
            (false, true) => Specificity::ExeWithFingerprint,
        }
    }

    /// Whether the rule pins a string of the version resource.
    const fn is_fingerprinted(&self) -> bool {
        self.company.is_some() || self.product.is_some() || self.original_filename.is_some()
    }

    /// Whether this rule matches on its executable's file name alone. Such a
    /// rule catches every program with that file name, which is worth a
    /// warning for all but the few basenames that are unique in practice. A
    /// rule for a Steam app id names no file, so this is `false` for one. An
    /// `arch` does not count: it does not tell programs of one name apart.
    #[must_use]
    pub const fn is_unfingerprinted(&self) -> bool {
        !self.exe.is_any() && !self.exe.is_steam_app() && !self.is_fingerprinted()
    }

    /// Whether two rules would match exactly the same processes, which can only
    /// be a mistake in a hand-written table. The `exe` and the fingerprint
    /// values compare ASCII-case-insensitively, as they match.
    #[must_use]
    pub fn matches_the_same_as(&self, other: &Self) -> bool {
        let same = |a: Option<&Fingerprint>, b: Option<&Fingerprint>| match (a, b) {
            (Some(a), Some(b)) => a.as_str().eq_ignore_ascii_case(b.as_str()),
            (None, None) => true,
            _ => false,
        };
        self.exe.as_str().eq_ignore_ascii_case(other.exe.as_str())
            && same(self.company.as_ref(), other.company.as_ref())
            && same(self.product.as_ref(), other.product.as_ref())
            && same(
                self.original_filename.as_ref(),
                other.original_filename.as_ref(),
            )
            && self.arch == other.arch
    }

    /// The matchers of this rule as the log prints them: the `exe`, then the
    /// `arch` it pins in brackets, as the log names the arch of a process,
    /// then the fingerprint values it pins in parentheses, for example
    /// `WoW.exe (Blizzard Entertainment, World of Warcraft, WoW.exe)` or
    /// `Bitwarden.exe [aarch64] (Bitwarden Inc., Bitwarden)`.
    #[must_use]
    pub fn matchers(&self) -> String {
        let mut text = self.exe.to_string();
        if let Some(arch) = self.arch {
            text.push_str(" [");
            text.push_str(arch.as_str());
            text.push(']');
        }
        let pins: Vec<&str> = [&self.company, &self.product, &self.original_filename]
            .into_iter()
            .filter_map(|pin| pin.as_ref().map(Fingerprint::as_str))
            .collect();
        if !pins.is_empty() {
            text.push_str(" (");
            text.push_str(&pins.join(", "));
            text.push(')');
        }
        text
    }
}

#[cfg(test)]
mod tests;
