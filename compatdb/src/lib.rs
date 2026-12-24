//! `compatdb.so`: the per-process settings library wine's ntdll dlopens from
//! `<ntdll_dir>/compatdb.so` in every process (the slot `CrossOver` hack 24067
//! provides), before any PE code runs. Its only entry point is a Mach-O
//! initializer.
//!
//! It is built for a native arm64 Wine, which runs x86 programs under
//! emulation and native ARM64 ones.
//!
//! It takes the built-in rules of [`compatdb_core::builtin`], which are
//! compiled in, appends the ones passed in
//! [`ENV_VAR`](compatdb_core::ENV_VAR), then those of the file
//! [`FILE_ENV_VAR`](compatdb_core::FILE_ENV_VAR) names, resolves the rules
//! that match this process and applies them: the DXGI, D3D9 and D3D8 trees,
//! the wined3d renderer, DLL load-order overrides, the DPI awareness, large
//! address awareness, whether the Mac driver reads raw mouse input from
//! GameController, the Metal HUD, and command-line/environment rewrites. It
//! logs a rule's `WINEDEBUG` channels, which Wine has read already. The
//! process that is the macOS app, the one
//! [`APP_PID_VAR`](compatdb_core::APP_PID_VAR) names, lingers at exit. All the
//! decision logic lives in [`compatdb_core`]; this crate only moves bytes in
//! and out of the running process, so its `unsafe` is confined to a thin
//! shell over ntdll and, for the check-in with a profiler that asks for the
//! process (`prof`), Mach.
#![deny(
    clippy::unwrap_used,
    clippy::expect_used,
    clippy::panic,
    clippy::indexing_slicing
)]
#![forbid(clippy::undocumented_unsafe_blocks)]

mod apply;
mod capture;
mod log;
mod ntdll;
mod prof;
mod rules_file;
mod version;

use std::{
    ffi::{CStr, CString},
    fmt::{Display, Write as _},
};

use compatdb_core::{
    APP_PID_VAR, ArgumentsDropped, D3d8, D3d9, DllOverrideReset, EnvEntry, EnvStep, Key, Origin,
    Resolution, Scalar, Table, VersionInfo, Wined3d,
    runtime::{
        Arch, STEAM_APP_VAR, append_cmdline_each, basename_of, d3d8_tree, dxgi_trees,
        effective_d3d8, effective_d3d9, effective_dxgi, env_to_apply, env_value,
        is_crashpad_handler, steam_app, wined3d_renderer_in,
    },
};

use crate::ntdll::{Ntdll, Peb, Peb32, ProcessParameters, ProcessParameters32, TEB_PEB_OFFSET};

/// The Mach-O initializer, run from ntdll's `dlopen` in every wine process.
#[used]
#[unsafe(link_section = "__DATA,__mod_init_func")]
static INIT: extern "C" fn() = run;

/// The built-in rules followed by the caller's rules, plus the lines for the
/// log: the file named, if one is, and what could not be read.
fn load_table() -> (Table, Vec<String>) {
    // The built-in rules are compiled in; only the caller's rules travel in
    // the environment and a file it names (absent unless something set
    // them). They come after the built-in ones, so within a tier they fold
    // later, and the file's come after those of the environment.
    let variables = rules_file::Variables::read_with(read_env);
    rules_file::gather(variables, rules_file::read).into_table()
}

