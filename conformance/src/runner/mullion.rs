//! The mullion suite in the runner
//! ([`Program::Mullion`](crate::model::Program::Mullion)): Mullion's
//! `tests/run.py` runs its tests in batches of at most [`BATCH`], and each
//! result it prints becomes the outcome of a key
//! ([`crate::mullion_output`]).
//!
//! A run of run.py ([`run_py_args`]) gets the session's prefix and the
//! bundle as its Wine, `--no-install`, so the tests load the bundle's
//! Mullion that the `--dxgi dxmt-mullion` rule gives them, `--fresh`, so it takes
//! no result from its cache, and `--compilers` with the cache of
//! Microsoft's shader compilers ([`fetch_compilers`]). The batches of a pass
//! share one prefix, as the tests of one run of run.py do; the pass starts
//! in a fresh one, and the next suite gets one too (`fresh_prefix`).
//!
//! The tests run under Metal's API validation ([`run_py_env`]), and under its
//! shader validation only when asked to ([`ShaderValidation`]): on macOS 27
//! bugs of the latter change what correct tests read and draw (mach9 #446).
//!
//! A test run.py does not run, such as one whose compiler the prefix lacks,
//! is [`Status::NotReached`] in the unit of [`EVERY`], or of the one family
//! of a run of run.py with one: it tests nothing.
//!
//! The output of each run of run.py is kept in the suite's directory of the
//! run as `run-py.<pass>.<n>.list.log`, which `record` copies to the raw
//! logs as it does the listings of the Wine tests; run.py's log of each
//! result is copied into the key's log, with the outcome read from it. A
//! batch's outcomes go into the resume file once its run.py ended, the
//! `native_metal3` outcome of a test before its `native` one, so a test
//! with a record in the unit of [`EVERY`] is finished.

use std::{
    collections::{BTreeMap, BTreeSet},
    ffi::OsString,
    fmt::Write as _,
    fs::{self, File},
    io::{self, Read as _},
    path::{Path, PathBuf},
    process::{Command, Stdio},
    sync::atomic::Ordering,
    time::{Duration, SystemTime},
};

use super::{
    FirstPass, LegRun, Plan, PrefixUse, Ran, Runner, Runs, Skip, SkipCounts, add_run, append,
    append_log, check_expect, check_window_server, print_skipped, setup_io,
};
use crate::{
    baseline::Baseline,
    environment::DEFAULT_WINEDEBUG,
    exec::{self, Limits, Spec, Stall, Written},
    layout::{self, MullionTests},
    model::PeDir,
    mullion_output::{
        FAMILIES, Listed, Report, Verdict, family_of, not_run, outcome, parse_partial,
        parse_report, unit_of, wine_unusable,
    },
    outcome::{Key, Outcome, Status, TestId},
    output::Ending,
    resume::Pass,
    session::Failure,
};

/// How many tests one run of run.py runs at most, so an interrupted
/// invocation loses one batch at most.
pub const BATCH: usize = 40;

/// What a run of run.py may take beyond the time of its tests: its start,
/// the `reg add` in the prefix and the copies of the compilers.
pub const OVERHEAD: Duration = Duration::from_secs(120);

/// How long a test may write nothing before the runner ends run.py and
/// counts it as [`Status::Stall`].
///
/// run.py writes what a test prints into the test's log
/// ([`MullionTests::logs`]), and the tests print a `step:` line per case,
/// so a test that writes nothing for this long counts as hung. One that is
/// not hung can meet the limit too: `d3d12_attachments` writes nothing for
/// longer while Metal's validation layer releases its pipelines (mach9
/// #414). The meson timeouts run.py keeps to are 600 s for most tests, and
/// under validation some write steady steps for longer than 90 s, so the
/// time a test runs alone is no sign of a hang. run.py ends a test that
/// failed and then wrote nothing for 30 s itself, and writes the stacks it
/// samples then into its log.
pub const NO_PROGRESS: Duration = Duration::from_secs(45);

/// What run.py takes to sample the stacks of a test that outlived its
/// timeout.
pub const SAMPLING: Duration = Duration::from_secs(20);

/// What a test's log may be written beyond its timeout and [`SAMPLING`]
/// before the runner ends run.py ([`log_limit`]).
///
/// A test that keeps writing never meets [`NO_PROGRESS`], and run.py kills
/// a test past its timeout only after its sampling, which lasts until the
/// log has been quiet for 30 s, so only this ends a test that writes
/// without end.
pub const LEEWAY: Duration = Duration::from_secs(60);

/// The program that runs run.py and compilers.py, with `python3` from the
/// `PATH` of the environment.
const ENV: &str = "/usr/bin/env";

/// The `WINEDEBUG` run.py's tests start with: [`DEFAULT_WINEDEBUG`]
/// without `+seh`.
///
/// run.py writes the output of each test into a file of its own with no
/// limit, and under `+seh` a test that faults in a loop traces every
/// fault: one wrote 37 GB before run.py's timeout ended it. A test's own
/// report and Wine's `err:` lines still say how it ended.
pub const WINEDEBUG: &str = "fixme-all,+loaddll";

