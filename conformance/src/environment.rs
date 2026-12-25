//! The environment every Wine process of a run gets: the caller's, without
//! anything that changes Wine, its graphics stack or the test framework,
//! plus the settings of the runner's prefix.

use std::{
    ffi::{OsStr, OsString},
    path::Path,
};

use compatdb_core::{Dxgi, ENV_VAR, Exe, Rule, Table};

use crate::deqp::groups::Setting;

/// The name prefixes of the caller's variables that are removed.
///
/// `WINE` covers every `WINETEST_*`, so `WINETEST_DEBUG`,
/// `WINETEST_REPORT_FLAKY`, `WINETEST_PLATFORM` and `WINETEST_COLOR`, which
/// change what [`crate::output`] reads, never reach a test; `WT_` covers
/// the selection. `MTLD3D_` covers `MTLD3D_CONFIG`, which overrides
/// mtld3d's options, its log directory among them. `GALLIUM_`, `LIBGL_`,
/// `EGL_`, `NIR_` and `MVK_` change Mesa and `MoltenVK`; `DYLD_` changes
/// which libraries load, and cargo sets `DYLD_FALLBACK_LIBRARY_PATH` for
/// the processes it runs. The lowercase entries are KosmicKrisp's driconf
/// options, which Mesa takes from variables of their names
/// (`kk_drirc_gen.py`): `kk_` its own options, `vs_position_always_invariant`,
/// and `force_vk_`, `vk_` and `adaptive_sync` the options Mesa's Vulkan
/// runtime and WSI add, such as `force_vk_vendor` and `vk_wsi_*`.
pub const SCRUBBED: [&str; 24] = [
    "WINE",
    "FEX_",
    "VK_",
    "VKD3D_",
    "MESA_",
    "MTL_",
    "MTLD3D_",
    "METAL_",
    "DXMT_",
    "MULLION_",
    "GST_",
    "ZINK_",
    "WT_",
    "GALLIUM_",
    "LIBGL_",
    "EGL_",
    "MVK_",
    "NIR_",
    "DYLD_",
    "kk_",
    "vs_position_always_invariant",
    "force_vk_",
    "vk_",
    "adaptive_sync",
];

/// The `WINEDEBUG` of every Wine process, in `run` and `record` alike.
///
/// It keeps the `err` class of every channel, drops the `fixme` class, and
/// turns on the `seh` and `loaddll` channels. A test that crashes or stalls
/// once and passes when it runs again leaves only its raw log, which then
/// has its `err:` lines, the `trace:seh:dispatch_exception` line of a fault
/// and the address each module loaded at.
pub const DEFAULT_WINEDEBUG: &str = "fixme-all,+seh,+loaddll";

/// Check the channels of `--winedebug`, a `WINEDEBUG` value such as
/// `+win,+event`.
///
/// # Errors
///
/// Returns a message for an empty text and for one with white space or a
/// control character, which the resume file's scope line cannot hold.
pub fn check_winedebug(channels: &str) -> Result<(), String> {
    if channels.is_empty() {
        return Err(String::from("--winedebug names no channel"));
    }
    if channels
        .chars()
        .any(|c| c.is_whitespace() || c.is_control())
    {
        return Err(format!(
            "--winedebug {channels:?} has white space or a control character"
        ));
    }
    Ok(())
}

