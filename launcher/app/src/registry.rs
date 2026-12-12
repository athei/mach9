//! The three registry values the launcher keeps in the prefix: the Mac
//! driver's retina mode and the system DPI (`LogPixels`), which follow the
//! config, and the `WineDbg` crash dialog, which stays off.
//!
//! win32u reads `LogPixels` from `HKCU\Control Panel\Desktop` once per
//! process, falling back to the 96 of `HKCC\Software\Fonts` when the value is
//! missing, and the desktop process gives each monitor its own DPI when the
//! session enumerates the displays. So, like retina mode, the value has to be
//! in place before the session boots (`dpi.rs` says how it is chosen).
//!
//! win32u's `EmulateModeset`, which keeps a game's display mode change
//! virtual, is not one of them: compatdb's built-in `emulate_modeset` rule
//! turns it on in every process and wins over the registry. Earlier launchers
//! wrote it as `Y`, so the launcher removes it from `user.reg` before a fresh
//! session boots ([`STALE`]): a rule's `emulate_modeset=default` then gives
//! upstream Wine's off in every prefix.
//!
//! `wine reg add` boots the whole prefix (wineserver, services, explorer) for a
//! one-line change and costs several seconds, so when the values are already
//! right nothing runs, and when the launch boots a fresh session the launcher
//! writes `user.reg` itself: that file is what the server loads at start. It
//! does so holding the lock a wineserver takes for its lifetime (see
//! `session.rs`), so a server cannot start and load the old file halfway
//! through. `reg add` is the fallback when a session is running, which then
//! already booted with the wanted retina mode and DPI (`session::prepare`
//! restarts one that did not), when it is cheap anyway (no boot, just a
//! process), or when the prefix has not been created yet.

use std::{fs, path::Path, process::Command};

use gamelauncher_core::fsutil::write_atomic;
use log::{info, warn};

use crate::session::{self, Session};

/// A value to hold in `HKCU`: the key (in `user.reg`'s doubled-backslash
/// spelling), the value name, and the value as `reg add` takes it and as
/// `user.reg` spells it.
#[derive(Debug, PartialEq, Eq)]
struct Setting {
    key: &'static str,
    name: &'static str,
    kind: &'static str,
    value: String,
    reg_text: String,
}

impl Setting {
    fn retina_mode(enabled: bool) -> Self {
        let value = if enabled { "Y" } else { "N" };
        Self {
            key: r"Software\\Wine\\Mac Driver",
            name: "RetinaMode",
            kind: "REG_SZ",
            value: value.to_owned(),
            reg_text: format!("\"{value}\""),
        }
    }

    fn log_pixels(dpi: u32) -> Self {
        Self {
            key: r"Control Panel\\Desktop",
            name: "LogPixels",
            kind: "REG_DWORD",
            value: dpi.to_string(),
            reg_text: format!("dword:{dpi:08x}"),
        }
    }

    fn crash_dialog_off() -> Self {
        Self {
            key: r"Software\\Wine\\WineDbg",
            name: "ShowCrashDialog",
            kind: "REG_DWORD",
            value: String::from("0"),
            reg_text: String::from("dword:00000000"),
        }
    }

    fn line(&self) -> String {
        format!("\"{}\"={}", self.name, self.reg_text)
    }

    /// The `reg add` key: `HKCU\` plus the key with single backslashes.
    fn hkcu_key(&self) -> String {
        format!("HKCU\\{}", self.key.replace("\\\\", "\\"))
    }
}

fn settings(retina_enabled: bool, dpi: u32) -> [Setting; 3] {
    [
        Setting::retina_mode(retina_enabled),
        Setting::log_pixels(dpi),
        Setting::crash_dialog_off(),
    ]
}

/// The values earlier launchers wrote that this one removes, each as its key
/// in `user.reg`'s spelling and its name.
const STALE: [(&str, &str); 1] = [(r"Software\\Wine\\X11 Driver", "EmulateModeset")];