/// The most of run.py's log of a result that the key's log keeps.
pub const LOG_KEPT: u64 = 64 << 20;

/// The family run.py runs every test in, whose unit holds a test it did
/// not run.
pub const EVERY: &str = FAMILIES[0];

/// The family run.py runs only the tests that load Direct3D 12 in, besides
/// [`EVERY`].
pub const METAL3: &str = FAMILIES[1];

/// The `--family` of a run of run.py as every family.
///
/// run.py runs a test as the families in this order, so a test with a
/// result as [`EVERY`] already has its result as [`METAL3`], when it runs
/// as that at all ([`left_after`]).
pub const ORDER: &str = "native-metal3,native";

/// What `run --shader-validation` has Metal's shader validation check.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum ShaderValidation {
    /// Everything. A load from a shader's own constant data then reads 0
    /// and is reported in every Direct3D 12 pipeline, since Mullion builds
    /// them with `supportIndirectCommandBuffers` (Apple's FB25444916).
    Full,
    /// Everything but most accesses of device and constant memory, which
    /// leaves those loads alone. An invalid load that Metal reports "at
    /// offset N" still appears.
    NoGlobalMemory,
}

impl ShaderValidation {
    /// The value of the option, which the resume scope names too.
    #[must_use]
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Full => "full",
            Self::NoGlobalMemory => "no-global-memory",
        }
    }
}

/// Put Microsoft's shader compilers into `cache` with Mullion's
/// `tests/compilers.py` of `tests`: it downloads them once, checks their
/// SHA-256 and unpacks them, every time.
///
/// # Errors
///
/// Returns a message when compilers.py cannot start or fails.
pub fn fetch_compilers(tests: &MullionTests, cache: &Path) -> Result<(), String> {
    let script = tests.compilers_py();
    println!(
        "conformance: Microsoft's shader compilers in {}",
        cache.display()
    );
    let status = Command::new(ENV)
        .arg("python3")
        .arg(&script)
        .arg(cache)
        .stdin(Stdio::null())
        .status()
        .map_err(|e| format!("{ENV} python3 {}: {e}", script.display()))?;
    if status.success() {
        Ok(())
    } else {
        Err(format!(
            "{} {} failed ({status}): the mullion suite needs Microsoft's shader compilers",
            script.display(),
            cache.display()
        ))
    }
}

/// The arguments of `/usr/bin/env` that run run.py of `tests` over `names`.
///
/// The tests run in the Wine `wine` and the prefix `prefix`, with the
/// compilers of `compilers`, as `family`, or as every family run.py runs by
/// default for `None`, in the order [`ORDER`]; with `shader_validation`,
/// also under Metal's shader validation.
#[must_use]
pub fn run_py_args(
    tests: &MullionTests,
    wine: &Path,
    prefix: &Path,
    compilers: &Path,
    family: Option<&str>,
    shader_validation: bool,
    names: &[&str],
) -> Vec<OsString> {
    let mut args: Vec<OsString> = vec![
        OsString::from("python3"),
        tests.run_py().into_os_string(),
        OsString::from("--build"),
        tests.build().into_os_string(),
        OsString::from("--wine"),
        wine.as_os_str().to_owned(),
        OsString::from("--prefix"),
        prefix.as_os_str().to_owned(),
        OsString::from("--no-install"),
        OsString::from("--fresh"),
        OsString::from("--compilers"),
        compilers.as_os_str().to_owned(),
    ];
    if shader_validation {
        args.push(OsString::from("--validate"));
    }
    args.push(OsString::from("--family"));
    args.push(OsString::from(family.unwrap_or(ORDER)));
    args.push(OsString::from("--exact"));
    args.extend(names.iter().map(OsString::from));
    args
}

/// The environment of run.py, whose tests inherit it: the runner's `env`
/// with two changes.
///
/// - [`WINEDEBUG`] takes the place of the [`DEFAULT_WINEDEBUG`] its
///   `WINEDEBUG` starts with; the channels of `--winedebug` still follow.
/// - `MTL_DEBUG_LAYER` turns Metal's API validation on. The shader
///   validation comes with run.py's `--validate` ([`run_py_args`]), and
///   the environment only narrows what it checks to `shaders`.
#[must_use]
pub fn run_py_env(
    env: &[(OsString, OsString)],
    shaders: Option<ShaderValidation>,
) -> Vec<(OsString, OsString)> {
    let mut metal = vec![("MTL_DEBUG_LAYER", "1")];
    if shaders == Some(ShaderValidation::NoGlobalMemory) {
        metal.push(("MTL_SHADER_VALIDATION_GLOBAL_MEMORY", "0"));
    }
    let metal = metal
        .into_iter()
        .map(|(name, value)| (OsString::from(name), OsString::from(value)));
    env.iter()
        .map(|(name, value)| {
            let rest = value
                .to_str()
                .and_then(|value| value.strip_prefix(DEFAULT_WINEDEBUG))
                .filter(|_| name == "WINEDEBUG");
            let value = rest.map_or_else(
                || value.clone(),
                |rest| OsString::from(format!("{WINEDEBUG}{rest}")),
            );
            (name.clone(), value)
        })
        .chain(metal)
        .collect()
}