extern "C" fn run() {
    // The library always loads, in every wine process, whether or not the env
    // var is set: the default dirs ship no real Direct3D at all, so both
    // implementations are chosen here (per arch, or per the database) and
    // their trees prepended. It always logs one line per process so a miss is
    // as visible as a hit.
    let Some(nt) = Ntdll::resolve() else {
        log::line("required ntdll symbols missing, doing nothing");
        return;
    };
    let (table, lines) = load_table();
    let service = prof::service();
    let Some(process) = Process::current(&nt) else {
        log_lines(&lines);
        // A profiler still gets a process that cannot name itself.
        prof::check_in(service.as_deref(), "");
        return;
    };
    let mut resolution = process.resolve(&table);
    let arch = arch_name(process.arch);
    log::line(&format!(
        "{} [{arch}]{}",
        process.exe,
        fingerprint(&process.version)
    ));
    if let Some(app) = process.steam_app() {
        log::line(&steam_app_line(app));
    }
    // The file named, if one is, and what could not be read go in the block
    // of the process, next to the configuration they leave.
    log_lines(&lines);
    prof::check_in(service.as_deref(), &process.exe);

    apply_trees(&nt, process.arch, &resolution);
    // One renderer for every wined3d user in the process, whichever tree or
    // API brought wined3d in. A renderer a rule sets travels as an env
    // entry, applied with the rest below, whose line shows it. Without one,
    // the log names the renderer the WINE_D3D_CONFIG the process ends up
    // with asks for: a rule's env, or else the one it inherited. The Metal
    // HUD setting and DXMT's NVIDIA extensions travel as env entries the
    // same way, and so does what a profiler needs.
    resolution.fold_derived_env();
    prof::fold_env(service.as_deref(), &mut resolution, &process.env);
    let wined3d = resolution.wined3d();
    let config = match resolution.d3d_config() {
        Some(value) => Some((value.to_owned(), resolution.d3d_config_origin())),
        None => env_value(&process.env, Wined3d::CONFIG_VAR).map(|v| (v, None)),
    };
    log::line(&wined3d_line(
        wined3d,
        &scalar_source(&resolution, Scalar::Wined3d),
        resolution.scalar(Scalar::Wined3d).reset_by.as_ref(),
        config.as_ref().map(|(value, rule)| (value.as_str(), *rule)),
    ));
    log::line(&switch_line(&resolution, Scalar::MetalHud));
    apply::nvext(&nt, &resolution);
    // The capture layer's variables go in with the env entries below.
    capture::apply(&nt, &process, &mut resolution);

    log::line(&list_line(
        Key::DllOverrides,
        &resolution.dll_overrides,
        &resolution.dll_overrides_from,
        Applied::Always,
    ));
    for reset in &resolution.dll_overrides_reset {
        log::line(&dll_reset_line(reset));
    }
    apply::dll_overrides(&nt, &resolution.dll_overrides);
    apply_hooks(&nt, &process, &resolution);
    apply::linger_at_exit(&nt, read_env(APP_PID_VAR).as_deref(), std::process::id());
    let (cmd, appended) = append_cmdline_each(&process.cmdline, &resolution.arguments);
    let applied = if is_crashpad_handler(&process.cmdline) {
        Applied::Skipped("Chromium crashpad handler")
    } else {
        Applied::Each(&appended)
    };
    log::line(&list_line(
        Key::Arguments,
        &resolution.arguments,
        &resolution.arguments_from,
        applied,
    ));
    for dropped in &resolution.arguments_dropped {
        log::line(&dropped_line(dropped));
    }
    for by in &resolution.arguments_override_ignored {
        log::line(&override_ignored_line(by));
    }
    log::line(&debug_channels_line(&resolution));
    // A default env entry leaves a variable the process already has alone,
    // whether it is in the environment block or only in the unix
    // environment, which a unix-side reader reads. A value only the unix
    // environment has goes into the block as well (env_to_apply).
    let unix = |name: &str| std::env::var(name).ok();
    let has = |name: &str| env_value(&process.env, name).or_else(|| unix(name));
    let steps = resolution.env_steps(|name| has(name).is_some());
    if steps.is_empty() {
        log::line(&unset_line(Key::Env));
    }
    for step in &steps {
        let name = step.entry.name().as_str();
        let in_block = env_value(&process.env, name).is_some();
        log::line(&env_line(step, has(name).as_deref(), in_block));
    }
    let env: Vec<EnvEntry> = env_to_apply(&steps, &process.env, unix);
    // The env goes into both the environment block, for the PE side and
    // what reads it at process init (FEX, wined3d), and the unix
    // environment, for unix-side readers (winemetal, mtld3d, Metal,
    // KosmicKrisp).
    apply::rewrite_params(&nt, &process, cmd.as_deref(), &env);
    apply::unix_env(&env);
}

