//! Applying a [`Resolution`](compatdb_core::Resolution) to the current
//! process: prepending the Direct3D trees, adding load-order overrides,
//! setting the DPI awareness, large address awareness and the
//! `GameController` mouse setting, rewriting the command line and
//! environment in both PEB copies, and setting the environment entries in
//! the process's unix environment. Also whether the process lingers at
//! exit, which no rule sets.

use std::{
    ffi::{CString, OsStr},
    os::unix::ffi::OsStrExt as _,
    path::{Path, PathBuf},
    ptr,
};

use compatdb_core::{
    DllOverride, EnvEntry, OpenGl, Resolution,
    runtime::{self, merge_env, opengl_hook_value},
};

use crate::{Process, log, ntdll::Ntdll};

/// Prepend each of `trees`, below `lib/wine`, to the builtin search path, so
/// the last one is searched first: the trees of the implementation `name` of
/// `family`, which is `dxgi`, `d3d9` or `d3d8`. A tree counts as present when
/// it has the process's builtin directory, `pe_dir`
/// ([`Arch::pe_dir`](compatdb_core::runtime::Arch::pe_dir)).
///
/// Every process gets the trees of one implementation per family, an i386
/// one also of `d3d8`. The default dirs hold only fake-module markers for
/// these DLLs, so this is purely additive and nothing is ever disabled. If a
/// tree is missing none is prepended, and the process falls back to whatever
/// the default dir holds, which is a load failure for that API. `source` says
/// in the log where the choice came from, and `note`, empty or starting with
/// `: `, follows it on the line of the prepended trees.
pub fn tree(
    nt: &Ntdll,
    pe_dir: &str,
    family: &str,
    (name, trees): (&str, &[&str]),
    source: &str,
    note: &str,
) {
    let Some(lib_wine) = lib_wine_dir() else {
        log::line(&format!(
            "  {family} = {name}, {source}: cannot locate lib/wine"
        ));
        return;
    };
    let trees: Vec<PathBuf> = trees.iter().map(|tree| lib_wine.join(tree)).collect();
    let missing = trees
        .iter()
        .map(|tree| tree.join(pe_dir))
        .find(|dir| !dir.is_dir());
    if let Some(missing) = missing {
        log::line(&format!(
            "  {family} = {name}, {source}: {} missing, using the default dir",
            missing.display()
        ));
        return;
    }
    if !nt.has_prepend_dll_path() {
        log::line(&format!(
            "  {family} = {name}, {source}: ntdll lacks prepend_dll_path"
        ));
        return;
    }
    let paths: Result<Vec<CString>, _> = trees
        .iter()
        .map(|tree| CString::new(tree.as_os_str().as_bytes()))
        .collect();
    let Ok(paths) = paths else {
        return;
    };
    for path in paths {
        // ntdll keeps the pointer without copying, so it must outlive the
        // process.
        nt.prepend_dll_path(path.into_raw());
    }
    log::line(&tree_line(family, name, &trees, source, note));
}

/// The log line of `trees`, prepended in this order for the implementation
/// `name` of `family`: it names them in the order ntdll searches them.
fn tree_line(family: &str, name: &str, trees: &[PathBuf], source: &str, note: &str) -> String {
    let from: Vec<String> = trees
        .iter()
        .rev()
        .map(|tree| tree.display().to_string())
        .collect();
    format!(
        "  {family} = {name} (from {}), {source}{note}",
        from.join(" and ")
    )
}

/// Add each `names=order` load-order override.
pub fn dll_overrides(nt: &Ntdll, overrides: &[DllOverride]) {
    if overrides.is_empty() {
        return;
    }
    if !nt.has_add_load_order_override() {
        log::line("  ntdll lacks add_load_order_override, ignoring dll_overrides");
        return;
    }
    for entry in overrides {
        add_override(nt, entry.as_str());
    }
}