/// The first [`LOG_KEPT`] bytes of the file at `path`, and its size.
fn read_head(path: &Path) -> io::Result<(Vec<u8>, u64)> {
    let file = File::open(path)?;
    let size = file.metadata()?.len();
    let mut head = Vec::new();
    file.take(LOG_KEPT).read_to_end(&mut head)?;
    Ok((head, size))
}

/// The watchdog's limits of a run of run.py over `batch` as `family`.
///
/// The idle limit is [`NO_PROGRESS`], with the tests' logs watched as
/// output. The total is the timeout of every test of every family it runs
/// (every one for `None`), each with run.py's [`SAMPLING`], and
/// [`OVERHEAD`]: run.py ends a test at its timeout itself.
#[must_use]
pub fn batch_limits(batch: &[&Listed], family: Option<&str>) -> Limits {
    let families = if family.is_some() { 1 } else { FAMILIES.len() };
    let sum: Duration = batch
        .iter()
        .map(|test| Duration::from_secs(test.timeout) + SAMPLING)
        .sum();
    Limits {
        idle: NO_PROGRESS,
        total: sum * u32::try_from(families).unwrap_or(1) + OVERHEAD,
    }
}

/// One run of run.py a pass needs: a family, or every one for `None`, and
/// the tests.
pub type FamilyRun<'t> = (Option<&'static str>, Vec<&'t Listed>);

/// The runs of run.py a first pass needs.
///
/// Without `only` it is one over every test of `tests` that runs in Wine,
/// as every family, but for a test with a key in `skipped`, which the pass
/// takes from the baseline ([`super::skipped_keys`]). Such a test runs
/// alone as each family whose key is not in `skipped` and is in
/// `recorded`, the keys of the baseline, and not at all when no family is
/// left: run.py runs only the tests that load Direct3D 12 as [`METAL3`],
/// and another test run as that family alone would be a new key that did
/// not run. With `only`, there is one run per family whose unit `only`
/// selects keys of, over those tests, and `skipped` is not read: `--only`
/// runs the keys it names. The tests are in the order of `tests`, and no
/// run is empty.
///
/// # Errors
///
/// Returns a message for a selected key that is no test that runs in Wine.
pub fn first_runs<'t>(
    tests: &'t [Listed],
    only: Option<&BTreeSet<(String, Key)>>,
    skipped: &BTreeSet<(String, Key)>,
    recorded: &BTreeSet<(String, Key)>,
) -> Result<Vec<FamilyRun<'t>>, String> {
    let in_wine = || tests.iter().filter(|test| test.in_suite());
    let Some(only) = only else {
        let slot =
            |family: &str, test: &Listed| (unit_of(family), Key::Function(test.name.clone()));
        let skips = |test: &Listed| {
            FAMILIES
                .iter()
                .any(|family| skipped.contains(&slot(family, test)))
        };
        let mut runs = vec![(None, in_wine().filter(|test| !skips(test)).collect())];
        for family in FAMILIES {
            let alone = in_wine().filter(|test| {
                let key = slot(family, test);
                skips(test) && !skipped.contains(&key) && recorded.contains(&key)
            });
            runs.push((Some(family), alone.collect()));
        }
        runs.retain(|(_, tests): &FamilyRun<'_>| !tests.is_empty());
        return Ok(runs);
    };
    if let Some((unit, key)) = only
        .iter()
        .find(|(_, key)| !in_wine().any(|test| test.name == key.as_str()))
    {
        return Err(format!(
            "--only {unit}/{key}: Mullion's tests have no {key} that runs in Wine"
        ));
    }
    Ok(FAMILIES
        .into_iter()
        .filter_map(|family| {
            let unit = unit_of(family);
            let chosen: Vec<&Listed> = in_wine()
                .filter(|test| only.contains(&(unit.clone(), Key::Function(test.name.clone()))))
                .collect();
            (!chosen.is_empty()).then_some((Some(family), chosen))
        })
        .collect())
}

/// The keys of `skipped` ([`super::skipped_keys`]) on `leg` whose test is
/// one of `tests` that runs in Wine, each with its value there.
///
/// A skipped key of a test the tree no longer has is left out, so the pass
/// has no result of it and the diff finds it dropped, as without the skip.
#[must_use]
pub fn skipped_tests<'s, T>(
    skipped: &'s BTreeMap<TestId, T>,
    tests: &[Listed],
    leg: PeDir,
) -> BTreeMap<&'s TestId, &'s T> {
    skipped
        .iter()
        .filter(|(id, _)| {
            id.leg == leg
                && tests
                    .iter()
                    .any(|test| test.in_suite() && test.name == id.key.as_str())
        })
        .collect()
}

