//! Reads what the mullion suite runs and what Mullion's `tests/run.py`
//! prints.
//!
//! The tests are those of the tree `bin/build-mullion-tests.sh` built
//! ([`parse_list`]); run.py's output ([`parse_report`]) gives the runner's
//! outcomes ([`outcome`]).
//!
//! run.py runs each test it is given once per GPU family it is given, and
//! prints, all on stdout:
//!
//! - a line per result, `<family> <verdict> <name> <seconds> s <said>`,
//!   with `kept` for the seconds of a result it took from its cache, which
//!   the runner turns off (`--fresh`); a failed result is followed by lines
//!   indented by 17 spaces, which say why;
//! - a table of the verdicts, a row per test;
//! - `<n> tests not run: <reason> (<name>, ...); ...` when it ran some tests
//!   not at all, such as one whose shader compiler the prefix lacks;
//! - `<p> passed, <f> failed, <s> skipped; logs in <dir>` once it ran them
//!   all, the log of each result being `<dir>/<name>.<family>.0.txt`;
//! - then the comparison with Mullion's own list of known failures, which
//!   the runner leaves to its baselines.
//!
//! A family is `native`, the GPU's own, or `native-metal3`, Direct3D 12
//! without Metal 4, which run.py runs only for the tests that load
//! Direct3D 12. Each family is a unit of the suite, spelled as a C name
//! ([`unit_of`]).

use std::path::{Path, PathBuf};

use crate::{
    model::is_ident,
    outcome::{Outcome, Status},
};

/// The families run.py runs by default, in its order.
pub const FAMILIES: [&str; 2] = ["native", "native-metal3"];

/// The unit of the family `family`: its name with `_` for `-`.
#[must_use]
pub fn unit_of(family: &str) -> String {
    family.replace('-', "_")
}

/// The family of the unit `unit`, one of [`FAMILIES`].
#[must_use]
pub fn family_of(unit: &str) -> Option<&'static str> {
    FAMILIES.into_iter().find(|family| unit_of(family) == unit)
}

/// The `dxgi_` tests the suite runs: they test the D3D12 queues of a swap
/// chain and its release, which are Mullion's part of a swap chain that
/// DXMT's DXGI makes.
const DXGI_TESTS: [&str; 2] = ["dxgi_replace", "dxgi_resize_queues"];

/// One test of the tree, a line of its `TESTS`.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Listed {
    /// Its name in meson, a C name.
    pub name: String,
    /// How long run.py lets it run, in seconds.
    pub timeout: u64,
    /// Its program.
    pub program: String,
}

impl Listed {
    /// Whether it runs in Wine: run.py runs a `.exe` in the Wine it is
    /// given, anything else on the host.
    #[must_use]
    pub fn runs_in_wine(&self) -> bool {
        Path::new(&self.program)
            .extension()
            .is_some_and(|extension| extension.eq_ignore_ascii_case("exe"))
    }

    /// Whether the mullion suite runs it: in Wine, and not for the D3D10,
    /// D3D11 or DXGI of Mullion, which its name starts with. The bundle has
    /// only Mullion's D3D12, on DXMT's DXGI, so those tests would test DXMT
    /// against what Mullion promises. `dxgi_replace` and
    /// `dxgi_resize_queues` stay: they test its D3D12 queues.
    #[must_use]
    pub fn in_suite(&self) -> bool {
        self.runs_in_wine()
            && (DXGI_TESTS.contains(&self.name.as_str())
                || !["d3d10_", "d3d11_", "dxgi_"]
                    .iter()
                    .any(|api| self.name.starts_with(api)))
    }

    /// The file name of its program, which the `compatdb:` block of its
    /// process names.
    #[must_use]
    pub fn file_name(&self) -> &str {
        self.program
            .rsplit_once('/')
            .map_or(self.program.as_str(), |(_, name)| name)
    }
}

/// The tests of a `TESTS` text, a line `<name> <timeout> <program>` each.
///
/// # Errors
///
/// Returns `line <n>: <message>` for a name that is no C name, a timeout
/// that is no number, a missing program, and a name given twice, and a
/// message for a text without a test.
pub fn parse_list(text: &str) -> Result<Vec<Listed>, String> {
    let mut tests: Vec<Listed> = Vec::new();
    for (index, line) in text.lines().enumerate() {
        let at = |message: String| format!("line {}: {message}", index + 1);
        let mut fields = line.splitn(3, ' ');
        let (Some(name), Some(timeout), Some(program)) =
            (fields.next(), fields.next(), fields.next())
        else {
            return Err(at(format!("{line:?} is not <name> <timeout> <program>")));
        };
        if !is_ident(name) {
            return Err(at(format!("the name {name:?} is not a C name")));
        }
        let timeout = timeout
            .parse()
            .map_err(|_| at(format!("the timeout {timeout:?} is not a number")))?;
        if program.is_empty() {
            return Err(at(format!("{name} has no program")));
        }
        if tests.iter().any(|test| test.name == name) {
            return Err(at(format!("{name} is listed twice")));
        }
        tests.push(Listed {
            name: name.to_owned(),
            timeout,
            program: program.to_owned(),
        });
    }
    if tests.is_empty() {
        return Err(String::from("no test is listed"));
    }
    Ok(tests)
}

