//! The process side: its arch, and the UTF-16 image path, command line and
//! environment block as wine hands them over.

use std::{
    fmt,
    iter::{Peekable, repeat_n},
    str::FromStr,
};

use crate::{EnvEntry, EnvStep, FieldError, Key, part::steam_app_id};

/// The variable of the environment block that holds a process's Steam app id,
/// which [`steam_app`] reads.
pub const STEAM_APP_VAR: &str = "SteamAppId";

/// The architecture of the program a process runs, which is that of its main
/// executable, and the value of the `arch` matcher
/// ([`Rule::arch`](crate::Rule::arch)).
///
/// Wine itself, the unix side with `ntdll.so` and this library, is built for
/// arm64 and runs natively; x86 code is emulated inside the process.
#[derive(Clone, Copy, PartialEq, Eq, Hash, Debug)]
pub enum Arch {
    /// A 64-bit x86 program. It runs in an ARM64EC process with its x86 code
    /// emulated.
    X86_64,
    /// A 32-bit x86 program, run through wow64 with its x86 code emulated.
    I386,
    /// A native ARM64 program.
    Aarch64,
}

impl Arch {
    /// Every arch, in the order of [`Key::values`] for [`Key::Arch`].
    pub const ALL: &'static [Self] = &[Self::Aarch64, Self::X86_64, Self::I386];

    /// The wire spelling, as Wine spells the arch in its `<arch>-windows`
    /// directory names.
    #[must_use]
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Aarch64 => "aarch64",
            Self::X86_64 => "x86_64",
            Self::I386 => "i386",
        }
    }

    /// The `<arch>-windows` builtin directory name. The builtins of an
    /// `x86_64` process load from `aarch64-windows`, as upstream Wine does on
    /// an arm64 host: they are ARM64X modules that serve the process's
    /// ARM64EC side.
    #[must_use]
    pub const fn pe_dir(self) -> &'static str {
        match self {
            Self::I386 => "i386-windows",
            Self::X86_64 | Self::Aarch64 => "aarch64-windows",
        }
    }

    /// The arch of the current process. `wow64` says whether it is a wow64
    /// (32-bit) process; `machine` is the `Machine` field of its main image's
    /// COFF header, when it could be read.
    ///
    /// The bundle only runs x86 programs under wow64, so a wow64 process is
    /// i386. A 64-bit process is always native from Wine's side (ARM64EC for
    /// an `x86_64` program), so the main image decides:
    /// `IMAGE_FILE_MACHINE_ARM64` is a native ARM64 program, and anything
    /// else, an unreadable header included, counts as `x86_64`. An ARM64EC
    /// executable carries the AMD64 machine in its header and so also counts
    /// as `x86_64`, which is what it presents itself as.
    #[must_use]
    pub const fn of_process(wow64: bool, machine: Option<u16>) -> Self {
        match (wow64, machine) {
            (true, _) => Self::I386,
            (false, Some(IMAGE_FILE_MACHINE_ARM64)) => Self::Aarch64,
            _ => Self::X86_64,
        }
    }
}

impl FromStr for Arch {
    type Err = FieldError;

    /// The arch spelled `s`, ASCII-case-insensitively.
    fn from_str(s: &str) -> Result<Self, Self::Err> {
        Self::ALL
            .iter()
            .copied()
            .find(|arch| arch.as_str().eq_ignore_ascii_case(s))
            .ok_or_else(|| FieldError::BadValue {
                key: Key::Arch,
                value: s.to_owned(),
                expected: Key::Arch.values(),
            })
    }
}

impl fmt::Display for Arch {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(self.as_str())
    }
}

/// The COFF `Machine` value of an ARM64 image.
pub const IMAGE_FILE_MACHINE_ARM64: u16 = 0xaa64;

/// The basename of a DOS image path (`...\Foo\Bar.exe` -> `Bar.exe`), decoded
/// lossily from UTF-16.
#[must_use]
pub fn basename_of(image_path: &[u16]) -> String {
    let start = image_path
        .iter()
        .rposition(|&u| u == u16::from(b'\\') || u == u16::from(b'/'))
        .map_or(0, |i| i.saturating_add(1));
    String::from_utf16_lossy(image_path.get(start..).unwrap_or(&[]))
}

/// Append each text to the command line unless the command line already
/// holds it.
///
/// The command line holds a text when the text's arguments occur in a row,
/// in that order, among the arguments after the program name, compared
/// case-sensitively. Both are split as the Microsoft C runtime splits a
/// command line, so quoting and the spaces between arguments do not matter,
/// and a text that is only part of a longer argument is not held. The test
/// looks only at the command line the process started with: a Chromium
/// `--type=` child, which inherits its parent's switches, stays as it is,
/// and the texts never hold each other back, so a value that repeats is
/// appended each time. Returns `None` when nothing changed.
#[must_use]
pub fn append_cmdline(cmdline: &[u16], appends: &[impl AsRef<str>]) -> Option<Vec<u16>> {
    append_cmdline_each(cmdline, appends).0
}