/// One outcome a run of run.py gave.
#[derive(Clone, PartialEq, Debug)]
pub struct Found {
    pub unit: String,
    pub name: String,
    pub outcome: Outcome,
    pub seconds: f64,
    /// run.py's log of the result; `None` for a test it did not run.
    pub log: Option<PathBuf>,
    /// What run.py said of it: what the test said last, or why it did not
    /// run.
    pub said: String,
}

/// The outcomes of `report`, what run.py printed when it ran `names`.
///
/// run.py ran them as `family`, or as every family for `None`. There is
/// one outcome per result of a test of `names`, in the order run.py
/// printed them, then one in the unit of `family`, or of [`EVERY`] for
/// `None`, for each of `names` without a result there, which run.py did
/// not run ([`not_run`]).
///
/// A result of another test is left out: `--exact <name>` runs the tests
/// `<name>_dxil` and `<name>_dxbc` too.
///
/// # Errors
///
/// Returns a message for a result of another family than `family`, for
/// two results of one test in one family, and for a test left out because
/// run.py cannot run tests in the Wine ([`wine_unusable`]).
pub fn found(report: &Report, names: &[&str], family: Option<&str>) -> Result<Vec<Found>, String> {
    let mut found = results_of(report, names, family)?;
    let first = unit_of(family.unwrap_or(EVERY));
    for &name in names {
        if found
            .iter()
            .any(|known| known.unit == first && known.name == name)
        {
            continue;
        }
        let said = report
            .not_run
            .iter()
            .find(|(not_run, _)| not_run == name)
            .map_or_else(
                || String::from("run.py gave no result"),
                |(_, why)| format!("not run: {why}"),
            );
        found.push(Found {
            unit: first.clone(),
            name: name.to_owned(),
            outcome: not_run(),
            seconds: 0.0,
            log: None,
            said,
        });
    }
    Ok(found)
}

/// [`found`] without the tests run.py did not run, for one ended early.
///
/// These are the outcomes of the results in `report` of tests of `names`,
/// which run.py ran as `family`, or as every family for `None`, in the
/// order it printed them.
///
/// # Errors
///
/// As [`found`].
pub fn results_of(
    report: &Report,
    names: &[&str],
    family: Option<&str>,
) -> Result<Vec<Found>, String> {
    if let Some((name, why)) = report.not_run.iter().find(|(_, why)| wine_unusable(why)) {
        return Err(format!(
            "run.py ran no test in the bundle's Wine ({name}: {why})"
        ));
    }
    let mut found: Vec<Found> = Vec::new();
    for result in &report.results {
        if family.is_some_and(|family| family != result.family) {
            return Err(format!(
                "run.py ran {} as {}, not only as {}",
                result.name,
                result.family,
                family.unwrap_or_default()
            ));
        }
        if !names.contains(&result.name.as_str()) {
            continue;
        }
        let unit = unit_of(&result.family);
        if found
            .iter()
            .any(|known| known.unit == unit && known.name == result.name)
        {
            return Err(format!(
                "run.py gave two results of {} as {}",
                result.name, result.family
            ));
        }
        found.push(Found {
            unit,
            name: result.name.clone(),
            outcome: outcome(result.verdict, &result.said),
            seconds: result.seconds.unwrap_or_default(),
            log: Some(report.log(&result.name, &result.family)),
            said: result.said.clone(),
        });
    }
    Ok(found)
}

/// The test run.py was running when the runner ended it, with its family.
///
/// It is the one of `names` whose log in `logs` changed last since `since`
/// and that has no result in `report`: run.py runs one test at a time and
/// opens its log as it starts it.
#[must_use]
pub fn running_test(
    logs: &Path,
    names: &[&str],
    report: &Report,
    since: SystemTime,
) -> Option<(String, &'static str)> {
    names
        .iter()
        .flat_map(|&name| FAMILIES.into_iter().map(move |family| (name, family)))
        .filter(|&(name, family)| {
            !report
                .results
                .iter()
                .any(|result| result.name == name && result.family == family)
        })
        .filter_map(|(name, family)| {
            let path = logs.join(format!("{name}.{family}.0.txt"));
            let changed = fs::metadata(path).and_then(|meta| meta.modified()).ok()?;
            (changed >= since).then_some((changed, name, family))
        })
        .max_by_key(|&(changed, ..)| changed)
        .map(|(_, name, family)| (name.to_owned(), family))
}

/// A run of run.py the runner ended.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Stalled {
    /// How long run.py ran.
    pub ran: Duration,
    /// Which limit it hit, as the end of a sentence about the running test
    /// ([`stall_reason`]).
    pub why: String,
}

/// What a stall `stall` of a run of run.py under `limits` says of the test
/// it ended.
#[must_use]
pub fn stall_reason(stall: Option<Stall>, limits: &Limits) -> String {
    match stall {
        Some(Stall::File) => format!(
            "past the runner's limit of its timeout and {} s",
            (SAMPLING + LEEWAY).as_secs()
        ),
        Some(Stall::Total) => format!(
            "past the runner's limit of {} s for the batch",
            limits.total.as_secs()
        ),
        Some(Stall::Idle) | None => format!(
            "with no output for the runner's limit of {} s",
            limits.idle.as_secs()
        ),
    }
}