/// Set the process's DPI awareness: system-aware when `aware`, unaware
/// otherwise. win32u applies the value before the registry and the manifest,
/// so it wins over both.
///
/// Logs the value with `source`, where it came from, only when it was handed
/// over, so an ntdll without the hook shows the one line saying so rather
/// than a value that did not apply.
pub fn dpi_awareness(nt: &Ntdll, aware: bool, source: &str) {
    if !nt.has_set_compat_dpi_awareness() {
        log::line(&format!(
            "  dpi_aware = {aware}, {source}: ntdll lacks set_compat_dpi_awareness, ignored"
        ));
        return;
    }
    nt.set_compat_dpi_awareness(i32::from(aware));
    log::line(&format!("  dpi_aware = {aware}, {source}"));
}

/// Tell ntdll whether to force large address awareness. `true` gives a 32-bit
/// process the 4 GB address space even when its executable lacks the flag.
/// ntdll acts only on `true`, so `false` is the same as no value: the
/// executable's own flag decides, and the log says so. ntdll ignores the
/// value for a 64-bit process, which `wow64` false says this one is, and the
/// log says that too.
///
/// Logs the value only when it was handed over, like [`dpi_awareness`].
pub fn large_address_aware(nt: &Ntdll, laa: bool, source: &str, wow64: bool) {
    let note = match (laa, wow64) {
        (_, false) => "; no effect in a 64-bit process",
        (false, true) => " (same as unset: the executable's flag decides)",
        (true, true) => "",
    };
    if !nt.has_set_compat_large_address_aware() {
        log::line(&format!(
            "  large_address_aware = {laa}, {source}: ntdll lacks set_compat_large_address_aware, ignored"
        ));
        return;
    }
    nt.set_compat_large_address_aware(i32::from(laa));
    log::line(&format!("  large_address_aware = {laa}, {source}{note}"));
}

/// Tell ntdll whether the Mac driver takes the mouse movement of raw input
/// and `DirectInput` from `GameController`'s `GCMouse`, in the device's counts,
/// instead of from the cursor's movement. winemac.drv reads the value when it
/// reads its settings.
///
/// Logs the value only when it was handed over, like [`dpi_awareness`].
pub fn gcmouse(nt: &Ntdll, on: bool, source: &str) {
    if !nt.has_set_compat_gcmouse() {
        log::line(&format!(
            "  gcmouse = {on}, {source}: ntdll lacks set_compat_gcmouse, ignored"
        ));
        return;
    }
    nt.set_compat_gcmouse(i32::from(on));
    log::line(&format!("  gcmouse = {on}, {source}"));
}

/// Tell ntdll whether win32u keeps the display mode changes of the process
/// virtual (`EmulateModeset`). win32u reads the value after the registry's
/// and takes it instead.
///
/// Logs the value only when it was handed over, like [`dpi_awareness`].
pub fn emulate_modeset(nt: &Ntdll, on: bool, source: &str) {
    if !nt.has_set_compat_emulate_modeset() {
        log::line(&format!(
            "  emulate_modeset = {on}, {source}: ntdll lacks set_compat_emulate_modeset, ignored"
        ));
        return;
    }
    nt.set_compat_emulate_modeset(i32::from(on));
    log::line(&format!("  emulate_modeset = {on}, {source}"));
}

/// Tell ntdll whether no-execute stays permanently on. `true` keeps it on in a
/// 32-bit process whatever its modules' `NX_COMPAT` flags say. ntdll acts only
/// on `true`, so `false` is the same as no value, and the log says so. A
/// 64-bit process always has no-execute on, which `wow64` false says this one
/// is, and the log says that too.
///
/// Logs the value only when it was handed over, like [`dpi_awareness`].
pub fn force_nx(nt: &Ntdll, on: bool, source: &str, wow64: bool) {
    let note = match (on, wow64) {
        (_, false) => "; no effect in a 64-bit process",
        (false, true) => " (same as unset: Wine's behaviour)",
        (true, true) => "",
    };
    if !nt.has_set_compat_force_nx() {
        log::line(&format!(
            "  force_nx = {on}, {source}: ntdll lacks set_compat_force_nx, ignored"
        ));
        return;
    }
    nt.set_compat_force_nx(i32::from(on));
    log::line(&format!("  force_nx = {on}, {source}{note}"));
}