/// How the values get into the registry.
#[derive(Debug, PartialEq, Eq)]
enum Plan<'a> {
    /// `user.reg` already holds every one, and no [`STALE`] value that a
    /// fresh session would load.
    Nothing,
    /// A fresh session is next and its lock is held: write `user.reg` as
    /// `text`, which adds the `missing` values and drops the `removed` ones.
    WriteFile {
        text: String,
        missing: Vec<&'a Setting>,
        removed: Vec<(&'static str, &'static str)>,
    },
    /// A session is up, or the prefix has no `user.reg` yet: `reg add` each.
    RegAdd(Vec<&'a Setting>),
}

/// What [`ensure`] does, given the `user.reg` on disk and whether the launch
/// boots a fresh session. A [`STALE`] value is removed only in a file
/// write: a running session has loaded it already, and one whose stamp
/// predates this launcher is restarted, so its next boot is fresh.
fn plan<'a>(user_reg: Option<&str>, fresh: bool, wanted: &'a [Setting]) -> Plan<'a> {
    let missing: Vec<&Setting> = wanted
        .iter()
        .filter(|setting| !user_reg.is_some_and(|text| has_value(text, setting)))
        .collect();
    let removed: Vec<(&str, &str)> = STALE
        .into_iter()
        .filter(|&(key, name)| user_reg.is_some_and(|text| has_named(text, key, name)))
        .collect();
    match user_reg {
        Some(text) if fresh && !(missing.is_empty() && removed.is_empty()) => {
            let text = removed.iter().fold(text.to_owned(), |text, &(key, name)| {
                remove_value(&text, key, name)
            });
            Plan::WriteFile {
                text: missing
                    .iter()
                    .fold(text, |text, setting| set_value(&text, setting)),
                missing,
                removed,
            }
        }
        _ if missing.is_empty() => Plan::Nothing,
        _ => Plan::RegAdd(missing),
    }
}

/// Put the values in place for the session the launch goes into. Consumes
/// the session so a held lock is released here, before the game's wine runs.
pub fn ensure(
    prefix: &Path,
    wine: &Path,
    wineserver: &Path,
    game_dir: &Path,
    retina: bool,
    dpi: u32,
    session: Session,
) {
    let user_reg = prefix.join("user.reg");
    let contents = fs::read_to_string(&user_reg).ok();
    let wanted = settings(retina, dpi);
    let fresh = matches!(session, Session::Fresh(_));
    let missing = match plan(contents.as_deref(), fresh, &wanted) {
        Plan::Nothing => {
            info!("user.reg already holds the wanted values, skipping registry setup");
            return;
        }
        // Written while the lock is held, see the module comment.
        Plan::WriteFile {
            text,
            missing,
            removed,
        } => match write_atomic(&user_reg, &text) {
            Ok(()) => {
                for setting in &missing {
                    info!(
                        "wrote {}\\{}={} into user.reg (no wineserver running)",
                        setting.hkcu_key(),
                        setting.name,
                        setting.reg_text
                    );
                }
                for (key, name) in &removed {
                    info!(
                        "removed {}\\{name} from user.reg, which an earlier launcher wrote",
                        key.replace("\\\\", "\\")
                    );
                }
                return;
            }
            Err(e) => {
                warn!("{e}; going through reg add");
                missing
            }
        },
        Plan::RegAdd(missing) => missing,
    };
    // reg add boots a session when none is up, and it needs the lock free.
    drop(session);

    for setting in missing {
        set_registry_value(wine, game_dir, setting);
    }

    if fresh {
        // The session reg add booted started before the values were in the
        // registry, so its desktop runs without them. Stop it: the game's
        // session then boots from the user.reg the shutdown saves.
        info!("stopping the wine session reg add booted, so the game's boots with the values");
        if let Err(e) = session::stop_server(wineserver) {
            warn!("could not stop the wine session reg add booted: {e}");
        }
    }
}