/// How long run.py may write the log `log` of a test of `tests`.
///
/// It is the test's timeout, [`SAMPLING`] and [`LEEWAY`]; `None` for a file
/// that is not the log of a test of `tests` as a family, such as the
/// samples run.py writes beside a log.
#[must_use]
pub fn log_limit(tests: &[&Listed], log: &Path) -> Option<Duration> {
    let stem = log.file_name()?.to_str()?.strip_suffix(".0.txt")?;
    let (name, family) = stem.rsplit_once('.')?;
    if !FAMILIES.contains(&family) {
        return None;
    }
    let test = tests.iter().find(|test| test.name == name)?;
    Some(Duration::from_secs(test.timeout) + SAMPLING + LEEWAY)
}

/// The [`Status::Stall`] of `name`, which ran as `family` when the runner
/// ended run.py as `stalled` says, with `before` the results run.py
/// printed: its time is what the others left of the time run.py ran.
#[must_use]
pub fn stall(before: &[Found], logs: &Path, name: &str, family: &str, stalled: &Stalled) -> Found {
    let others: f64 = before.iter().map(|found| found.seconds).sum();
    let seconds = (stalled.ran.as_secs_f64() - others).max(0.0);
    let said = format!("still running after {seconds:.0} s, {}", stalled.why);
    Found {
        unit: unit_of(family),
        name: name.to_owned(),
        outcome: outcome(Verdict::Failed, &said),
        seconds,
        log: Some(logs.join(format!("{name}.{family}.0.txt"))),
        said,
    }
}

/// The outcomes of a run of run.py the runner ended.
///
/// run.py ran `names` as `family`, printed `stdout` and wrote the tests'
/// logs into `logs` since `since`, and the runner ended it as `stalled`
/// says. The outcomes are the results it printed, then the [`stall`] of
/// the test it was running ([`running_test`]).
///
/// # Errors
///
/// As [`results_of`], and when no test was running: run.py stalled before
/// its first test, between two or after its last result.
pub fn stalled_run(
    stdout: &str,
    logs: &Path,
    names: &[&str],
    family: Option<&str>,
    since: SystemTime,
    stalled: &Stalled,
) -> Result<Vec<Found>, String> {
    let report = parse_partial(stdout, logs)?;
    let (name, running) = running_test(logs, names, &report, since).ok_or_else(|| {
        format!(
            "run.py stalled ({}) with no test running: before its first test, between two \
             or after its last result",
            stalled.why
        )
    })?;
    let mut results = results_of(&report, names, family)?;
    results.push(stall(&results, logs, &name, running, stalled));
    Ok(results)
}

/// The runs of run.py the tests of `pending` still need after the runner
/// ended one over them as `family`, with `kept` the results so far, the
/// stalled test's among them.
///
/// After a run as one family, the tests without a result in it run as it
/// again. After a run as every family, a test with a result as [`EVERY`]
/// is finished, since it ran as [`METAL3`] before ([`ORDER`]); one with a
/// result as [`METAL3`] alone runs as [`EVERY`], and one without a result
/// as every family again.
#[must_use]
pub fn left_after<'t>(
    pending: &[&'t Listed],
    kept: &[Found],
    family: Option<&'static str>,
) -> Vec<FamilyRun<'t>> {
    let has = |test: &Listed, family: &str| {
        let unit = unit_of(family);
        kept.iter()
            .any(|found| found.unit == unit && found.name == test.name)
    };
    let every = || {
        let (started, untouched): (Vec<&Listed>, Vec<&Listed>) = pending
            .iter()
            .copied()
            .filter(|test| !has(test, EVERY))
            .partition(|test| has(test, METAL3));
        vec![(Some(EVERY), started), (None, untouched)]
    };
    let one = |family| {
        let left = pending.iter().copied().filter(|test| !has(test, family));
        vec![(Some(family), left.collect())]
    };
    family
        .map_or_else(every, one)
        .into_iter()
        .filter(|(_, tests)| !tests.is_empty())
        .collect()
}

/// The position of the key `unit`/`key` in a pass: by family, then in the
/// order of `tests`.
fn position(tests: &[Listed], unit: &str, key: &Key) -> (usize, usize) {
    let family = FAMILIES
        .iter()
        .position(|family| unit_of(family) == unit)
        .unwrap_or(FAMILIES.len());
    let test = tests
        .iter()
        .position(|test| test.name == key.as_str())
        .unwrap_or(tests.len());
    (family, test)
}

/// What a pass is called in the logs.
const fn pass_name(pass: Pass) -> &'static str {
    match pass {
        Pass::First => "first",
        Pass::Confirm => "second",
    }
}