/// [`append_cmdline`], also saying for each text whether it was appended:
/// false for one the command line already holds, or one without an
/// argument (empty or only blanks).
#[must_use]
pub fn append_cmdline_each(
    cmdline: &[u16],
    appends: &[impl AsRef<str>],
) -> (Option<Vec<u16>>, Vec<bool>) {
    let held = args_after_program(cmdline);
    let mut cur = cmdline.to_vec();
    let mut appended = Vec::with_capacity(appends.len());
    for text in appends {
        let text = text.as_ref();
        let wanted = split_args(text.encode_utf16().peekable());
        if wanted.is_empty() || held.windows(wanted.len()).any(|run| run == wanted) {
            appended.push(false);
            continue;
        }
        cur.push(u16::from(b' '));
        cur.extend(text.encode_utf16());
        appended.push(true);
    }
    (appended.contains(&true).then_some(cur), appended)
}

/// The value of the variable `name` in a `NAME=value\0...\0\0` block, the
/// first entry for it, matched case-insensitively and decoded lossily; `None`
/// when the block has none.
#[must_use]
pub fn env_value(block: &[u16], name: &str) -> Option<String> {
    let seg = split_env(block)
        .into_iter()
        .find(|seg| env_name_matches(seg, name))?;
    let value = seg
        .iter()
        .position(|&u| u == u16::from(b'='))
        .and_then(|i| seg.get(i.saturating_add(1)..))
        .unwrap_or(&[]);
    Some(String::from_utf16_lossy(value))
}

/// The Steam app id in a `NAME=value\0...\0\0` block, the value of
/// [`STEAM_APP_VAR`]. A value that is empty, 0 or no number is no app id:
/// Steam's own processes have the variable empty.
///
/// It has to come from the Windows block: Wine does not copy that to the unix
/// environment, so `getenv` does not see what Steam sets for a game.
#[must_use]
pub fn steam_app(block: &[u16]) -> Option<u32> {
    steam_app_id(&env_value(block, STEAM_APP_VAR)?)
}

/// Whether the process `pid` keeps its unix process after its Windows
/// process exits.
///
/// It keeps it while any other user process of the wineserver session runs,
/// other than Wine's system processes and the owner of the desktop window.
/// `app_pid` is the value of [`APP_PID_VAR`](crate::APP_PID_VAR) in the
/// unix environment, which a launcher sets to the pid of the process that is
/// the macOS app. Only that process lingers: its exit would end the app, and
/// macOS would end the app's other processes with it, the game the process
/// started included. Every process inherits the variable, and the others
/// have another pid. A value that is no decimal pid matches no process.
#[must_use]
pub fn linger_at_exit(app_pid: Option<&str>, pid: u32) -> bool {
    app_pid
        .filter(|value| !value.is_empty() && value.bytes().all(|b| b.is_ascii_digit()))
        .and_then(|value| value.parse::<u32>().ok())
        == Some(pid)
}

/// The env entries a process applies, in order, to its environment block and
/// its unix environment.
///
/// For the `steps` of
/// [`Resolution::env_steps`](crate::Resolution::env_steps), that is each
/// entry that applies, and for each default left alone because only the unix
/// environment has its variable, the value `unix` gives for it there.
/// `block` is the process's environment block.
///
/// A program can start a child with an environment block of its own; Wine
/// starts that child with the program's unix environment and the block it
/// was given. FEX reads its options from the block, so a default left alone
/// for a value the child has only in its unix environment, one that
/// `compatdb.so` set in the program or one exported where Wine started,
/// would leave FEX without the value the log names. An empty value stays out
/// of the block.
#[must_use]
pub fn env_to_apply(
    steps: &[EnvStep],
    block: &[u16],
    unix: impl Fn(&str) -> Option<String>,
) -> Vec<EnvEntry> {
    steps
        .iter()
        .filter_map(|step| {
            if step.applied {
                return Some(step.entry.clone());
            }
            let name = step.entry.name();
            if env_value(block, name.as_str()).is_some() {
                return None;
            }
            let value = unix(name.as_str()).filter(|value| !value.is_empty())?;
            EnvEntry::new(name.clone(), value).ok()
        })
        .collect()
}