/// Prepend the Direct3D trees of a process of `arch`, each with its log line.
///
/// Every process gets the trees of one implementation of each family
/// prepended: a rule's choice, which for most is a built-in `*` rule's, or
/// wined3d, upstream Wine's, when no rule names one. The dxgi and d3d9 trees
/// serve every arch, Mullion's D3D12 only 64-bit ones and the d3d8 trees only
/// i386. Purely additive: the default dirs hold nothing that could conflict,
/// so nothing is ever disabled.
///
/// Every key gets a line, with where its value came from or, unset, what
/// upstream Wine does instead, so the block is the whole configuration of
/// the process.
fn apply_trees(nt: &Ntdll, arch: Arch, resolution: &Resolution) {
    let pe_dir = arch.pe_dir();
    let dxgi = effective_dxgi(resolution.dxgi(), arch);
    apply::tree(
        nt,
        pe_dir,
        Scalar::Dxgi.as_str(),
        (dxgi.as_str(), dxgi_trees(dxgi, arch)),
        &scalar_source(resolution, Scalar::Dxgi),
        "",
    );
    let d3d9 = effective_d3d9(resolution.d3d9(), arch);
    apply::tree(
        nt,
        pe_dir,
        Scalar::D3d9.as_str(),
        (d3d9.as_str(), &[&format!("d3d9/{d3d9}")]),
        &scalar_source(resolution, Scalar::D3d9),
        "",
    );
    // Prepended after the d3d9 tree, so it comes first; it holds only
    // d3d8.dll, and mtld3d's imports the d3d9 tree's d3d9.dll.
    let d3d8 = effective_d3d8(resolution.d3d8(), arch);
    let source = scalar_source(resolution, Scalar::D3d8);
    if arch == Arch::I386 {
        let tree = d3d8_tree(d3d8, d3d9);
        apply::tree(
            nt,
            pe_dir,
            Scalar::D3d8.as_str(),
            (tree.as_str(), &[&format!("d3d8/{tree}")]),
            &source,
            &d3d8_note(d3d8, tree, d3d9),
        );
    } else {
        log::line(&d3d8_no_tree_line(d3d8, &source));
    }
}

/// Hand the settings ntdll stores for Wine to read later to their hooks, each
/// with its log line: the DPI awareness, large address awareness, the
/// `GameController` mouse setting, whether display mode changes stay
/// virtual, whether no-execute stays on and which OpenGL the Mac driver
/// gives.
fn apply_hooks(nt: &Ntdll, process: &Process, resolution: &Resolution) {
    match resolution.dpi_aware() {
        Some(aware) => {
            apply::dpi_awareness(nt, aware, &scalar_source(resolution, Scalar::DpiAware));
        }
        None => log::line(&scalar_unset_line(resolution, Scalar::DpiAware)),
    }
    match resolution.large_address_aware() {
        Some(laa) => apply::large_address_aware(
            nt,
            laa,
            &scalar_source(resolution, Scalar::LargeAddressAware),
            process.params32.is_some(),
        ),
        None => log::line(&scalar_unset_line(resolution, Scalar::LargeAddressAware)),
    }
    match resolution.gcmouse() {
        Some(on) => apply::gcmouse(nt, on, &scalar_source(resolution, Scalar::Gcmouse)),
        None => log::line(&scalar_unset_line(resolution, Scalar::Gcmouse)),
    }
    match resolution.emulate_modeset() {
        Some(on) => {
            let source = scalar_source(resolution, Scalar::EmulateModeset);
            apply::emulate_modeset(nt, on, &source);
        }
        None => log::line(&scalar_unset_line(resolution, Scalar::EmulateModeset)),
    }
    match resolution.force_nx() {
        Some(on) => apply::force_nx(
            nt,
            on,
            &scalar_source(resolution, Scalar::ForceNx),
            process.params32.is_some(),
        ),
        None => log::line(&scalar_unset_line(resolution, Scalar::ForceNx)),
    }
    match resolution.opengl() {
        Some(opengl) => apply::opengl(nt, opengl, &scalar_source(resolution, Scalar::OpenGl)),
        None => log::line(&scalar_unset_line(resolution, Scalar::OpenGl)),
    }
}

/// What upstream Wine does for the setting `key` when no rule sets it.
fn upstream(key: Key) -> &'static str {
    key.upstream().unwrap_or_default()
}

