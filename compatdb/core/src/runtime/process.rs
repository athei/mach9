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

/// The Chromium switches whose value is a comma-separated list of feature
/// names, which [`append_cmdline`] merges into the list the command line
/// already gives instead of appending them as text.
///
/// Chromium takes the last occurrence of a switch, so a second
/// `--disable-features` appended as text would undo the list the program
/// passed (a Tauri app passes one to WebView2), and in a child process the
/// list its parent passed on.
pub const FEATURE_LIST_SWITCHES: [&str; 2] = ["disable-features", "enable-features"];

/// Append each text to the command line unless the command line already
/// holds it.
///
/// The command line holds a text when the text's arguments occur in a row,
/// in that order, among the arguments after the program name, compared
/// case-sensitively. Both are split as the Microsoft C runtime splits a
/// command line, so quoting and the spaces between arguments do not matter,
/// and a text that is only part of a longer argument is not held. The test
/// looks only at the command line the process started with, so a Chromium
/// `--type=` child, which inherits its parent's switches, stays as it is.
/// Texts that are not feature lists never hold each other back, so a value
/// that repeats is appended each time.
///
/// A text goes in before a `--` argument, where Chromium and getopt stop
/// reading switches, and at the end when there is none.
///
/// A text that is one of the [`FEATURE_LIST_SWITCHES`] alone, such as
/// `--disable-features=A,B`, adds its features to that switch's list
/// instead. The list is the value of the switch's last occurrence, as
/// Chromium reads it: switches end at a `--` argument, a switch starts with
/// `--`, `-` or `/`, and its name has no case. An entry names a feature by
/// its text before a `<` (a field trial) and, in `--enable-features`, before
/// a `:` (parameters), compared case-sensitively. A leading `*` is part of
/// that key: `*A` asks for A's default state and does not name the override
/// `A`. The text is held when the list has an entry under each of its keys.
/// Otherwise the switch is appended again with the missing entries first
/// and the list after them: Chromium keeps the first entry for a feature,
/// so the text's entries win, and the rest of the list stays. A later text
/// for the same switch adds to that one.
///
/// Nothing is appended to a Chromium crashpad handler
/// ([`is_crashpad_handler`]). Returns `None` when nothing changed.
#[must_use]
pub fn append_cmdline(cmdline: &[u16], appends: &[impl AsRef<str>]) -> Option<Vec<u16>> {
    append_cmdline_each(cmdline, appends).0
}

/// [`append_cmdline`], also saying for each text whether it was appended.
///
/// A text is not appended when the command line already holds it, when it
/// has no argument (empty or only blanks), when it is a feature list switch
/// without a feature name, or when the process is a crashpad handler.
#[must_use]
pub fn append_cmdline_each(
    cmdline: &[u16],
    appends: &[impl AsRef<str>],
) -> (Option<Vec<u16>>, Vec<bool>) {
    let (starts, held): (Vec<usize>, Vec<Vec<u16>>) =
        args_after_program(cmdline).into_iter().unzip();
    if crashpad_handler(&held) {
        return (None, vec![false; appends.len()]);
    }
    let mut lists = FEATURE_LIST_SWITCHES.map(|_| None);
    for arg in chromium_switches(&held) {
        if let Some((index, value)) = feature_list_switch(arg)
            && let Some(list) = lists.get_mut(index)
        {
            *list = Some(value.to_vec());
        }
    }
    let mut added = Vec::new();
    let mut appended = Vec::with_capacity(appends.len());
    for text in appends {
        let text = text.as_ref();
        let wanted = split_text(text);
        if let [arg] = wanted.as_slice()
            && let Some((index, value)) = feature_list_switch(arg)
            && let (Some(list), Some(name)) =
                (lists.get_mut(index), FEATURE_LIST_SWITCHES.get(index))
        {
            let Some(merged) = merge_feature_list(name, list.as_deref(), value) else {
                appended.push(false);
                continue;
            };
            let mut switch: Vec<u16> = format!("--{name}=").encode_utf16().collect();
            switch.extend_from_slice(&merged);
            added.push(u16::from(b' '));
            added.extend(quote_arg(&switch));
            *list = Some(merged);
            appended.push(true);
            continue;
        }
        if wanted.is_empty() || held.windows(wanted.len()).any(|run| run == wanted) {
            appended.push(false);
            continue;
        }
        added.push(u16::from(b' '));
        added.extend(text.encode_utf16());
        appended.push(true);
    }
    if added.is_empty() {
        return (None, appended);
    }
    let terminator = held
        .iter()
        .position(|arg| is_terminator(arg))
        .and_then(|index| starts.get(index))
        .and_then(|&at| cmdline.split_at_checked(at));
    let out = match terminator {
        Some((switches, rest)) => {
            let mut out = trim_end_blanks(switches).to_vec();
            out.extend(added);
            out.push(u16::from(b' '));
            out.extend_from_slice(rest);
            out
        }
        None => [cmdline, &added].concat(),
    };
    (Some(out), appended)
}