/// What run.py made of a test.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Verdict {
    Passed,
    Failed,
    Skipped,
}

impl Verdict {
    fn parse(text: &str) -> Option<Self> {
        match text {
            "passed" => Some(Self::Passed),
            "failed" => Some(Self::Failed),
            "skipped" => Some(Self::Skipped),
            _ => None,
        }
    }
}

/// One result line.
#[derive(Clone, PartialEq, Debug)]
pub struct TestResult {
    pub family: String,
    pub verdict: Verdict,
    pub name: String,
    /// How long it ran, `None` for a result run.py kept from an earlier run.
    pub seconds: Option<f64>,
    /// What run.py says of it: what the test said last, or why it failed.
    pub said: String,
}

/// What one run of run.py printed.
#[derive(Clone, PartialEq, Debug)]
pub struct Report {
    /// The result lines, in the order run.py printed them.
    pub results: Vec<TestResult>,
    /// The tests it did not run, each with why.
    pub not_run: Vec<(String, String)>,
    /// The directory of the logs of the results.
    pub logs: PathBuf,
}

impl Report {
    /// The log of the result of `name` as `family`.
    #[must_use]
    pub fn log(&self, name: &str, family: &str) -> PathBuf {
        self.logs.join(format!("{name}.{family}.0.txt"))
    }
}

/// Read what run.py printed on stdout.
///
/// # Errors
///
/// Returns a message when it printed no totals line, which it prints once
/// it ran every test, when the totals do not count the result lines read,
/// when the count of tests not run is not that of the names its line gives,
/// and when it printed a result of a family that is not in [`FAMILIES`]
/// (a result line is one that starts with a family).
pub fn parse_report(stdout: &str) -> Result<Report, String> {
    let (results, not_run, totals) = read_lines(stdout)?;
    let Some((counts, logs)) = totals else {
        return Err(String::from(
            "run.py printed no `<n> passed, <n> failed, <n> skipped; logs in <dir>` line: it did \
             not run every test",
        ));
    };
    for (verdict, count) in [Verdict::Passed, Verdict::Failed, Verdict::Skipped]
        .into_iter()
        .zip(counts)
    {
        let read = results.iter().filter(|r| r.verdict == verdict).count();
        if read != count {
            return Err(format!(
                "run.py counts {count} results {verdict:?}, but {read} such result lines were read"
            ));
        }
    }
    Ok(Report {
        results,
        not_run,
        logs,
    })
}

/// Read what a run.py that was ended before its report printed on stdout:
/// the result lines it printed, with its logs in `logs`.
///
/// # Errors
///
/// Returns a message for a malformed result line, as [`parse_report`] does.
pub fn parse_partial(stdout: &str, logs: &Path) -> Result<Report, String> {
    let (results, not_run, _) = read_lines(stdout)?;
    Ok(Report {
        results,
        not_run,
        logs: logs.to_path_buf(),
    })
}

/// The totals of a totals line: the counts of passed, failed and skipped
/// results, and the directory of the logs.
type Totals = ([usize; 3], PathBuf);

/// What [`read_lines`] reads: the results, the tests not run with why, and
/// the totals.
type Lines = (Vec<TestResult>, Vec<(String, String)>, Option<Totals>);

/// The result lines, the tests not run and the totals line of run.py's
/// stdout.
fn read_lines(stdout: &str) -> Result<Lines, String> {
    let mut results = Vec::new();
    let mut not_run = Vec::new();
    let mut totals = None;
    for line in stdout.lines() {
        if let Some(result) = parse_result(line)? {
            results.push(result);
        } else if let Some(names) = parse_not_run(line)? {
            not_run.extend(names);
        } else if let Some(found) = parse_totals(line) {
            totals = Some(found);
        }
    }
    Ok((results, not_run, totals))
}

/// The result of a result line: one that starts with a family of
/// [`FAMILIES`] and a verdict. `None` for another line, such as a row of
/// the table, which starts with a test's name, or one of the lines that
/// say why a test failed, which start with spaces.
///
/// # Errors
///
/// Returns a message for a line that starts with a family and a verdict but
/// has no name, time and `s` after them.
fn parse_result(line: &str) -> Result<Option<TestResult>, String> {
    let mut rest = line;
    let mut word = || {
        let (token, after) = rest.split_once(' ').unwrap_or((rest, ""));
        rest = after.trim_start();
        token
    };
    let (family, verdict) = (word(), word());
    let (true, Some(verdict)) = (FAMILIES.contains(&family), Verdict::parse(verdict)) else {
        return Ok(None);
    };
    let (name, seconds, unit) = (word(), word(), word());
    let seconds = match seconds {
        "kept" => Ok(None),
        seconds => seconds.parse::<f64>().map(Some),
    };
    let (true, true, Ok(seconds)) = (is_ident(name), unit == "s", seconds) else {
        return Err(format!(
            "not `<family> <verdict> <name> <seconds> s <said>`: {line:?}"
        ));
    };
    Ok(Some(TestResult {
        family: family.to_owned(),
        verdict,
        name: name.to_owned(),
        seconds,
        said: rest.to_owned(),
    }))
}