/// Where the setting `key` came from, for the log: its rule's source (see
/// [`Origin::label`]), or, when no rule set it, what upstream Wine does,
/// followed by the rule that reset it to `default`, when one did.
fn source(key: Key, origin: Option<&Origin>, reset: Option<&Origin>) -> String {
    match (origin, reset) {
        (Some(origin), _) => origin.label(),
        (None, Some(reset)) => format!(
            "unset (upstream: {}), reset by {}",
            upstream(key),
            reset.label()
        ),
        (None, None) => format!("unset (upstream: {})", upstream(key)),
    }
}

/// [`source`] of the scalar setting `scalar` of `resolution`.
fn scalar_source(resolution: &Resolution, scalar: Scalar) -> String {
    let state = resolution.scalar(scalar);
    source(scalar.key(), state.set_by.as_ref(), state.reset_by.as_ref())
}

/// The log line of the scalar setting `scalar` of `resolution`, which no
/// rule set or the last rule for it reset.
fn scalar_unset_line(resolution: &Resolution, scalar: Scalar) -> String {
    format!("  {scalar} = {}", scalar_source(resolution, scalar))
}

/// What follows the source on the `d3d8` line of an i386 process that asks
/// for `asked` and gets the tree `tree` beside the D3D9 tree `d3d9`: nothing
/// when it gets what it asks for, and otherwise why not (see
/// [`d3d8_tree`]).
fn d3d8_note(asked: D3d8, tree: D3d8, d3d9: D3d9) -> String {
    if asked == tree {
        String::new()
    } else {
        format!(
            ": {asked} needs {} = {}, the process has {} = {d3d9}",
            Scalar::D3d9,
            D3d9::Mtld3d,
            Scalar::D3d9
        )
    }
}

/// The log line of the D3D8 setting of a 64-bit process, `d3d8` from
/// `source`, which gets no tree: neither implementation has a 64-bit
/// `d3d8.dll`.
fn d3d8_no_tree_line(d3d8: D3d8, source: &str) -> String {
    format!(
        "  {} = {d3d8}, {source}: no tree, neither implementation has a 64-bit d3d8.dll",
        Scalar::D3d8
    )
}

/// The log line of the setting `key` that no rule set.
fn unset_line(key: Key) -> String {
    format!("  {key} = {}", source(key, None, None))
}

/// The log line of a `<module>=default` entry of `dll_overrides`: where it
/// came from, and whose overrides of the module it removed.
fn dll_reset_line(reset: &DllOverrideReset) -> String {
    let what = if reset.removed.is_empty() {
        String::from("no override to remove")
    } else {
        let from: Vec<String> = reset.removed.iter().map(Origin::label).collect();
        format!("removes the override from {}", from.join("; "))
    };
    format!(
        "  dll_overrides {}=default, {}: {what}",
        reset.module,
        reset.by.label()
    )
}