impl<'a> Runner<'a> {
    /// The tree of Mullion's tests, which [`super::prepare`] opened for a
    /// plan of the mullion suite.
    fn mullion_tests(&self) -> Result<&'a MullionTests, Failure> {
        self.mullion.ok_or_else(|| {
            Failure::Setup(String::from(
                "the mullion suite runs without the tree of Mullion's tests",
            ))
        })
    }

    /// The first pass of the mullion suite: the tests [`first_runs`] names
    /// that the leg's state has no outcome of, in batches, and the keys of
    /// `skips` with their outcome in the baseline `old`, which run.py
    /// does not run.
    pub(super) fn mullion_first_pass(
        &mut self,
        plan: &Plan<'_>,
        legs: &mut [LegRun],
        old: Option<&Baseline>,
        skips: &BTreeMap<TestId, (Skip, Outcome)>,
    ) -> Result<FirstPass, Failure> {
        let tests = self.mullion_tests()?;
        let [leg_run] = legs else {
            return Err(Failure::Setup(format!(
                "{} runs on one leg, {}",
                plan.exe.name,
                PeDir::Aarch64.as_str()
            )));
        };
        let leg = leg_run.leg;
        self.resumed += leg_run.first.len();
        let mut batch = Batch {
            fresh: true,
            number: 0,
        };
        let skips = skipped_tests(skips, &tests.tests, leg);
        let slot = |id: &TestId| (id.unit.clone(), id.key.clone());
        let skipped: BTreeSet<(String, Key)> = skips.keys().map(|id| slot(id)).collect();
        let recorded: BTreeSet<(String, Key)> = old
            .into_iter()
            .flat_map(|old| old.entries.keys())
            .filter(|id| id.leg == leg)
            .map(slot)
            .collect();
        let mut counts = SkipCounts::default();
        for (id, (skip, outcome)) in &skips {
            print_skipped(&plan.exe.name, id, outcome);
            counts.add(*skip);
        }
        for (family, chosen) in first_runs(&tests.tests, plan.only.as_ref(), &skipped, &recorded)
            .map_err(Failure::Setup)?
        {
            let first = unit_of(family.unwrap_or(EVERY));
            let pending: Vec<&Listed> = chosen
                .into_iter()
                .filter(|test| {
                    !leg_run
                        .first
                        .contains_key(&(first.clone(), Key::Function(test.name.clone())))
                })
                .collect();
            for chunk in pending.chunks(BATCH) {
                let found = self.run_batch(plan, leg, Pass::First, family, chunk, &mut batch)?;
                let (finishing, before): (Vec<&Found>, Vec<&Found>) =
                    found.iter().partition(|found| found.unit == first);
                for found in before.into_iter().chain(finishing) {
                    let key = Key::Function(found.name.clone());
                    let ran = Ran {
                        outcome: found.outcome,
                        run: self.run_id.clone(),
                    };
                    append(&mut leg_run.resume, Pass::First, &found.unit, &key, &ran)?;
                    leg_run.first.insert((found.unit.clone(), key), ran);
                }
            }
        }
        let mut taken: Vec<(&(String, Key), &Ran)> = leg_run
            .first
            .iter()
            .filter(|(slot, _)| plan.only.as_ref().is_none_or(|only| only.contains(slot)))
            .collect();
        taken.sort_by_key(|((unit, key), _)| position(&tests.tests, unit, key));
        let mut results = BTreeMap::new();
        let mut order = Vec::new();
        let mut runs = Runs::new();
        for ((unit, key), ran) in taken {
            let id = TestId {
                leg,
                unit: unit.clone(),
                key: key.clone(),
            };
            order.push(id.clone());
            add_run(&mut runs, &id, ran.run.clone());
            results.insert(id, ran.outcome);
        }
        for (id, (_, outcome)) in skips {
            results.insert(id.clone(), *outcome);
        }
        self.skipped.push((plan.exe.name.clone(), counts));
        Ok(FirstPass {
            results,
            order,
            runs,
        })
    }

    /// The second runs of `again`, family by family in batches, or from the
    /// leg's state, in the order of `again`.
    pub(super) fn mullion_confirm(
        &mut self,
        plan: &Plan<'_>,
        legs: &mut [LegRun],
        again: Vec<TestId>,
    ) -> Result<Vec<(TestId, Ran)>, Failure> {
        let tests = self.mullion_tests()?;
        let [leg_run] = legs else {
            return Err(Failure::Setup(format!(
                "{} runs on one leg, {}",
                plan.exe.name,
                PeDir::Aarch64.as_str()
            )));
        };
        let leg = leg_run.leg;
        let mut batch = Batch {
            fresh: true,
            number: 0,
        };
        for id in &again {
            if family_of(&id.unit).is_none() {
                return Err(Failure::Setup(format!(
                    "{id}: no family has the unit {}",
                    id.unit
                )));
            }
        }
        for family in FAMILIES {
            let unit = unit_of(family);
            let mut pending = Vec::new();
            for id in again.iter().filter(|id| id.unit == unit) {
                if leg_run
                    .confirm
                    .contains_key(&(id.unit.clone(), id.key.clone()))
                {
                    self.resumed += 1;
                    continue;
                }
                let test = tests
                    .tests
                    .iter()
                    .find(|test| test.in_suite() && test.name == id.key.as_str())
                    .ok_or_else(|| {
                        Failure::Setup(format!("{id}: Mullion's tests have no such test"))
                    })?;
                pending.push(test);
            }
            for chunk in pending.chunks(BATCH) {
                let found =
                    self.run_batch(plan, leg, Pass::Confirm, Some(family), chunk, &mut batch)?;
                for found in found.iter().filter(|found| found.unit == unit) {
                    let key = Key::Function(found.name.clone());
                    let ran = Ran {
                        outcome: found.outcome,
                        run: self.run_id.clone(),
                    };
                    append(&mut leg_run.resume, Pass::Confirm, &found.unit, &key, &ran)?;
                    leg_run.confirm.insert((found.unit.clone(), key), ran);
                }
            }
        }
        again
            .into_iter()
            .map(|id| {
                let ran = leg_run
                    .confirm
                    .get(&(id.unit.clone(), id.key.clone()))
                    .cloned()
                    .ok_or_else(|| Failure::Setup(format!("{id}: run.py gave no second result")))?;
                Ok((id, ran))
            })
            .collect()
    }

    /// Run run.py over `tests` as `family` in `pass`, and keep its output
    /// and the log of each result ([`Self::keep_result`]).
    ///
    /// A test that writes nothing for [`NO_PROGRESS`] is [`Status::Stall`]:
    /// the runner ends run.py, restarts the session and runs run.py again
    /// over the tests left ([`left_after`]).
    ///
    /// # Errors
    ///
    /// Returns [`Failure::Setup`] for a run.py that does not start, that
    /// stalls before it starts a test, or that prints no report
    /// ([`parse_report`], [`found`]), and for a result
    /// [`Self::keep_result`] refuses; [`Failure::Interrupted`] once `stop`
    /// is set.
    fn run_batch(
        &mut self,
        plan: &Plan<'_>,
        leg: PeDir,
        pass: Pass,
        family: Option<&'static str>,
        tests: &[&Listed],
        batch: &mut Batch,
    ) -> Result<Vec<Found>, Failure> {
        let exe = &plan.exe.name;
        let logs = self.mullion_tests()?.logs();
        let mut kept: Vec<Found> = Vec::new();
        let mut runs: Vec<FamilyRun<'_>> = vec![(family, tests.to_vec())];
        while let Some((family, pending)) = runs.pop() {
            let since = SystemTime::now();
            let (stdout, stalled, log) = self.run_py(plan, leg, pass, family, &pending, batch)?;
            let see = format!("its output is in {}", log.display());
            let names: Vec<&str> = pending.iter().map(|test| test.name.as_str()).collect();
            let results = stalled
                .as_ref()
                .map_or_else(
                    || parse_report(&stdout).and_then(|report| found(&report, &names, family)),
                    |stalled| stalled_run(&stdout, &logs, &names, family, since, stalled),
                )
                .map_err(|e| Failure::Setup(format!("{exe}: {e}; {see}")))?;
            if stalled.is_some()
                && let Some(last) = results.last()
            {
                println!(
                    "conformance: {exe}: {} in {}: {}; run.py runs the tests left again",
                    last.name, last.unit, last.said
                );
            }
            for result in results {
                self.keep_result(plan, leg, pass, &result, &log)?;
                kept.push(result);
            }
            if stalled.is_some() {
                runs.extend(left_after(&pending, &kept, family));
            }
        }
        Ok(kept)
    }

    /// One run of run.py over `tests` as `family` in `pass`, with the
    /// tests' logs watched as its output ([`batch_limits`]) and each test's
    /// log limited by [`log_limit`]: its stdout, for a run that stalled how
    /// it ended, then with the session restarted, and the log of its
    /// output, which is kept.
    ///
    /// # Errors
    ///
    /// Returns [`Failure::Setup`] for a run.py that does not start and for
    /// a log that cannot be written; [`Failure::Interrupted`] once `stop`
    /// is set.
    fn run_py(
        &mut self,
        plan: &Plan<'_>,
        leg: PeDir,
        pass: Pass,
        family: Option<&str>,
        tests: &[&Listed],
        batch: &mut Batch,
    ) -> Result<(String, Option<Stalled>, PathBuf), Failure> {
        if self.stop.load(Ordering::SeqCst) {
            return Err(Failure::Interrupted);
        }
        check_window_server()?;
        if batch.fresh {
            if self.prefix.needs_fresh(plan.exe.fresh_prefix) {
                self.session.renew()?;
            }
            self.prefix = PrefixUse::after(plan.exe.fresh_prefix);
            batch.fresh = false;
        }
        batch.number += 1;
        let tree = self.mullion_tests()?;
        let exe = &plan.exe.name;
        let dir = self.run_dir.join(leg.as_str()).join(exe);
        fs::create_dir_all(&dir).map_err(|e| setup_io(&dir, &e))?;
        let log = dir.join(format!(
            "run-py.{}.{}.list.log",
            pass_name(pass),
            batch.number
        ));
        let names: Vec<&str> = tests.iter().map(|test| test.name.as_str()).collect();
        let args = run_py_args(
            tree,
            &self.bundle.dir,
            &self.state.prefix(),
            self.mullion_compilers,
            family,
            self.shader_validation.is_some(),
            &names,
        );
        let limits = batch_limits(tests, family);
        let work = self.state.work();
        let env = run_py_env(self.env, self.shader_validation);
        let spec = Spec {
            program: Path::new(ENV),
            args: &args,
            env: &env,
            cwd: &work,
        };
        println!(
            "conformance: {exe} {} pass, batch {}: run.py runs {} tests",
            pass_name(pass),
            batch.number,
            names.len()
        );
        let logs = tree.logs();
        let longest = |log: &Path| log_limit(tests, log);
        let written = Written {
            dir: &logs,
            longest: &longest,
        };
        self.claim.before_test(pass == Pass::Confirm, self.stop)?;
        let finished = exec::run_tree(&spec, &limits, None, Some(&written), self.stop).map_err(
            |e| match e {
                exec::Error::Interrupted => Failure::Interrupted,
                e => Failure::Setup(format!("{ENV} python3 {}: {e}", tree.run_py().display())),
            },
        )?;
        let command: Vec<String> = args
            .iter()
            .map(|arg| arg.to_string_lossy().into_owned())
            .collect();
        let mut text = format!(
            "[conformance] {} pass, batch {}: {ENV} {}\n",
            pass_name(pass),
            batch.number,
            command.join(" ")
        );
        text.push_str(&String::from_utf8_lossy(&finished.output));
        if !text.ends_with('\n') {
            text.push('\n');
        }
        text.push_str(&finished.trailer(&limits));
        append_log(&log, &text)?;
        let stalled = (finished.ending == Ending::Stalled).then(|| Stalled {
            ran: finished.elapsed,
            why: stall_reason(finished.stall, &limits),
        });
        if stalled.is_some() {
            self.session.restart()?;
        }
        Ok((
            String::from_utf8_lossy(&finished.stdout).into_owned(),
            stalled,
            log,
        ))
    }

    /// Copy run.py's log of `found` into the key's log, with the outcome,
    /// and print its progress line. A result's process must have run on
    /// the expected implementations ([`check_expect`]), unless it crashed
    /// or stalled, which may have ended it before its `compatdb:` block.
    ///
    /// # Errors
    ///
    /// Returns [`Failure::Setup`] for a log that cannot be read or written
    /// and for a process on another implementation.
    fn keep_result(
        &mut self,
        plan: &Plan<'_>,
        leg: PeDir,
        pass: Pass,
        found: &Found,
        batch_log: &Path,
    ) -> Result<(), Failure> {
        let exe = &plan.exe.name;
        let key = Key::Function(found.name.clone());
        let dir = self.run_dir.join(leg.as_str()).join(exe).join(&found.unit);
        fs::create_dir_all(&dir).map_err(|e| setup_io(&dir, &e))?;
        let log = dir.join(layout::log_file(&key));
        let label = format!("{exe} {} {}/{key}", leg.as_str(), found.unit);
        let mut text = format!(
            "[conformance] {} pass: {}; from {}\n",
            pass_name(pass),
            found.said,
            batch_log.display()
        );
        if let Some(source) = &found.log {
            let (bytes, size) = read_head(source).map_err(|e| setup_io(source, &e))?;
            let output = String::from_utf8_lossy(&bytes);
            if size > LOG_KEPT {
                let _ = writeln!(
                    text,
                    "[conformance] run.py's log has {size} bytes; the first {LOG_KEPT} follow"
                );
            }
            let program = self
                .mullion_tests()?
                .tests
                .iter()
                .find(|test| test.name == found.name)
                .map(Listed::file_name);
            if let Some(program) = program
                && !found.outcome.status.is_truncated()
            {
                check_expect(&plan.expect, &output, program).map_err(|e| {
                    Failure::Setup(format!(
                        "{label}: {e}; its output is in {}",
                        source.display()
                    ))
                })?;
            }
            text.push_str(&output);
            if !text.ends_with('\n') {
                text.push('\n');
            }
        }
        let _ = writeln!(text, "[conformance] parsed: {}", found.outcome);
        append_log(&log, &text)?;
        let note = match (pass, found.outcome.status) {
            (Pass::Confirm, _) => " (second run)",
            (_, Status::NotReached) => " (not run)",
            _ => "",
        };
        println!("{label} {} {:.1}s{note}", found.outcome, found.seconds);
        self.timings.push((
            Duration::try_from_secs_f64(found.seconds).unwrap_or_default(),
            label,
            found.outcome.status,
        ));
        Ok(())
    }
}

/// The runs of run.py of one pass so far.
struct Batch {
    /// Whether none ran yet, so the next needs the prefix
    /// [`PrefixUse::needs_fresh`] gives.
    fresh: bool,
    /// The number of the last one, which names its log.
    number: usize,
}

#[cfg(test)]
mod tests;