fn set_registry_value(wine: &Path, game_dir: &Path, setting: &Setting) {
    let key = setting.hkcu_key();
    info!(
        "Setting Wine registry value {key}\\{}={}",
        setting.name, setting.value
    );
    let result = Command::new(wine)
        .args([
            "reg",
            "add",
            &key,
            "/v",
            setting.name,
            "/t",
            setting.kind,
            "/d",
            &setting.value,
            "/f",
        ])
        .current_dir(game_dir)
        .output();

    match result {
        Ok(out) if out.status.success() => {
            info!(
                "Wine registry value {key}\\{} set successfully",
                setting.name
            );
        }
        Ok(out) => {
            let stderr = String::from_utf8_lossy(&out.stderr);
            let stdout = String::from_utf8_lossy(&out.stdout);
            warn!(
                "reg add for {key}\\{} exited with status {}: {}{}",
                setting.name, out.status, stdout, stderr,
            );
        }
        Err(e) => warn!("failed to run reg add for {key}\\{}: {e}", setting.name),
    }
}

/// Whether `user.reg` already holds the value, in its key.
fn has_value(user_reg: &str, setting: &Setting) -> bool {
    section(user_reg, setting.key).is_some_and(|(start, end)| {
        user_reg[start..end]
            .lines()
            .any(|line| line.trim_end() == setting.line())
    })
}

/// Whether `user.reg` holds a value named `name` in `key`, whatever its data.
fn has_named(user_reg: &str, key: &str, name: &str) -> bool {
    let name_prefix = format!("\"{name}\"=");
    section(user_reg, key).is_some_and(|(start, end)| {
        user_reg[start..end]
            .lines()
            .any(|line| line.starts_with(&name_prefix))
    })
}

/// `user.reg` without the value named `name` in `key`. Everything else,
/// the key's header included, is left byte for byte.
fn remove_value(user_reg: &str, key: &str, name: &str) -> String {
    let Some((start, end)) = section(user_reg, key) else {
        return user_reg.to_owned();
    };
    let name_prefix = format!("\"{name}\"=");
    let kept: String = user_reg[start..end]
        .split_inclusive('\n')
        .filter(|line| !line.starts_with(&name_prefix))
        .collect();
    format!("{}{kept}{}", &user_reg[..start], &user_reg[end..])
}

/// `user.reg` with the value set: replaced in its key, added to the key, or
/// added with the key at the end. Everything else is left byte for byte.
fn set_value(user_reg: &str, setting: &Setting) -> String {
    let line = setting.line();
    let name_prefix = format!("\"{}\"=", setting.name);
    let Some((start, end)) = section(user_reg, setting.key) else {
        let now = session::now_secs();
        let before = user_reg.trim_end_matches('\n');
        let gap = if before.is_empty() { "" } else { "\n\n" };
        return format!("{before}{gap}[{}] {now}\n{line}\n", setting.key);
    };

    let body = &user_reg[start..end];
    let mut out = String::with_capacity(user_reg.len() + line.len() + 1);
    out.push_str(&user_reg[..start]);
    let mut replaced = false;
    let mut last_meta = 0;
    let mut lines: Vec<&str> = body.lines().collect();
    for (i, existing) in lines.iter_mut().enumerate() {
        if existing.starts_with(&name_prefix) {
            *existing = &line;
            replaced = true;
        } else if existing.starts_with('[') || existing.starts_with('#') {
            last_meta = i + 1;
        }
    }
    if !replaced {
        lines.insert(last_meta, &line);
    }
    for existing in lines {
        out.push_str(existing);
        out.push('\n');
    }
    out.push_str(&user_reg[end..]);
    out
}

/// Byte range of the key's section: its header line through the last line
/// before the next header, including the trailing newline of each line.
fn section(user_reg: &str, key: &str) -> Option<(usize, usize)> {
    let header = format!("[{key}]");
    let mut offset = 0;
    let mut start = None;
    for line in user_reg.split_inclusive('\n') {
        let trimmed = line.trim_end();
        if let Some(s) = start {
            if trimmed.starts_with('[') {
                return Some((s, offset));
            }
        } else if trimmed == header || trimmed.starts_with(&format!("{header} ")) {
            start = Some(offset);
        }
        offset += line.len();
    }
    start.map(|s| (s, user_reg.len()))
}

#[cfg(test)]
mod tests;