/// Whether the entries of a list setting went in, as its log line says.
#[derive(Clone, Copy)]
enum Applied<'a> {
    /// Every entry applies, and the line says nothing about it.
    Always,
    /// For each entry, whether it was appended; otherwise it was already
    /// present.
    Each(&'a [bool]),
    /// No entry went in, for the reason given.
    Skipped(&'a str),
}

/// The log line of a list setting: each entry with where it came from and,
/// unless every entry always applies, whether it went in.
fn list_line(key: Key, entries: &[impl Display], from: &[Origin], applied: Applied<'_>) -> String {
    if entries.is_empty() {
        return unset_line(key);
    }
    let items: Vec<String> = entries
        .iter()
        .enumerate()
        .map(|(i, entry)| {
            let label = from.get(i).map_or_default(Origin::label);
            match applied {
                Applied::Always => format!("{entry} ({label})"),
                Applied::Each(each) if each.get(i).copied().unwrap_or(false) => {
                    format!("{entry} ({label}, appended)")
                }
                Applied::Each(_) => format!("{entry} ({label}, already present)"),
                Applied::Skipped(why) => format!("{entry} ({label}, skipped: {why})"),
            }
        })
        .collect();
    format!("  {key} = {}", items.join("; "))
}

/// The log line of an `arguments_override` that dropped arguments: where it
/// came from, and each argument it dropped with where that came from.
fn dropped_line(dropped: &ArgumentsDropped) -> String {
    let items: Vec<String> = dropped
        .entries
        .iter()
        .map(|(entry, from)| format!("{entry} ({})", from.label()))
        .collect();
    format!(
        "  arguments_override, {}: dropped {}",
        dropped.by.label(),
        items.join("; ")
    )
}

/// The log line of an `arguments_override` that was ignored, in a rule for a
/// Steam app id.
fn override_ignored_line(by: &Origin) -> String {
    format!(
        "  arguments_override, {}: ignored, a Steam app id can match more than one program",
        by.label()
    )
}

/// The log line of a setting that stands for env entries, the Metal HUD's or
/// DXMT's NVIDIA extensions': its value and where it came from, like the
/// other scalars. Its env lines show the variables it sets or removes.
fn switch_line(resolution: &Resolution, key: Scalar) -> String {
    let source = scalar_source(resolution, key);
    resolution.scalar(key).value.map_or_else(
        || format!("  {key} = {source}"),
        |value| format!("  {key} = {value}, {source}"),
    )
}

/// The log line of DXMT's NVIDIA extensions, the [`switch_line`] of
/// [`Scalar::Nvext`]. A rule's value also goes to ntdll, for the driver
/// values win32u writes for the display adapters; `hooked` is whether ntdll
/// has that hook. Without it the line of a rule's value says that the
/// adapters keep Wine's driver values, while the variable still applies.
fn nvext_line(resolution: &Resolution, hooked: bool) -> String {
    let line = switch_line(resolution, Scalar::Nvext);
    if hooked || resolution.nvext().is_none() {
        line
    } else {
        format!(
            "{line}: ntdll lacks set_compat_nvext, the display adapters keep Wine's driver values"
        )
    }
}

/// The log line of the `debug_channels` of the matching rules, each with
/// where it came from. Wine read `WINEDEBUG` before this library loaded, so
/// the line says they are not applied here.
fn debug_channels_line(resolution: &Resolution) -> String {
    let line = list_line(
        Key::DebugChannels,
        &resolution.debug_channels,
        &resolution.debug_channels_from,
        Applied::Always,
    );
    if resolution.debug_channels.is_empty() {
        line
    } else {
        format!("{line}; logged only: Wine reads WINEDEBUG before compatdb.so loads")
    }
}

/// The log line of an env entry: its value, where it came from and what it
/// did. `has` is the value the process had for the variable, if any, and
/// `in_block` whether its environment block had it; a value that only its
/// unix environment had goes into the block (see [`env_to_apply`]).
fn env_line(step: &EnvStep, has: Option<&str>, in_block: bool) -> String {
    let name = step.entry.name();
    let what = match (&step.replaced_by, step.applied, step.entry.value()) {
        (Some(later), _, _) => format!("replaced by a later entry from {}", later.label()),
        (None, false, _) if !in_block && has.is_some_and(|value| !value.is_empty()) => format!(
            "left alone, the unix environment has {name}={}, which goes into the environment \
             block",
            has.unwrap_or_default()
        ),
        (None, false, _) => format!(
            "left alone, the process has {name}={}",
            has.unwrap_or_default()
        ),
        (None, true, None) => match (&step.removes, has) {
            (Some(earlier), _) => format!("removes the value from {}", earlier.label()),
            (None, Some(_)) => String::from("removed"),
            (None, None) => String::from("not set, nothing to remove"),
        },
        (None, true, Some(_)) => String::from("set"),
    };
    // The entry prints as `NAME=value`, and a removal as `NAME=`.
    format!("  env {}, {}: {what}", step.entry, step.origin.label())
}

/// The log line of whether the process lingers at exit. `app_pid` is the
/// value of [`APP_PID_VAR`], `on` whether it names this process and `hooked`
/// whether ntdll has the hook.
fn linger_line(app_pid: Option<&str>, on: bool, hooked: bool) -> String {
    match (app_pid, on, hooked) {
        (None, ..) => format!("  linger_at_exit = off, {APP_PID_VAR} unset"),
        (Some(pid), false, _) => {
            format!("  linger_at_exit = off, {APP_PID_VAR}={pid} is another process")
        }
        (Some(pid), true, true) => {
            format!("  linger_at_exit = on, {APP_PID_VAR}={pid} is this process")
        }
        (Some(pid), true, false) => format!(
            "  linger_at_exit = on, {APP_PID_VAR}={pid} is this process: ntdll lacks \
             set_compat_linger_at_exit, ignored"
        ),
    }
}

/// The log line of the Steam app id of a process that has one.
fn steam_app_line(app: u32) -> String {
    format!("  {STEAM_APP_VAR} = {app}")
}

/// Log the lines [`load_table`] left for the block of the process.
fn log_lines(lines: &[String]) {
    for line in lines {
        log::line(line);
    }
}

/// The arch of a process as the log prints it. An `x86_64` program runs in an
/// ARM64EC process, which the label says.
const fn arch_name(arch: Arch) -> &'static str {
    match arch {
        Arch::X86_64 => "x86_64 (arm64ec)",
        Arch::I386 => "i386",
        Arch::Aarch64 => "aarch64",
    }
}

