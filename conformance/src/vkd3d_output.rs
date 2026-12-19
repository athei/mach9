//! Reads the output of vkd3d-proton's d3d12 test program, the
//! vkd3d-proton suite: the run of one test function ([`parse_run`]) or the
//! list of them ([`parse_listing`]).
//!
//! The formats are those of `include/private/vkd3d_test.h` and
//! `tests/d3d12_crosstest.h` in vkd3d-proton, all on stdout:
//!
//! - `--list-tests` prints each test function's name on a line of its own
//!   and exits with 0 before any test runs (`parse_args`).
//! - `VKD3D_TEST_MATCH=<name>` runs only the function `<name>`
//!   (`vkd3d_run_test`), between `<unit>: ======== <name> begin ========`
//!   and `<unit>: ======== <name> end ==========`, which
//!   `VKD3D_TEST_DEBUG` 1, the default, prints.
//! - A check prints `<name>:<line><context>: <type><message>`, where the
//!   context is empty or `:` and text, and the types are `Test failed: `,
//!   `Todo succeeded: `, `Test skipped: `, `Todo: `, `Bug: ` and `Fixed
//!   bug: `.
//! - `main` ends with `<unit>: <n> tests executed (<f> failures, <t>
//!   successful todo, <s> skipped, <x> todo, <b> bugs).` and returns 1 when
//!   it counted a failure, else 0. Neither a todo success nor a bug counts
//!   as a failure there.
//!
//! The program starts no child processes, so its output is one process's.
//! A check message without its own newline runs into the next line, as in
//! Wine's tests, and the summary still counts its failure, which
//! [`parse_run`] keeps as [`Outcome::unexplained`].

use std::collections::BTreeSet;

use crate::{
    model::is_ident,
    outcome::{Key, Outcome, Status},
    output::{Crash, Ending, Run},
};

/// The check types [`parse_run`] counts, as they follow `<line><context>`.
const FAILED: &str = ": Test failed: ";
const TODO_SUCCEEDED: &str = ": Todo succeeded: ";
const SKIPPED: &str = ": Test skipped: ";

/// The check types [`parse_run`] does not count, which only end the search
/// for a type in a line.
const TODO: &str = ": Todo: ";
const BUG: &str = ": Bug: ";
const FIXED_BUG: &str = ": Fixed bug: ";

/// Test functions whose name holds this run for minutes by design and are
/// left out of a listing, as vkd3d-proton's `tests/test-runner.sh` leaves
/// them out unless asked.
const STRESS: &str = "stress";

/// The test functions of a `--list-tests` run, in order, without the stress
/// tests, whose name holds `stress`.
///
/// # Errors
///
/// Returns a message when the program did not exit with 0, printed a line
/// that is no C name, or printed no name.
pub fn parse_listing(stdout: &str, ending: Ending) -> Result<Vec<String>, String> {
    if ending != Ending::Exited(0) {
        return Err(format!(
            "the listing ended with {ending:?}, not with exit code 0"
        ));
    }
    let mut names = Vec::new();
    for line in stdout.split('\n') {
        let line = line.strip_suffix('\r').unwrap_or(line);
        if line.is_empty() {
            continue;
        }
        if !is_ident(line) {
            return Err(format!(
                "the listing printed {line:?}, which is no test function"
            ));
        }
        if !line.contains(STRESS) && !names.iter().any(|known| known == line) {
            names.push(line.to_owned());
        }
    }
    if names.is_empty() {
        return Err(String::from("the listing printed no test function"));
    }
    Ok(names)
}