/// Merge environment entries into a `NAME=value\0...\0\0` block.
///
/// A name is matched case-insensitively; a value replaces in place or
/// appends, an entry without one removes. Drive entries (`=C:=...`) are left
/// alone. Returns `None` when nothing changed.
#[must_use]
pub fn merge_env(block: &[u16], entries: &[EnvEntry]) -> Option<Vec<u16>> {
    let mut segs = split_env(block);
    let mut changed = false;
    for entry in entries {
        let name = entry.name().as_str();
        let found = segs.iter().position(|seg| env_name_matches(seg, name));
        let Some(value) = entry.value() else {
            if let Some(i) = found {
                segs.remove(i);
                changed = true;
            }
            continue;
        };
        let mut new_seg: Vec<u16> = name.encode_utf16().collect();
        new_seg.push(u16::from(b'='));
        new_seg.extend(value.encode_utf16());
        match found {
            Some(i) if segs.get(i) == Some(&new_seg) => {}
            Some(i) => {
                if let Some(slot) = segs.get_mut(i) {
                    *slot = new_seg;
                    changed = true;
                }
            }
            None => {
                segs.push(new_seg);
                changed = true;
            }
        }
    }
    if !changed {
        return None;
    }
    let mut out = Vec::new();
    for seg in &segs {
        out.extend_from_slice(seg);
        out.push(0);
    }
    out.push(0);
    Some(out)
}

/// The UTF-16 unit `u` in lower case when it is an ASCII capital letter.
pub const fn to_lower_u16(u: u16) -> u16 {
    if u >= b'A' as u16 && u <= b'Z' as u16 {
        u | 0x20
    } else {
        u
    }
}

const QUOTE: u16 = b'"' as u16;
const BACKSLASH: u16 = b'\\' as u16;

/// Whether `u` separates arguments outside quotes.
const fn is_blank(u: u16) -> bool {
    u == b' ' as u16 || u == b'\t' as u16
}

/// The arguments of a command line after the program name.
///
/// The program name ends at the first blank outside quotes and takes no
/// backslash escapes, so a quoted path that ends in a backslash ends at its
/// closing quote.
fn args_after_program(cmdline: &[u16]) -> Vec<Vec<u16>> {
    let mut units = cmdline.iter().copied().peekable();
    let mut quoted = false;
    while let Some(u) = units.next_if(|&u| quoted || !is_blank(u)) {
        if u == QUOTE {
            quoted = !quoted;
        }
    }
    split_args(units)
}

/// Split text into arguments by the rules of the Microsoft C runtime:
/// blanks outside quotes separate, quotes group, `""` inside quotes is a
/// quote, and backslashes escape only a quote (`2n` backslashes before a
/// quote are `n` backslashes and a grouping quote, `2n+1` are `n` and a
/// literal quote).
fn split_args(mut units: Peekable<impl Iterator<Item = u16>>) -> Vec<Vec<u16>> {
    let mut args = Vec::new();
    loop {
        while units.next_if(|&u| is_blank(u)).is_some() {}
        if units.peek().is_none() {
            return args;
        }
        let mut arg = Vec::new();
        let mut quoted = false;
        while let Some(u) = units.next_if(|&u| quoted || !is_blank(u)) {
            if u == BACKSLASH {
                let mut count: usize = 1;
                while units.next_if_eq(&BACKSLASH).is_some() {
                    count = count.saturating_add(1);
                }
                if units.peek() == Some(&QUOTE) {
                    arg.extend(repeat_n(BACKSLASH, count / 2));
                    if !count.is_multiple_of(2) {
                        units.next();
                        arg.push(QUOTE);
                    }
                } else {
                    arg.extend(repeat_n(BACKSLASH, count));
                }
            } else if u == QUOTE {
                if quoted && units.next_if_eq(&QUOTE).is_some() {
                    arg.push(QUOTE);
                } else {
                    quoted = !quoted;
                }
            } else {
                arg.push(u);
            }
        }
        args.push(arg);
    }
}

/// Split an environment block into its `NAME=value` segments, dropping the
/// terminating NULs.
fn split_env(block: &[u16]) -> Vec<Vec<u16>> {
    let mut segs = Vec::new();
    let mut cur = Vec::new();
    for &u in block {
        if u == 0 {
            if cur.is_empty() {
                break;
            }
            segs.push(std::mem::take(&mut cur));
        } else {
            cur.push(u);
        }
    }
    segs
}

/// Whether an env segment's name equals `name` case-insensitively, skipping
/// the `=C:` drive entries.
fn env_name_matches(seg: &[u16], name: &str) -> bool {
    if seg.first() == Some(&u16::from(b'=')) {
        return false;
    }
    let seg_name = seg.split(|&u| u == u16::from(b'=')).next().unwrap_or(seg);
    let want: Vec<u16> = name.encode_utf16().map(to_lower_u16).collect();
    seg_name.len() == want.len()
        && seg_name
            .iter()
            .map(|&u| to_lower_u16(u))
            .eq(want.iter().copied())
}

#[cfg(test)]
mod tests;