/// Tell ntdll which OpenGL the Mac driver gives the process: Mesa's EGL or
/// Apple's OpenGL. winemac.drv reads the value when OpenGL is first
/// initialized.
///
/// Logs the value only when it was handed over, like [`dpi_awareness`].
pub fn opengl(nt: &Ntdll, opengl: OpenGl, source: &str) {
    let name = opengl.as_str();
    if !nt.has_set_compat_opengl() {
        log::line(&format!(
            "  opengl = {name}, {source}: ntdll lacks set_compat_opengl, ignored"
        ));
        return;
    }
    nt.set_compat_opengl(opengl_hook_value(opengl));
    log::line(&format!("  opengl = {name}, {source}"));
}

/// Tell ntdll whether the process has NVIDIA's extensions, when a rule sets
/// `nvext`, so win32u writes the driver values of an NVIDIA GPU into the
/// class key of the display adapters each time the process rebuilds them,
/// or Wine's values for `false`. Logs [`crate::nvext_line`].
pub fn nvext(nt: &Ntdll, resolution: &Resolution) {
    let hooked = nt.has_set_compat_nvext();
    if hooked && let Some(on) = resolution.nvext() {
        nt.set_compat_nvext(i32::from(on));
    }
    log::line(&crate::nvext_line(resolution, hooked));
}

/// Tell ntdll to keep the unix process after the Windows process exits, while
/// other user processes run, when `app_pid`, the value of
/// [`APP_PID_VAR`](compatdb_core::APP_PID_VAR), names `pid`, this process
/// ([`runtime::linger_at_exit`]). Logs whether it lingers.
pub fn linger_at_exit(nt: &Ntdll, app_pid: Option<&str>, pid: u32) {
    let on = runtime::linger_at_exit(app_pid, pid);
    let hooked = nt.has_set_compat_linger_at_exit();
    if on && hooked {
        nt.set_compat_linger_at_exit(1);
    }
    log::line(&crate::linger_line(app_pid, on, hooked));
}

/// Rewrite `CommandLine` and `Environment` in the 64-bit params and, for a
/// wow64 process, in the 32-bit copy too: the command line to `cmd`, when
/// there is one, and the environment with the `env` entries that apply
/// merged in. Nothing is touched when neither actually changes.
pub fn rewrite_params(nt: &Ntdll, process: &Process, cmd: Option<&[u16]>, env: &[EnvEntry]) {
    // Touch only what actually changes. Rewriting the (often large, inherited)
    // environment when only the command line changed is unnecessary and risky,
    // so the two are handled independently, each in its own allocation.
    if let Some(cmd) = cmd {
        rewrite_command_line(nt, process, cmd);
    }
    if let Some(env) = merge_env(&process.env, env) {
        rewrite_environment(nt, process, &env);
    }
}

/// Repoint `CommandLine` at a fresh copy of `cmd` (plus a terminating NUL) in
/// both PEB copies.
fn rewrite_command_line(nt: &Ntdll, process: &Process, cmd: &[u16]) {
    let Some(cmd_bytes) = cmd.len().checked_mul(2) else {
        log::line("  command line too long to rewrite");
        return;
    };
    let (Ok(length), Ok(maximum)) = (
        u16::try_from(cmd_bytes),
        u16::try_from(cmd_bytes.saturating_add(2)),
    ) else {
        log::line("  command line exceeds the 64 KB UNICODE_STRING limit, not rewriting");
        return;
    };
    let Some(units) = cmd.len().checked_add(1) else {
        return;
    };
    let Some(size) = units.checked_mul(2) else {
        return;
    };
    let Some(base) = alloc_block(nt, process, size) else {
        return;
    };
    let ptr = base.cast::<u16>();
    // SAFETY: `base` maps `size` bytes = `units` u16 units; the command line
    // and its NUL fit exactly.
    unsafe {
        ptr::copy_nonoverlapping(cmd.as_ptr(), ptr, cmd.len());
        ptr.add(cmd.len()).write(0);
    }
    // SAFETY: `process.params` is the live 64-bit parameters; only the command
    // line descriptor is repointed at the fresh block, which outlives us.
    unsafe {
        let p = &mut *process.params;
        p.command_line.buffer = ptr;
        p.command_line.length = length;
        p.command_line.maximum_length = maximum;
    }
    if let Some(params32) = process.params32 {
        let Ok(buf32) = u32::try_from(ptr as usize) else {
            log::line("  rewritten command line is not addressable from 32-bit code");
            return;
        };
        // SAFETY: `params32` is the live wow64 parameters; the block sits below
        // 2 GB so the u32 pointer is exact.
        unsafe {
            let p = &mut *params32;
            p.command_line.buffer = buf32;
            p.command_line.length = length;
            p.command_line.maximum_length = maximum;
        }
    }
}