/// Whether `cmdline` starts a Chromium crashpad handler: the last `--type`
/// switch says `crashpad-handler`.
///
/// [`append_cmdline`] appends nothing to it. A rule cannot match the
/// handler apart from its program, since both are the same exe, but none
/// of a rule's arguments is for it: the handler reads its own options with
/// getopt and exits at one it does not know, such as any Chromium switch,
/// and it runs without a sandbox, so it needs no `--no-sandbox` either.
#[must_use]
pub fn is_crashpad_handler(cmdline: &[u16]) -> bool {
    let args: Vec<Vec<u16>> = args_after_program(cmdline)
        .into_iter()
        .map(|(_, arg)| arg)
        .collect();
    crashpad_handler(&args)
}

/// [`is_crashpad_handler`] on the arguments after the program name.
fn crashpad_handler(args: &[Vec<u16>]) -> bool {
    let handler: Vec<u16> = "crashpad-handler".encode_utf16().collect();
    chromium_switches(args)
        .filter_map(chromium_switch)
        .filter(|(name, _)| is_switch(name, "type"))
        .last()
        .is_some_and(|(_, value)| value == handler.as_slice())
}

/// The arguments Chromium reads switches from: those before a `--`
/// argument, which ends the switches.
fn chromium_switches(args: &[Vec<u16>]) -> impl Iterator<Item = &[u16]> {
    args.iter()
        .map(Vec::as_slice)
        .take_while(|arg| !is_terminator(arg))
}

/// Whether `arg` is `--`, which ends the switches.
fn is_terminator(arg: &[u16]) -> bool {
    arg == [u16::from(b'-'), u16::from(b'-')]
}

/// The name and value of `arg` as a Chromium switch on Windows: `--`, `-` or
/// `/`, then the name, then `=` and the value, or nothing for an empty
/// value.
fn chromium_switch(arg: &[u16]) -> Option<(&[u16], &[u16])> {
    let rest = ["--", "-", "/"]
        .iter()
        .find_map(|prefix| strip_ascii_prefix(arg, prefix))?;
    match rest.iter().position(|&u| u == u16::from(b'=')) {
        Some(at) => Some((rest.get(..at)?, rest.get(at.saturating_add(1)..)?)),
        None => Some((rest, &[])),
    }
}

/// Whether the switch name `name` is `switch`, which is in lower case:
/// switch names have no case on Windows.
fn is_switch(name: &[u16], switch: &str) -> bool {
    name.len() == switch.len()
        && name
            .iter()
            .map(|&u| to_lower_u16(u))
            .eq(switch.encode_utf16())
}

/// The index in [`FEATURE_LIST_SWITCHES`] and the value of `arg` when it is
/// one of those switches.
fn feature_list_switch(arg: &[u16]) -> Option<(usize, &[u16])> {
    let (name, value) = chromium_switch(arg)?;
    let index = FEATURE_LIST_SWITCHES
        .iter()
        .position(|switch| is_switch(name, switch))?;
    Some((index, value))
}

/// `arg` without `prefix`, an ASCII string, when it starts with it.
fn strip_ascii_prefix<'a>(arg: &'a [u16], prefix: &str) -> Option<&'a [u16]> {
    let prefix: Vec<u16> = prefix.encode_utf16().collect();
    arg.strip_prefix(prefix.as_slice())
}

/// The entries of a feature list, split at `,` and trimmed of blanks, the
/// empty ones dropped.
fn feature_entries(list: &[u16]) -> impl Iterator<Item = &[u16]> {
    list.split(|&u| u == u16::from(b','))
        .map(trim_blanks)
        .filter(|entry| !entry.is_empty())
}

/// `units` without the blanks at its start and end.
fn trim_blanks(units: &[u16]) -> &[u16] {
    let start = units
        .iter()
        .position(|&u| !is_blank(u))
        .unwrap_or(units.len());
    trim_end_blanks(units.get(start..).unwrap_or(&[]))
}

/// `units` without the blanks at its end.
fn trim_end_blanks(units: &[u16]) -> &[u16] {
    let end = units
        .iter()
        .rposition(|&u| !is_blank(u))
        .map_or(0, |last| last.saturating_add(1));
    units.get(..end).unwrap_or(&[])
}

/// The key Chromium registers an entry of the list of `switch` under: the
/// entry up to a `<` (field trial) and, for `enable-features`, a `:`
/// (parameters), since `--disable-features` takes no parameters. A leading
/// `*` stays in the key: `FeatureList` reads `*A` as "A in its default
/// state", which is not the override `A`.
fn feature_key<'a>(switch: &str, entry: &'a [u16]) -> &'a [u16] {
    let params = switch == "enable-features";
    let end = entry
        .iter()
        .position(|&u| u == u16::from(b'<') || (params && u == u16::from(b':')))
        .unwrap_or(entry.len());
    entry.get(..end).unwrap_or(entry)
}