/// The names of a line `<n> tests not run: <reason> (<names>); ...`, each
/// with its reason, or `None` for another line.
fn parse_not_run(line: &str) -> Result<Option<Vec<(String, String)>>, String> {
    let Some((count, parts)) = line.split_once(" tests not run: ") else {
        return Ok(None);
    };
    let Ok(count) = count.parse::<usize>() else {
        return Ok(None);
    };
    let mut names = Vec::new();
    for part in parts.split("; ") {
        let Some((reason, listed)) = part
            .strip_suffix(')')
            .and_then(|part| part.rsplit_once(" ("))
        else {
            return Err(format!("{part:?} is not `<reason> (<names>)`: {line:?}"));
        };
        for name in listed.split(", ") {
            if !is_ident(name) {
                return Err(format!("{name:?} is not a test name: {line:?}"));
            }
            names.push((name.to_owned(), reason.to_owned()));
        }
    }
    if names.len() != count {
        return Err(format!(
            "run.py did not run {count} tests, but its line names {}: {line:?}",
            names.len()
        ));
    }
    Ok(Some(names))
}

/// The counts and the log directory of a line `<p> passed, <f> failed,
/// <s> skipped; logs in <dir>`.
fn parse_totals(line: &str) -> Option<([usize; 3], PathBuf)> {
    let (counts, logs) = line.split_once("; logs in ")?;
    let (passed, rest) = counts.split_once(" passed, ")?;
    let (failed, rest) = rest.split_once(" failed, ")?;
    let skipped = rest.strip_suffix(" skipped")?;
    let count = |text: &str| text.parse().ok();
    Some((
        [count(passed)?, count(failed)?, count(skipped)?],
        PathBuf::from(logs),
    ))
}

/// What a test that ended its process said of an exception it caught
/// (`tests/trace.hpp`).
const EXCEPTION: &str = "failed: exception ";

/// The outcome of a result: [`Status::Ok`] for a pass, and for a skip with
/// `skipped=1`. A failure is
///
/// - [`Status::Stall`] when the test was still running at the end of its
///   time (`still running after`);
/// - [`Status::Crash`] when it exited with another status than its last
///   word gives (`exit status`), as one that dies does, or ended on an
///   exception it caught;
/// - else [`Status::Fail`], with `failed` the `<n>` of a `failed: <n>
///   wrong` the test said, or 1, at one site.
#[must_use]
pub fn outcome(verdict: Verdict, said: &str) -> Outcome {
    let status = match verdict {
        Verdict::Passed | Verdict::Skipped => Status::Ok,
        Verdict::Failed if said.starts_with("still running after ") => Status::Stall,
        Verdict::Failed if said.starts_with("exit status ") || said.starts_with(EXCEPTION) => {
            Status::Crash
        }
        Verdict::Failed => Status::Fail,
    };
    let fail = status == Status::Fail;
    Outcome {
        status,
        failed: if fail {
            wrong_count(said).unwrap_or(1)
        } else {
            0
        },
        sites: u32::from(fail),
        todo_succeeded: 0,
        skipped: u32::from(verdict == Verdict::Skipped),
        unexplained: 0,
    }
}

/// The outcome of a test run.py did not run: [`Status::NotReached`], since it
/// tests nothing.
#[must_use]
pub const fn not_run() -> Outcome {
    Outcome {
        status: Status::NotReached,
        failed: 0,
        sites: 0,
        todo_succeeded: 0,
        skipped: 0,
        unexplained: 0,
    }
}

/// Whether run.py left a test out for a reason of the Wine, not of the test.
///
/// The reasons are a Wine that runs no programs of the test's
/// architecture (`the Wine runs no <machine> programs`), and one macOS
/// will not run (`no Wine runs here`). Every test is an aarch64 program
/// and every bundle runs those, so such a reason says the run cannot test
/// the tree at all.
#[must_use]
pub fn wine_unusable(why: &str) -> bool {
    why == "no Wine runs here"
        || why
            .strip_prefix("the Wine runs no ")
            .is_some_and(|rest| rest.ends_with(" programs"))
}

/// The `<n>` of a `failed: <n> wrong ...` text, at least 1.
fn wrong_count(said: &str) -> Option<u32> {
    let rest = said.strip_prefix("failed: ")?;
    let digits = rest.bytes().take_while(u8::is_ascii_digit).count();
    rest[digits..].strip_prefix(" wrong")?;
    rest[..digits].parse().ok().map(|count: u32| count.max(1))
}

#[cfg(test)]
mod tests;