/// Read the output of the run of `key` of `unit`, whose process ended as
/// `ending`. `stdout` is the program's standard output, decoded lossily.
///
/// The status, in this order:
///
/// - [`Status::Stall`] for [`Ending::Stalled`];
/// - [`Status::Crash`] when the process died by a signal, printed no
///   summary, or exited with another code than its summary gives: 1 with a
///   failure, else 0;
/// - [`Status::NotReached`] for a function key without its `begin` line;
/// - [`Status::Fail`] for a `Test failed:` line, or a summary with more
///   failures than such lines;
/// - [`Status::Ok`].
///
/// `sites` counts the distinct function and line pairs of the failures,
/// `skipped` is the summary's count, and `unexplained` the failures the
/// summary counts beyond the failure lines.
#[must_use]
pub fn parse_run(stdout: &str, unit: &str, key: &Key, ending: Ending) -> Run {
    let mut failed = 0u32;
    let mut sites = BTreeSet::new();
    let mut todo_succeeded = 0u32;
    let mut skip_lines = 0u32;
    let mut summary = None;
    let mut started = false;
    let begin_line = match key {
        Key::Whole => None,
        Key::Function(name) => Some(format!("{unit}: ======== {name} begin ========")),
    };
    for line in stdout.split('\n') {
        let line = line.strip_suffix('\r').unwrap_or(line);
        if begin_line.as_deref() == Some(line) {
            started = true;
        } else if let Some(found) = parse_summary(line, unit) {
            summary = Some(found);
        } else if let Some((function, number, kind)) = check(line) {
            match kind {
                FAILED => {
                    failed += 1;
                    sites.insert((function, number));
                }
                TODO_SUCCEEDED => todo_succeeded += 1,
                _ => skip_lines += 1,
            }
        }
    }
    let crash = match ending {
        Ending::Stalled => None,
        Ending::Signaled(signal) => Some(Crash::Signal(signal)),
        Ending::Exited(code) => match summary {
            None => Some(Crash::NoSummary),
            Some(Summary { failures, .. }) if code != i32::from(failures > 0) => {
                Some(Crash::ExitCode { code, failures })
            }
            Some(_) => None,
        },
    };
    let unexplained = summary.map_or(0, |summary| summary.failures.saturating_sub(failed));
    let status = if matches!(ending, Ending::Stalled) {
        Status::Stall
    } else if crash.is_some() {
        Status::Crash
    } else if matches!(key, Key::Function(_)) && !started {
        Status::NotReached
    } else if failed > 0 || unexplained > 0 {
        Status::Fail
    } else {
        Status::Ok
    };
    Run {
        outcome: Outcome {
            status,
            failed,
            sites: u32::try_from(sites.len()).unwrap_or(u32::MAX),
            todo_succeeded,
            skipped: summary.map_or(skip_lines, |summary| summary.skipped),
            unexplained,
        },
        crash,
        root: None,
    }
}

/// The counts of a summary line.
#[derive(Clone, Copy)]
struct Summary {
    failures: u32,
    skipped: u32,
}

/// The summary `<unit>: <n> tests executed (<f> failures, <t> successful
/// todo, <s> skipped, <x> todo, <b> bugs).`, if `line` is one.
fn parse_summary(line: &str, unit: &str) -> Option<Summary> {
    let rest = line.strip_prefix(unit)?.strip_prefix(": ")?;
    let (_, rest) = number(rest)?;
    let (failures, rest) = number(rest.strip_prefix(" tests executed (")?)?;
    let (_, rest) = number(rest.strip_prefix(" failures, ")?)?;
    let (skipped, rest) = number(rest.strip_prefix(" successful todo, ")?)?;
    let (_, rest) = number(rest.strip_prefix(" skipped, ")?)?;
    let (_, rest) = number(rest.strip_prefix(" todo, ")?)?;
    (rest == " bugs).").then_some(Summary { failures, skipped })
}

/// The function, line and type of a check line `<name>:<line><context>:
/// <type>...`: the type [`FAILED`], [`TODO_SUCCEEDED`] or [`SKIPPED`],
/// when it is the first type after the line number. A todo or bug line is
/// none, even when its message holds the text of another type, and so is
/// a trace line.
fn check(line: &str) -> Option<(&str, u32, &'static str)> {
    let (function, rest) = line.split_once(':')?;
    if !is_ident(function) {
        return None;
    }
    let (number, rest) = number(rest)?;
    [FAILED, TODO_SUCCEEDED, SKIPPED, TODO, BUG, FIXED_BUG]
        .into_iter()
        .filter_map(|kind| rest.find(kind).map(|at| (at, kind)))
        .min()
        .filter(|&(_, kind)| [FAILED, TODO_SUCCEEDED, SKIPPED].contains(&kind))
        .map(|(_, kind)| (function, number, kind))
}

/// The decimal number at the start of `text` and the text after it.
fn number(text: &str) -> Option<(u32, &str)> {
    let digits = text.bytes().take_while(u8::is_ascii_digit).count();
    let value = text[..digits].parse().ok()?;
    Some((value, &text[digits..]))
}

#[cfg(test)]
mod tests;