/// The caller's variables without the [`SCRUBBED`] ones, then:
///
/// - `WINEPREFIX` the runner's `prefix`;
/// - `WINEDEBUG` [`DEFAULT_WINEDEBUG`], followed by the channels of
///   `winedebug` ([`check_winedebug`]) when given; Wine applies the
///   options in order, so these add to the default or turn parts of it
///   off, and the traces go where the process's output goes;
/// - `WINETEST_NO_MT_D3D=1`, which runs the queued tests of the d3d units
///   one after another instead of on several threads at once;
/// - `WINETEST_TIME=1`, which puts the elapsed time on every check line;
/// - `VKD3D_SHADER_CACHE_PATH` the runner's `work` directory, since
///   vkd3d-proton writes `vkd3d-proton.cache` into the working directory
///   otherwise;
/// - `DXMT_SHADER_CACHE_PATH` and `MULLION_SHADER_CACHE_PATH` the runner's
///   `work` directory too, so the tests neither read the shader libraries
///   an earlier run of DXMT or Mullion cached in the user's cache directory
///   nor add theirs to it;
/// - `MULLION_METAL_CACHE_LIMIT=0`: past its limit, Mullion empties the
///   Metal caches of the programs the user started longest ago, which a
///   test must not do;
/// - `MESA_SHADER_CACHE_DIR` a directory in `work`, for the same reason:
///   `KosmicKrisp` and Zink keep the shaders they translate there.
///
/// There is no `WINEDLLOVERRIDES`, so the DLL overrides are those of
/// compatdb's built-in rules, as in a prefix the launcher runs: mshtml is
/// disabled in every process, which keeps the Gecko installer from opening
/// a dialog. The bundle carries Wine Mono, so wineboot installs it into the
/// prefix without one.
///
/// The selection variables (`WT_ONLY`, `WT_LIST`) are the caller's to add
/// per process.
#[must_use]
pub fn wine_env(
    caller: impl IntoIterator<Item = (OsString, OsString)>,
    prefix: &Path,
    work: &Path,
    winedebug: Option<&str>,
) -> Vec<(OsString, OsString)> {
    let mut env: Vec<(OsString, OsString)> = caller
        .into_iter()
        .filter(|(name, _)| !is_scrubbed(name))
        .collect();
    let debug = winedebug.map_or_else(
        || String::from(DEFAULT_WINEDEBUG),
        |channels| format!("{DEFAULT_WINEDEBUG},{channels}"),
    );
    let mesa_cache = work.join("mesa-shader-cache");
    for (name, value) in [
        ("WINEPREFIX", prefix.as_os_str()),
        ("WINEDEBUG", OsStr::new(&debug)),
        ("WINETEST_NO_MT_D3D", OsStr::new("1")),
        ("WINETEST_TIME", OsStr::new("1")),
        ("VKD3D_SHADER_CACHE_PATH", work.as_os_str()),
        ("DXMT_SHADER_CACHE_PATH", work.as_os_str()),
        ("MULLION_SHADER_CACHE_PATH", work.as_os_str()),
        ("MULLION_METAL_CACHE_LIMIT", OsStr::new("0")),
        ("MESA_SHADER_CACHE_DIR", mesa_cache.as_os_str()),
    ] {
        env.push((OsString::from(name), value.to_owned()));
    }
    env
}

/// The `WINE_COMPATDB` variable of `run --dxgi <impl>` and `record --dxgi
/// <impl>`, which every Wine process gets after [`wine_env`] removed the
/// caller's: one `*` rule that sets `dxgi`.
///
/// compatdb folds the `*` rules of the variable after its built-in `*`
/// rules, so the rule replaces the built-in `dxgi = dxmt-vkd3d`. A rule for each
/// test executable would beat a built-in rule for a program too, but none
/// names a test, and the `*` rule also reaches the child processes a test
/// starts under another image name.
#[must_use]
pub fn dxgi_rule(dxgi: Dxgi) -> (OsString, OsString) {
    let mut table = Table::new();
    table.push(Rule::new(Exe::Any).with_dxgi(dxgi));
    (OsString::from(ENV_VAR), OsString::from(table.to_string()))
}

/// The environment of every `deqp-vk` process of the deqp-vk suite: the
/// caller's variables without the [`SCRUBBED`] ones and those `setting`
/// sets, then:
///
/// - `VK_DRIVER_FILES` the manifest directory `icd_dir`, so the loader
///   loads that driver and no other;
/// - `VK_LOADER_LAYERS_DISABLE=~all~`, so no layer found on the system
///   loads;
/// - `MESA_SHADER_CACHE_DIR` a directory in the runner's `work` directory,
///   so the cases' shaders do not fill the cache the user's games share;
/// - the variables of the groups' `setting`: `MESA_KK_DEBUG` and the
///   driconf options ([`Setting::env`]).
#[must_use]
pub fn deqp_env(
    caller: impl IntoIterator<Item = (OsString, OsString)>,
    icd_dir: &Path,
    work: &Path,
    setting: &Setting,
) -> Vec<(OsString, OsString)> {
    let mut env: Vec<(OsString, OsString)> = caller
        .into_iter()
        .filter(|(name, _)| {
            !is_scrubbed(name)
                && name
                    .to_str()
                    .is_none_or(|n| !setting.driconf.contains_key(n))
        })
        .collect();
    let cache = work.join("mesa-shader-cache");
    for (name, value) in [
        ("VK_DRIVER_FILES", icd_dir.as_os_str()),
        ("VK_LOADER_LAYERS_DISABLE", OsStr::new("~all~")),
        ("MESA_SHADER_CACHE_DIR", cache.as_os_str()),
    ] {
        env.push((OsString::from(name), value.to_owned()));
    }
    for (name, value) in setting.env() {
        env.push((OsString::from(name), OsString::from(value)));
    }
    env
}

/// Whether the variable `name` is one [`wine_env`] removes.
fn is_scrubbed(name: &OsStr) -> bool {
    let name = name.as_encoded_bytes();
    SCRUBBED
        .iter()
        .any(|prefix| name.starts_with(prefix.as_bytes()))
}

#[cfg(test)]
mod tests;