/// Repoint `Environment` at a fresh copy of `env` in both PEB copies.
fn rewrite_environment(nt: &Ntdll, process: &Process, env: &[u16]) {
    let Some(size) = env.len().checked_mul(2) else {
        log::line("  environment too large to rewrite");
        return;
    };
    let Some(base) = alloc_block(nt, process, size) else {
        return;
    };
    let ptr = base.cast::<u16>();
    // SAFETY: `base` maps `size` bytes = `env.len()` u16 units.
    unsafe {
        ptr::copy_nonoverlapping(env.as_ptr(), ptr, env.len());
    }
    // SAFETY: `process.params` is the live 64-bit parameters; only the
    // environment pointer and size are repointed at the fresh block.
    unsafe {
        let p = &mut *process.params;
        p.environment = ptr;
        p.environment_size = size;
    }
    if let Some(params32) = process.params32 {
        let (Ok(env32), Ok(size32)) = (u32::try_from(ptr as usize), u32::try_from(size)) else {
            log::line("  rewritten environment is not addressable from 32-bit code");
            return;
        };
        // SAFETY: `params32` is the live wow64 parameters; the block sits below
        // 2 GB so the u32 pointer is exact.
        unsafe {
            let p = &mut *params32;
            p.environment = env32;
            p.environment_size = size32;
        }
    }
}

/// Allocate a committed block, below 2 GB when the process is 32-bit so its
/// `ULONG` pointers can address it.
fn alloc_block(nt: &Ntdll, process: &Process, size: usize) -> Option<*mut core::ffi::c_void> {
    let zero_bits = if process.params32.is_some() {
        crate::ntdll::LIMIT_2G_MINUS_1
    } else {
        0
    };
    let base = nt.allocate(size, zero_bits);
    if base.is_none() {
        log::line("  NtAllocateVirtualMemory failed, not rewriting");
    }
    base
}

/// Apply the environment entries to this process's own unix environment too, so
/// unix-side readers (winemetal, mtld3d, Metal) see them. An entry without a
/// value removes the variable.
pub fn unix_env(entries: &[EnvEntry]) {
    for entry in entries {
        let Ok(c_name) = CString::new(entry.name().as_str()) else {
            continue;
        };
        let Some(value) = entry.value() else {
            // SAFETY: `c_name` is a valid NUL-terminated string for the call.
            unsafe {
                libc::unsetenv(c_name.as_ptr());
            }
            continue;
        };
        let Ok(c_value) = CString::new(value) else {
            continue;
        };
        // SAFETY: both strings are valid and NUL-terminated for the call.
        unsafe {
            libc::setenv(c_name.as_ptr(), c_value.as_ptr(), 1);
        }
    }
}

fn add_override(nt: &Ntdll, entry: &str) {
    let mut buf: Vec<u16> = entry.encode_utf16().collect();
    buf.push(0);
    nt.add_load_order_override(buf.as_ptr());
}

/// `.../lib/wine` derived from this library's own path (`dladdr`), which is
/// `.../lib/wine/aarch64-unix/compatdb.so`.
pub fn lib_wine_dir() -> Option<PathBuf> {
    // SAFETY: `info` is written by dladdr before it is read; the call takes a
    // valid code address and a valid out-pointer.
    let path = unsafe {
        let mut info: libc::Dl_info = std::mem::zeroed();
        let addr = tree as *const libc::c_void;
        if libc::dladdr(addr, ptr::from_mut(&mut info)) == 0 || info.dli_fname.is_null() {
            return None;
        }
        std::ffi::CStr::from_ptr(info.dli_fname)
    };
    let os = OsStr::from_bytes(path.to_bytes());
    Path::new(os).parent()?.parent().map(Path::to_path_buf)
}