/// The log line naming the wined3d renderer of a process and where it comes
/// from, like the other settings. `set` is the renderer a rule set and
/// `source` the [`source`] of the setting; `reset` is the rule that reset it
/// to `default`, if any; `config` is the `WINE_D3D_CONFIG` the process has
/// otherwise, with the rule whose `env` set it, or `None` for one it
/// inherited. Without either, the line says what upstream Wine does.
fn wined3d_line(
    set: Option<Wined3d>,
    source: &str,
    reset: Option<&Origin>,
    config: Option<(&str, Option<&Origin>)>,
) -> String {
    let asks = config.and_then(|(value, from)| wined3d_renderer_in(value).map(|r| (r, from)));
    let reset = reset.map_or_else(String::new, |by| format!(", reset by {}", by.label()));
    match (set, asks) {
        (Some(wined3d), _) => format!("  wined3d = {}, {source}", wined3d.as_str()),
        (None, Some((renderer, None))) => format!(
            "  wined3d = {renderer}, from the inherited {}{reset}",
            Wined3d::CONFIG_VAR
        ),
        (None, Some((renderer, Some(from)))) => format!(
            "  wined3d = {renderer}, from the {} of {}{reset}",
            Wined3d::CONFIG_VAR,
            from.label()
        ),
        (None, None) => format!("  wined3d = {source}"),
    }
}

/// A compact `company="..." product="..." original_filename="..."` suffix,
/// listing only the version fields that are present. Empty when the image
/// carries no version resource.
fn fingerprint(v: &VersionInfo) -> String {
    let mut parts = String::new();
    for (label, value) in [
        ("company", &v.company),
        ("product", &v.product),
        ("original_filename", &v.original_filename),
    ] {
        if !value.is_empty() {
            let _ = write!(parts, " {label}={value:?}");
        }
    }
    parts
}

/// The value of the variable `name`, read straight from the C environment so
/// the no-op path allocates nothing beyond the small variable name.
fn read_env(name: &str) -> Option<String> {
    let name = CString::new(name).ok()?;
    // SAFETY: `name` is a valid NUL-terminated string; getenv returns a pointer
    // into the environment or null, and we copy it out immediately.
    let ptr = unsafe { libc::getenv(name.as_ptr()) };
    if ptr.is_null() {
        return None;
    }
    // SAFETY: getenv returned a non-null pointer to a NUL-terminated string.
    let value = unsafe { CStr::from_ptr(ptr) }
        .to_string_lossy()
        .into_owned();
    Some(value)
}

/// An owned snapshot of the process identity and the two strings the library
/// may rewrite, taken once so all later work is on owned data.
pub(crate) struct Process {
    pub params: *mut ProcessParameters,
    pub params32: Option<*mut ProcessParameters32>,
    pub arch: Arch,
    /// The image's DOS path, as the process parameters give it.
    pub image_path: Vec<u16>,
    pub exe: String,
    pub version: VersionInfo,
    pub cmdline: Vec<u16>,
    pub env: Vec<u16>,
}

impl Process {
    /// The process's Steam app id, read from its environment block.
    fn steam_app(&self) -> Option<u32> {
        steam_app(&self.env)
    }