/// The entries of `adds` that `current` has no entry for, followed by
/// `current`, as the list of `switch`; `None` when there is no such entry.
///
/// `FeatureList` keeps the first entry it registers for a feature, so the
/// added entries go first to win over one the list has under another key,
/// such as `*A` for `A`.
fn merge_feature_list(switch: &str, current: Option<&[u16]>, adds: &[u16]) -> Option<Vec<u16>> {
    let current: Vec<&[u16]> = feature_entries(current.unwrap_or(&[])).collect();
    let mut merged: Vec<&[u16]> = Vec::new();
    for entry in feature_entries(adds) {
        let key = feature_key(switch, entry);
        if !current
            .iter()
            .chain(&merged)
            .any(|have| feature_key(switch, have) == key)
        {
            merged.push(entry);
        }
    }
    if merged.is_empty() {
        return None;
    }
    merged.extend(current);
    Some(merged.join(&u16::from(b',')))
}

/// `arg` quoted for a command line, so that the C runtime splits it back
/// into the same argument: as it is when it has no blank or quote and is not
/// empty, else in quotes with each quote and the backslashes before a quote
/// escaped.
fn quote_arg(arg: &[u16]) -> Vec<u16> {
    if !arg.is_empty() && !arg.iter().any(|&u| is_blank(u) || u == QUOTE) {
        return arg.to_vec();
    }
    let mut out = vec![QUOTE];
    let mut backslashes: usize = 0;
    for &u in arg {
        if u == BACKSLASH {
            backslashes = backslashes.saturating_add(1);
            continue;
        }
        if u == QUOTE {
            out.extend(repeat_n(
                BACKSLASH,
                backslashes.saturating_mul(2).saturating_add(1),
            ));
        } else {
            out.extend(repeat_n(BACKSLASH, backslashes));
        }
        backslashes = 0;
        out.push(u);
    }
    out.extend(repeat_n(BACKSLASH, backslashes.saturating_mul(2)));
    out.push(QUOTE);
    out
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

/// The arguments of a command line after the program name, each with the
/// index in `cmdline` of its first unit.
///
/// The program name ends at the first blank outside quotes and takes no
/// backslash escapes, so a quoted path that ends in a backslash ends at its
/// closing quote.
fn args_after_program(cmdline: &[u16]) -> Vec<(usize, Vec<u16>)> {
    let mut units = cmdline.iter().copied().enumerate().peekable();
    let mut quoted = false;
    while let Some((_, u)) = units.next_if(|&(_, u)| quoted || !is_blank(u)) {
        if u == QUOTE {
            quoted = !quoted;
        }
    }
    split_args(units)
}

/// The arguments of `text`, split as [`split_args`] splits them.
fn split_text(text: &str) -> Vec<Vec<u16>> {
    split_args(text.encode_utf16().enumerate().peekable())
        .into_iter()
        .map(|(_, arg)| arg)
        .collect()
}

/// Split indexed units into arguments by the rules of the Microsoft C
/// runtime: blanks outside quotes separate, quotes group, `""` inside quotes
/// is a quote, and backslashes escape only a quote (`2n` backslashes before
/// a quote are `n` backslashes and a grouping quote, `2n+1` are `n` and a
/// literal quote). Each argument comes with the index of its first unit.
fn split_args(mut units: Peekable<impl Iterator<Item = (usize, u16)>>) -> Vec<(usize, Vec<u16>)> {
    let mut args = Vec::new();
    loop {
        while units.next_if(|&(_, u)| is_blank(u)).is_some() {}
        let Some(&(start, _)) = units.peek() else {
            return args;
        };
        let mut arg = Vec::new();
        let mut quoted = false;
        while let Some((_, u)) = units.next_if(|&(_, u)| quoted || !is_blank(u)) {
            if u == BACKSLASH {
                let mut count: usize = 1;
                while units.next_if(|&(_, u)| u == BACKSLASH).is_some() {
                    count = count.saturating_add(1);
                }
                if units.peek().is_some_and(|&(_, u)| u == QUOTE) {
                    arg.extend(repeat_n(BACKSLASH, count / 2));
                    if !count.is_multiple_of(2) {
                        units.next();
                        arg.push(QUOTE);
                    }
                } else {
                    arg.extend(repeat_n(BACKSLASH, count));
                }
            } else if u == QUOTE {
                if quoted && units.next_if(|&(_, u)| u == QUOTE).is_some() {
                    arg.push(QUOTE);
                } else {
                    quoted = !quoted;
                }
            } else {
                arg.push(u);
            }
        }
        args.push((start, arg));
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