    /// What the rules of `table` give the process.
    fn resolve(&self, table: &Table) -> Resolution {
        table.resolve(&self.exe, &self.version, self.steam_app())
    }

    /// The current process.
    fn current(nt: &Ntdll) -> Option<Self> {
        let teb = nt.current_teb();
        if teb.is_null() {
            log::line("NtCurrentTeb returned null");
            return None;
        }
        // SAFETY: the TEB is page-aligned, and TEB.Peb sits at
        // TEB_PEB_OFFSET, a whole number of pointer-sized slots in (checked
        // in ntdll.rs), so the read is aligned. It holds the PEB pointer,
        // which ntdll populated before this library was loaded.
        let peb = unsafe {
            teb.cast::<*mut Peb>()
                .add(TEB_PEB_OFFSET / size_of::<*mut Peb>())
                .read()
        };
        if peb.is_null() {
            log::line("PEB pointer is null");
            return None;
        }
        // SAFETY: `peb` is the live PEB; ProcessParameters and the image base
        // are already set.
        let (params, image_base) = unsafe { ((*peb).process_parameters, (*peb).image_base) };
        if params.is_null() {
            log::line("ProcessParameters pointer is null");
            return None;
        }

        // ProcessWow64Information is the PEB32 address of a wow64 process and
        // 0 otherwise. Wine runs only x86 programs under wow64, with an
        // emulator, so such a process is i386. A 64-bit process is native
        // from Wine's side either way, ARM64EC for an x86_64 program, so the
        // main image's machine tells an x86_64 program from a native ARM64
        // one; see Arch::of_process. An x86_64 program stays Arch::X86_64, for
        // the log, the Direct3D defaults and a rule's `arch`.
        let params32 = match nt.wow64_information() {
            Some(w) if w != 0 => {
                let peb32 = w as *const Peb32;
                // SAFETY: a non-zero ProcessWow64Information value is the live
                // PEB32 address for a 32-bit process.
                let pp = unsafe { (*peb32).process_parameters };
                if pp == 0 {
                    log::line("wow64 ProcessParameters pointer is null");
                    return None;
                }
                Some(pp as usize as *mut ProcessParameters32)
            }
            _ => None,
        };
        let machine = version::machine(image_base.cast_const());
        let arch = Arch::of_process(params32.is_some(), machine);

        // SAFETY: `params` is the live 64-bit process parameters; each field
        // read below is a UNICODE_STRING or the environment pointer/size.
        let (image_path, cmdline, env) = unsafe {
            let p = &*params;
            (
                read_unicode(&p.image_path_name),
                read_unicode(&p.command_line),
                read_environment(p.environment, p.environment_size),
            )
        };
        let exe = basename_of(&image_path);
        let version = VersionInfo {
            arch: Some(arch),
            ..version::read(image_base.cast_const())
        };

        Some(Self {
            params,
            params32,
            arch,
            image_path,
            exe,
            version,
            cmdline,
            env,
        })
    }
}

/// Copy a `UNICODE_STRING` into an owned `Vec<u16>`.
///
/// # Safety
/// `u.buffer` must be null or point at `u.length` bytes of UTF-16.
unsafe fn read_unicode(u: &ntdll::UnicodeString) -> Vec<u16> {
    if u.buffer.is_null() || u.length == 0 {
        return Vec::new();
    }
    let units = usize::from(u.length / 2);
    // SAFETY: the caller guarantees `buffer` covers `length` bytes.
    unsafe { std::slice::from_raw_parts(u.buffer, units) }.to_vec()
}

/// Copy an environment block into an owned `Vec<u16>`, keeping its terminators.
///
/// # Safety
/// `env` must be null or point at `size_bytes` bytes of UTF-16.
unsafe fn read_environment(env: *mut u16, size_bytes: usize) -> Vec<u16> {
    if env.is_null() || size_bytes < 2 {
        return vec![0, 0];
    }
    let units = size_bytes / 2;
    // SAFETY: the caller guarantees `env` covers `size_bytes` bytes.
    unsafe { std::slice::from_raw_parts(env, units) }.to_vec()
}

#[cfg(test)]
mod tests;
