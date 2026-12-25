//! The `run` and `record` commands.
//!
//! Both run the keys of each selected executable, one process tree per key
//! ([`crate::exec`]) in one session of a fresh prefix ([`crate::session`]),
//! leg by leg and unit by unit: a wrapped unit's keys come from its listing
//! (`WT_LIST=1`), which must be trustworthy, and a whole unit is one test.
//! Each test process of an executable with `fresh_prefix`, and the next
//! one of another executable, gets a fresh prefix first (`PrefixUse`).
//! Before any result of an executable counts, the `compatdb:` block of its
//! test process must name the implementations `wine-tests.toml` expects
//! ([`check_expect`]).
//!
//! - `run` compares the results with the committed baseline ([`diff`]). A
//!   key whose change gates runs a second time; when the second result is
//!   the baseline's, the key is unstable, not a regression.
//! - `record` runs again each key whose result differs from the old
//!   baseline, writes the unstable keys with the worse of their two
//!   results ([`record`]) and writes `<baselines>/<exe>.txt`.
//! - Neither runs a key whose baseline is `stall`, or that the triage
//!   marks `slow`, unless asked to: its baseline line stands for its
//!   result ([`skipped_keys`]).
//!
//! The decisions are the pure functions [`run_again`], [`decide_run`] and
//! [`decide_record`]; the resume records split by pass in
//! [`split_records`].
//!
//! Every process's output is kept in `runs/<run id>/<leg>/<exe>/<unit>/`
//! of the state directory, with how it ended appended; `record` copies the
//! logs of the recorded run to `baseline-raw/<exe>/`. A [`Resume`] file per
//! leg keeps the finished tests, each with the id of the invocation that
//! ran it, so an interrupted invocation continues where it stopped when it
//! is started again with the same arguments and finds the logs of the tests
//! it takes from there.
//!
//! The resume files of every executable stay until all executables are
//! done and the session has ended. Only then does `record` write its
//! baselines and raw logs, and the resume files go last (`finalize` says
//! what an error or a kill leaves at each step). An interrupted `record
//! all` has written no baseline yet, so the invocation that resumes it
//! reads the same old baselines, takes both passes of the finished keys
//! from the resume files, and decides as the uninterrupted one would have.

use std::{
    collections::{BTreeMap, BTreeSet},
    ffi::OsString,
    fmt::Write as _,
    fs::{self, OpenOptions},
    io::Write as _,
    path::{Path, PathBuf},
    sync::atomic::{AtomicBool, Ordering},
    time::{Duration, Instant, SystemTime},
};

use compatdb_core::{Dxgi, Wined3d};

use self::mullion::ShaderValidation;
use crate::{
    activation::Claim,
    baseline::{self, Baseline, DEFAULT_DXGI, TRIAGE_FILE},
    compatdb_log::Processes,
    controllers,
    diff::{self, Scope, Verdict},
    environment,
    exec::{self, Finished, Limits, Sampler, Spec},
    header::{self, Header},
    layout::{self, BASELINE_RAW_TREE, Bundle, MullionTests, State, Vkd3dProtonTests},
    model::{Config, Exe, Expect, NO_32BIT_D3D12, PeDir, Program, Selection},
    outcome::{Key, Outcome, Status, TestId},
    output::{self, Ending},
    record::{self, RecordError},
    resume::{Identity, Mode, Pass, Record, Resume},
    seal,
    session::{self, Failure, Session},
    triage::Triage,
    validation::{self, Known, Layers, Occurrence},
    vkd3d_output,
    window_server::{self, PORT_THRESHOLD},
};

/// macOS's sampler, which a stalled test is sampled with.
const SAMPLE_TOOL: &str = "/usr/bin/sample";

/// How many of the slowest tests the summary names.
const SLOWEST: usize = 10;

/// What an invocation of `run` or `record` was asked to do.
pub struct Options {
    pub mode: Mode,
    /// Executable names, or `all`.
    pub suites: Vec<String>,
    /// The one leg to run, or every leg an executable is built for.
    pub leg: Option<PeDir>,
    /// The `--only` text: `<unit>/<key>[,...]`.
    pub only: Option<String>,
    /// `--stalled` and `--slow` ([`skipped_keys`]).
    pub also_run: AlsoRun,
    pub bundle: PathBuf,
    pub state: PathBuf,
    /// The directory of the baselines and the triage file.
    pub baselines: PathBuf,
    pub limits: Limits,
    /// The `--winedebug` text: channels that follow
    /// [`environment::DEFAULT_WINEDEBUG`] in the `WINEDEBUG` of every Wine
    /// process, to trace a test. `None` runs them with the default alone.
    pub winedebug: Option<String>,
    /// `--shader-validation`: what Metal's shader validation checks in the
    /// tests of the mullion suite, which run without it for `None`.
    pub shader_validation: Option<ShaderValidation>,
    /// `--validation`: the layers the test processes run under.
    pub validation: Option<Layers>,
    /// The list of known validation messages, [`validation::KNOWN_FILE`] of
    /// the default tree's baselines directory: one list for every tree,
    /// since the messages are those of the Vulkan stack under the tree, and
    /// only the default and wined3d trees reach it
    /// ([`validation::reaches_vulkan`]).
    pub known: PathBuf,
    /// `--dxgi`: the DXGI-family tree every test process gets through a
    /// `WINE_COMPATDB` rule ([`environment::dxgi_rule`]), which the suites'
    /// `expect.dxgi` gives way to. `None` leaves the tree to compatdb's
    /// built-in rules. [`Self::baselines`] is the directory of this tree's
    /// baselines ([`crate::baseline::dxgi_dir`]).
    pub dxgi: Option<Dxgi>,
    /// The dist of vkd3d-proton's test programs, which the vkd3d-proton
    /// suite runs.
    pub vkd3d_proton_tests: PathBuf,
    /// The tree of Mullion's tests, which the mullion suite runs.
    pub mullion_tests: PathBuf,
    /// The cache of Microsoft's shader compilers the mullion suite's tests
    /// compile their shaders with, which Mullion's `tests/compilers.py`
    /// fills.
    pub mullion_compilers: PathBuf,
}

/// Check `--validation` for `mode`.
///
/// # Errors
///
/// Returns a message for `record` under the layers, which slow the tests
/// down: a baseline is the result of the tests without them.
pub fn check_validation(mode: Mode, validation: bool) -> Result<(), String> {
    if validation && matches!(mode, Mode::Record) {
        return Err(String::from(
            "record takes no --validation: a baseline is the result of the tests without the \
             validation layers",
        ));
    }
    Ok(())
}

/// Check `--shader-validation` for `mode` and the programs `plans` run.
///
/// # Errors
///
/// Returns a message for `record` with it, since bugs of Metal's shader
/// validation change the results, and for a selection without the mullion
/// suite, the only one that runs under it.
pub fn check_shader_validation(
    mode: Mode,
    shaders: Option<ShaderValidation>,
    plans: &[Plan<'_>],
) -> Result<(), String> {
    if shaders.is_none() {
        return Ok(());
    }
    if matches!(mode, Mode::Record) {
        return Err(String::from(
            "record takes no --shader-validation: a baseline is the result of the tests without \
             Metal's shader validation",
        ));
    }
    if plans
        .iter()
        .all(|plan| plan.exe.program != Program::Mullion)
    {
        return Err(String::from(
            "--shader-validation is for the mullion suite, which this run does not include",
        ));
    }
    Ok(())
}

/// The resume scope of a plan whose scope text is `scope`, with what Metal's
/// shader validation checks marked, so an invocation under it and one
/// without never continue each other's state.
#[must_use]
pub fn shader_scope(scope: String, shaders: Option<ShaderValidation>) -> String {
    match shaders {
        None => scope,
        Some(shaders) => format!("{scope} shader-validation={}", shaders.as_str()),
    }
}

/// The end of `--validation` on a `--dxgi` tree that never reaches Vulkan
/// ([`validation::reaches_vulkan`]).
///
/// After the same checks of `mode` and of the selection (`suites`, `leg`,
/// `only`) as a run, that is the line that says validation was skipped,
/// with which the command exits with 0, since no test process could log a
/// message. `None` for every other invocation, which runs.
///
/// # Errors
///
/// Returns [`Failure::Setup`], an exit with 2, for a `record` under the
/// layers ([`check_validation`]) and a selection [`plan_on`] refuses.
#[must_use]
pub fn skip_validation(
    config: &Config,
    mode: Mode,
    validation: bool,
    suites: &[String],
    leg: Option<PeDir>,
    only: Option<&str>,
    dxgi: Option<Dxgi>,
) -> Option<Result<String, Failure>> {
    let dxgi = dxgi?;
    if !validation || validation::reaches_vulkan(dxgi) {
        return None;
    }
    let checked = check_validation(mode, true)
        .and_then(|()| plan_on(config, suites, leg, only, Some(dxgi)).map(drop));
    Some(match checked {
        Ok(()) => Ok(format!(
            "conformance: validation skipped: dxgi={dxgi} draws through Metal only, so no test \
             process reaches the Vulkan validation layers"
        )),
        Err(e) => Err(Failure::Setup(e)),
    })
}

/// The resume scope of a plan whose scope text is `scope`, with
/// `validation` marked, so an invocation under the layers and one without
/// never continue each other's state.
#[must_use]
pub fn validated_scope(scope: String, validation: bool) -> String {
    if validation {
        format!("{scope} validation")
    } else {
        scope
    }
}

/// Check `--winedebug` for `mode`.
///
/// # Errors
///
/// Returns a message for `record` with channels, since a trace changes a
/// test's timing and a baseline is the result of the test under
/// [`environment::DEFAULT_WINEDEBUG`], which `run` compares it with, and
/// for channels [`environment::check_winedebug`] refuses.
pub fn check_winedebug(mode: Mode, winedebug: Option<&str>) -> Result<(), String> {
    let Some(channels) = winedebug else {
        return Ok(());
    };
    if matches!(mode, Mode::Record) {
        return Err(String::from(
            "record takes no --winedebug: a baseline is the result of the tests under the \
             default WINEDEBUG",
        ));
    }
    environment::check_winedebug(channels)
}

/// The resume scope of a plan whose scope text is `scope`: the same text
/// without channels, so a traced invocation and an untraced one never
/// continue each other's state.
#[must_use]
pub fn traced_scope(scope: String, winedebug: Option<&str>) -> String {
    match winedebug {
        None => scope,
        Some(channels) => format!("{scope} winedebug={channels}"),
    }
}

/// Which of the keys a first pass takes from the baseline an invocation
/// runs all the same ([`skipped_keys`]).
#[derive(Clone, Copy, PartialEq, Eq, Default, Debug)]
pub struct AlsoRun {
    /// `--stalled`: the keys whose baseline is `stall`.
    pub stalled: bool,
    /// `--slow`: the keys the triage marks `slow`.
    pub slow: bool,
}

/// Why a first pass takes a key's baseline line in place of a run.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Skip {
    Stall,
    Slow,
}

/// How many keys of each kind the first pass of an executable took from
/// its baseline.
#[derive(Clone, Copy, PartialEq, Eq, Default, Debug)]
pub struct SkipCounts {
    pub stalled: usize,
    pub slow: usize,
}

impl SkipCounts {
    const fn add(&mut self, skip: Skip) {
        match skip {
            Skip::Stall => self.stalled += 1,
            Skip::Slow => self.slow += 1,
        }
    }
}

/// The resume scope of a plan whose scope text is `scope`, with `--stalled`
/// and `--slow` marked.
///
/// An invocation that skips keys and one that runs them never continue each
/// other's state: a mullion test that ran as one family to skip the other
/// would count as finished.
#[must_use]
pub fn skipped_scope(mut scope: String, also: AlsoRun) -> String {
    if also.stalled {
        scope.push_str(" stalled");
    }
    if also.slow {
        scope.push_str(" slow");
    }
    scope
}

/// The keys a first pass of `plan` takes from the baseline `old` without a
/// run, each with why and its baseline outcome.
///
/// They are those of the plan's legs that `triage` marks `slow`, and those
/// whose baseline status is [`Status::Stall`].
///
/// A stalled test costs the idle limit on every run, and nearly always
/// stalls again, and a slow one is too long for every run, so the baseline
/// line stands for its result: `run` finds it matching and `record` writes
/// the line again. `also` runs the keys of its kinds. A key marked `slow`
/// is of that kind whatever its status. None is skipped with `--only`,
/// whose keys are named to run, and with a baseline of another tree than
/// `dxgi` ([`Baseline::check_dxgi`]), which `record` of every test takes.
/// A unit that runs as a whole (`*`) always runs: its one key stands for
/// every test function of the unit, so skipping it would drop them all.
#[must_use]
pub fn skipped_keys(
    old: Option<&Baseline>,
    plan: &Plan<'_>,
    dxgi: Option<Dxgi>,
    also: AlsoRun,
    triage: &Triage,
) -> BTreeMap<TestId, (Skip, Outcome)> {
    let Some(old) = old else {
        return BTreeMap::new();
    };
    if plan.only.is_some() || old.dxgi != baseline::other_tree(dxgi) {
        return BTreeMap::new();
    }
    old.entries
        .iter()
        .filter(|(id, _)| {
            id.key != Key::Whole && plan.legs.contains(&id.leg) && plan.scope.contains(id)
        })
        .filter_map(|(id, outcome)| {
            let skip = if triage.is_slow(&plan.exe.name, &id.unit, &id.key) {
                (!also.slow).then_some(Skip::Slow)
            } else {
                (outcome.status == Status::Stall && !also.stalled).then_some(Skip::Stall)
            };
            skip.map(|skip| (id.clone(), (skip, *outcome)))
        })
        .collect()
}

/// The resume scope of a plan whose scope text is `scope`, with the tree of
/// `--dxgi` marked, so invocations on two trees never continue each other's
/// state.
///
/// `--dxgi dxmt-vkd3d` is unmarked: the rule sets the tree the built-in
/// rules give, and both write the same baselines, so an invocation with it
/// continues one without it, and the other way round.
#[must_use]
pub fn dxgi_scope(scope: String, dxgi: Option<Dxgi>) -> String {
    match dxgi {
        None | Some(DEFAULT_DXGI) => scope,
        Some(dxgi) => format!("{scope} dxgi={dxgi}"),
    }
}

/// What a test process runs.
#[derive(Clone, Copy)]
pub enum Select<'a> {
    /// The listing of the unit's keys.
    List,
    /// The unit as a whole.
    Whole,
    /// The one test function `name`.
    Key(&'a str),
}

/// The arguments after the executable and the variables of the test
/// process of `unit` of a `program` that runs `selection`.
///
/// A Wine test takes the unit as its argument and the runner's `WT_LIST`
/// and `WT_ONLY` ([`crate::wine_src`]). vkd3d-proton's program has one
/// unit, lists its functions with `--list-tests` and runs one with
/// `VKD3D_TEST_MATCH`, which matches the whole name. It runs with
/// `VKD3D_TEST_DEBUG=1`, the level that prints the `begin` line
/// [`crate::vkd3d_output::parse_run`] needs, and without vkd3d-proton's
/// shader cache, as vkd3d-proton's `tests/test-runner.sh` runs it: the
/// cache is shared by every process of the prefix, and a test that creates
/// devices on several threads races on it. Mullion's tests get none: its
/// `run.py` starts their processes ([`mullion::run_py_args`]).
#[must_use]
pub fn invocation(
    program: Program,
    unit: &str,
    selection: Select<'_>,
) -> (Vec<String>, Vec<(&'static str, String)>) {
    match program {
        Program::Wine => {
            let env = match selection {
                Select::List => vec![("WT_LIST", String::from("1"))],
                Select::Whole => Vec::new(),
                Select::Key(name) => vec![("WT_ONLY", name.to_owned())],
            };
            (vec![unit.to_owned()], env)
        }
        Program::Vkd3dProton => {
            let mut env = vec![
                ("VKD3D_TEST_DEBUG", String::from("1")),
                ("VKD3D_SHADER_CACHE_PATH", String::from("0")),
            ];
            let args = match selection {
                Select::List => vec![String::from("--list-tests")],
                Select::Whole => Vec::new(),
                Select::Key(name) => {
                    env.push(("VKD3D_TEST_MATCH", name.to_owned()));
                    Vec::new()
                }
            };
            (args, env)
        }
        Program::Mullion => (Vec::new(), Vec::new()),
    }
}

/// The header of the results of `plan`: the bundle's `header`, and for the
/// vkd3d-proton and mullion suites also the commit of their programs, so
/// that a baseline names the build of the tests it holds and `record` of
/// some keys refuses another one.
fn plan_header(
    plan: &Plan<'_>,
    header: &Header,
    vkd3d_proton: Option<&Vkd3dProtonTests>,
    mullion: Option<&MullionTests>,
) -> Header {
    let mut header = header.clone();
    let component = match (plan.exe.program, vkd3d_proton, mullion) {
        (Program::Vkd3dProton, Some(tests), _) => {
            Some((layout::VKD3D_PROTON_TESTS_COMPONENT, &tests.commit))
        }
        (Program::Mullion, _, Some(tests)) => {
            Some((layout::MULLION_TESTS_COMPONENT, &tests.commit))
        }
        _ => None,
    };
    if let Some((name, commit)) = component {
        header.components.insert(String::from(name), commit.clone());
    }
    header
}

/// Check that Mullion's tests at `commit` are of the Mullion of the bundle
/// whose header is `header`: tests of another commit test what the
/// bundle's Mullion may not have.
///
/// # Errors
///
/// Returns a message for a bundle without Mullion and for another commit.
pub fn check_mullion_commit(commit: &str, header: &Header) -> Result<(), String> {
    match header.components.get(layout::MULLION_COMPONENT) {
        Some(bundled) if bundled == commit => Ok(()),
        Some(bundled) => Err(format!(
            "Mullion's tests are of Mullion {commit}, the bundle's Mullion is {bundled}: build \
             them with MULLION_REF={bundled} bin/build-mullion-tests.sh"
        )),
        None => Err(String::from(
            "the bundle has no Mullion: its COMPONENTS names no mullion",
        )),
    }
}

/// How a command ended when it got that far.
#[derive(Debug)]
pub enum Conclusion {
    /// `run`: the worst verdict over the executables.
    Run(Verdict),
    /// `run --validation`: that verdict, and the pairs of a test and a
    /// message ID of the validation layers that the list of known messages
    /// does not name ([`validation::report`]).
    Validated { verdict: Verdict, new: usize },
    /// `record`: the number of unstable keys it wrote.
    Record { unstable: usize },
}

impl Conclusion {
    /// 0 for a match without a new validation message or a stable record,
    /// else 1.
    #[must_use]
    pub const fn exit_code(&self) -> u8 {
        match self {
            Self::Run(Verdict::Match)
            | Self::Validated {
                verdict: Verdict::Match,
                new: 0,
            }
            | Self::Record { unstable: 0 } => 0,
            Self::Run(_) | Self::Validated { .. } | Self::Record { .. } => 1,
        }
    }

    /// The last line the command prints, which names the conclusion.
    #[must_use]
    pub fn last_line(&self) -> String {
        match self {
            Self::Validated { verdict, new } => {
                let results = Self::Run(*verdict).last_line();
                match new {
                    0 => format!("{results}; validation: no new messages"),
                    new => format!(
                        "{results}; validation: {new} new messages: name them in {} or fix them",
                        validation::KNOWN_FILE
                    ),
                }
            }
            Self::Run(Verdict::Match) => String::from("conformance: match"),
            Self::Run(Verdict::Stale) => String::from(
                "conformance: stale baseline: results got better or keys are new; record again",
            ),
            Self::Run(Verdict::Unstable) => String::from(
                "conformance: unstable keys: their second run gave the baseline's result",
            ),
            Self::Run(Verdict::Regression) => String::from("conformance: regression"),
            Self::Record { unstable: 0 } => String::from("conformance: recorded a stable baseline"),
            Self::Record { unstable } => format!(
                "conformance: unstable keys: {unstable} were written with the worse of their two \
                 results"
            ),
        }
    }
}

/// One executable to run: its legs, the keys `--only` selects, and the
/// scope of the diff or record.
pub struct Plan<'c> {
    pub exe: &'c Exe,
    pub legs: Vec<PeDir>,
    /// The selected `(unit, key)` pairs, or `None` for every key.
    pub only: Option<BTreeSet<(String, Key)>>,
    pub scope: Scope,
    /// What the `compatdb:` block of its test processes must say: the
    /// executable's `expect`, with the tree of `--dxgi` for `dxgi`.
    pub expect: Expect,
}

impl Plan<'_> {
    /// The scope as the resume identity spells it.
    #[must_use]
    pub fn scope_text(&self) -> String {
        let legs: Vec<&str> = self.legs.iter().map(PeDir::as_str).collect();
        let only = self.only.as_ref().map_or_else(
            || String::from("all"),
            |only| {
                let keys: Vec<String> = only
                    .iter()
                    .map(|(unit, key)| format!("{unit}/{key}"))
                    .collect();
                keys.join(",")
            },
        );
        format!("legs={} only={only}", legs.join(","))
    }

    /// Whether the plan runs any key of `unit`.
    fn runs_unit(&self, unit: &str) -> bool {
        self.only
            .as_ref()
            .is_none_or(|only| only.iter().any(|(selected, _)| selected == unit))
    }
}

/// The legs `exe` runs on, on the tree `dxgi`.
///
/// They are its `pe_dirs`, but for a suite that needs D3D12
/// ([`Exe::needs_d3d12`]) only the 64-bit ones, on every tree
/// ([`NO_32BIT_D3D12`]), and none on wined3d, which has no D3D12: a run
/// there would load another tree's `d3d12.dll` or none, so its results would
/// not be the tree's. On `dxmt-mullion`, which differs from the default in
/// D3D12 alone, they are the 64-bit ones of a suite with D3D12 tests
/// ([`Exe::has_d3d12`]) and none of another one.
#[must_use]
pub fn tree_legs(exe: &Exe, dxgi: Option<Dxgi>) -> Vec<PeDir> {
    let has_d3d12 = |leg: PeDir| leg != PeDir::I386 && dxgi != Some(Dxgi::Wined3d);
    exe.pe_dirs
        .iter()
        .copied()
        .filter(|&leg| {
            let as_default = dxgi == Some(Dxgi::DxmtMullion) && !exe.has_d3d12();
            let only_d3d12 = exe.needs_d3d12() || dxgi == Some(Dxgi::DxmtMullion);
            !as_default && (!only_d3d12 || has_d3d12(leg))
        })
        .collect()
}

/// Whether the key `key` of `exe`'s `unit` runs on `leg`.
///
/// Not one the unit excludes ([`crate::model::Unit::excluded`]), and on i386
/// not one of a dispatch helper that runs its test function on D3D12
/// ([`crate::model::Unit::runs_on_d3d12`], [`NO_32BIT_D3D12`]).
#[must_use]
pub fn runs_on_leg(exe: &Exe, leg: PeDir, unit: &str, key: &Key) -> bool {
    let Key::Function(name) = key else {
        return true;
    };
    !exe.units.iter().any(|known| {
        known.name == unit
            && (known.excluded(name).is_some() || (leg == PeDir::I386 && known.runs_on_d3d12(name)))
    })
}

/// The keys of `listed`, the listing of `exe`'s `unit` on `leg`, that run
/// there ([`runs_on_leg`]).
#[must_use]
pub fn leg_keys(exe: &Exe, leg: PeDir, unit: &str, listed: Vec<String>) -> Vec<String> {
    listed
        .into_iter()
        .filter(|key| runs_on_leg(exe, leg, unit, &Key::Function(key.clone())))
        .collect()
}

/// The executable named `suite`, which has to run on `leg` and the tree
/// `dxgi` when they are given.
fn named_suite<'c>(
    config: &'c Config,
    suite: &str,
    leg: Option<PeDir>,
    dxgi: Option<Dxgi>,
) -> Result<&'c Exe, String> {
    let exe = config
        .exes
        .iter()
        .find(|exe| exe.name == *suite)
        .ok_or_else(|| {
            let names: Vec<&str> = config.exes.iter().map(|exe| exe.name.as_str()).collect();
            format!(
                "unknown suite {suite:?}; the suites are {} and all",
                names.join(", ")
            )
        })?;
    if leg == Some(PeDir::I386) && exe.needs_d3d12() {
        return Err(format!("{suite} has no i386 leg: {NO_32BIT_D3D12}"));
    }
    if let Some(leg) = leg
        && !exe.pe_dirs.contains(&leg)
    {
        return Err(format!("{suite} is not built for {}", leg.as_str()));
    }
    if exe.program == Program::Mullion && dxgi != Some(Dxgi::DxmtMullion) {
        return Err(format!(
            "{suite} tests Mullion, so it runs on the dxmt-mullion tree only: add --dxgi \
             dxmt-mullion"
        ));
    }
    let Some(dxgi) = dxgi else {
        return Ok(exe);
    };
    if exe.expect.dxgi.is_none() {
        return Err(format!(
            "{suite} does not run on a DXGI-family tree, so --dxgi {dxgi} does not apply to it; \
             --dxgi takes the suites whose expect in wine-tests.toml names a dxgi"
        ));
    }
    if dxgi == Dxgi::DxmtMullion && !exe.has_d3d12() {
        return Err(format!(
            "{suite} has no D3D12 test, and {dxgi} differs from the default tree in D3D12 alone: \
             run it without --dxgi"
        ));
    }
    let legs = tree_legs(exe, Some(dxgi));
    if let Some(leg) = leg
        && !legs.is_empty()
        && !legs.contains(&leg)
    {
        return Err(format!("{suite} has no {} leg on {dxgi}", leg.as_str()));
    }
    if legs.is_empty() {
        return Err(format!(
            "{suite} needs D3D12, which the {dxgi} tree does not have"
        ));
    }
    Ok(exe)
}

/// The executables `suites` name, each with its legs and scope.
///
/// # Errors
///
/// Returns a message for no suite, an unknown suite, a leg a named
/// executable is not built for, `--only` with other than one executable,
/// and a bad `--only` ([`parse_only`]).
pub fn plan<'c>(
    config: &'c Config,
    suites: &[String],
    leg: Option<PeDir>,
    only: Option<&str>,
) -> Result<Vec<Plan<'c>>, String> {
    plan_on(config, suites, leg, only, None)
}

/// [`plan`] on the DXGI-family tree `dxgi` of `--dxgi`.
///
/// `all` names the Wine tests, and on the dxmt-mullion tree the mullion suite
/// ([`Program::Mullion`]), which runs there only: the vkd3d-proton suite
/// ([`Program::Vkd3dProton`]) needs a dist of its own and runs when it is
/// named.
///
/// With a tree, `all` names the executables whose `expect` names a `dxgi`,
/// the ones that run on a DXGI-family tree, and naming another one is an
/// error: a baseline directory of a tree holds only theirs. Each plan then
/// expects that tree, and runs on the legs where the tree has what the
/// suite needs ([`tree_legs`]); `all` leaves out a suite with none of them.
///
/// # Errors
///
/// As [`plan`], and for a suite without `expect.dxgi` under a tree, for
/// one that needs D3D12 on a tree without it or with `--leg i386`, for the
/// mullion suite on another tree than dxmt-mullion, for a suite without
/// D3D12 tests on dxmt-mullion, and for
/// an `--only` none of whose keys runs on the plan's legs
/// ([`runs_on_leg`]). A plan with `--only` keeps only the legs it selects
/// keys on.
pub fn plan_on<'c>(
    config: &'c Config,
    suites: &[String],
    leg: Option<PeDir>,
    only: Option<&str>,
    dxgi: Option<Dxgi>,
) -> Result<Vec<Plan<'c>>, String> {
    if suites.is_empty() {
        return Err(String::from("no suite given"));
    }
    let on_tree = |exe: &Exe| dxgi.is_none() || exe.expect.dxgi.is_some();
    let mut exes: Vec<&Exe> = Vec::new();
    for suite in suites {
        let named: Vec<&Exe> = if suite == "all" {
            config
                .exes
                .iter()
                .filter(|exe| match exe.program {
                    Program::Wine => true,
                    Program::Vkd3dProton => false,
                    Program::Mullion => dxgi == Some(Dxgi::DxmtMullion),
                })
                .filter(|exe| on_tree(exe))
                .filter(|exe| {
                    let legs = tree_legs(exe, dxgi);
                    !legs.is_empty() && leg.is_none_or(|leg| legs.contains(&leg))
                })
                .collect()
        } else {
            vec![named_suite(config, suite, leg, dxgi)?]
        };
        for exe in named {
            if !exes.iter().any(|known| known.name == exe.name) {
                exes.push(exe);
            }
        }
    }
    if only.is_some() && exes.len() != 1 {
        return Err(String::from("--only needs exactly one suite"));
    }
    exes.into_iter()
        .map(|exe| {
            let tree = tree_legs(exe, dxgi);
            let legs = leg.map_or_else(|| tree.clone(), |leg| vec![leg]);
            let only = only.map(|text| parse_only(text, exe)).transpose()?;
            let scope = match (&only, legs.as_slice()) {
                (Some(keys), _) => {
                    let tests: BTreeSet<TestId> = legs
                        .iter()
                        .flat_map(|&leg| {
                            keys.iter()
                                .filter(move |(unit, key)| runs_on_leg(exe, leg, unit, key))
                                .map(move |(unit, key)| TestId {
                                    leg,
                                    unit: unit.clone(),
                                    key: key.clone(),
                                })
                        })
                        .collect();
                    if tests.is_empty() {
                        return Err(format!(
                            "--only selects no key of {} that runs on its legs: {NO_32BIT_D3D12}",
                            exe.name
                        ));
                    }
                    Scope::Tests(tests)
                }
                (None, _) if legs == tree => Scope::All,
                (None, [leg]) => Scope::Leg(*leg),
                (None, _) => Scope::All,
            };
            let legs = match &scope {
                Scope::Tests(tests) => legs
                    .into_iter()
                    .filter(|&leg| tests.iter().any(|id| id.leg == leg))
                    .collect(),
                _ => legs,
            };
            let expect = Expect {
                dxgi: dxgi.or(exe.expect.dxgi),
                ..exe.expect
            };
            Ok(Plan {
                exe,
                legs,
                only,
                scope,
                expect,
            })
        })
        .collect()
}

/// The first executable of `plans` whose tests need no game controller
/// attached, if any.
#[must_use]
pub fn needs_no_controller<'c>(plans: &[Plan<'c>]) -> Option<&'c Exe> {
    plans
        .iter()
        .map(|plan| plan.exe)
        .find(|exe| exe.no_game_controller)
}

/// The `(unit, key)` pairs of an `--only` text, `<unit>/<key>[,...]`.
///
/// # Errors
///
/// Returns a message for an empty item, an item without `/`, a unit `exe`
/// does not have, a key that is not one or that the unit excludes, `*` for a
/// wrapped unit and a function key for a whole unit.
pub fn parse_only(text: &str, exe: &Exe) -> Result<BTreeSet<(String, Key)>, String> {
    let mut keys = BTreeSet::new();
    for item in text.split(',') {
        let (unit, key) = item
            .split_once('/')
            .ok_or_else(|| format!("--only {item:?} is not <unit>/<key>"))?;
        let found = exe
            .units
            .iter()
            .find(|known| known.name == unit)
            .ok_or_else(|| format!("--only {item:?}: {} has no unit {unit:?}", exe.name))?;
        let key =
            Key::parse(key).ok_or_else(|| format!("--only {item:?}: {key:?} is not a key"))?;
        if let Some(reason) = found.excluded(key.as_str()) {
            return Err(format!("--only {item:?}: {unit} excludes it: {reason}"));
        }
        match (&found.selection, &key) {
            (Selection::Whole, Key::Whole) | (Selection::Wrapped(_), Key::Function(_)) => {}
            (Selection::Whole, Key::Function(_)) => {
                return Err(format!(
                    "--only {item:?}: {unit} runs as a whole, select it as {unit}/*"
                ));
            }
            (Selection::Wrapped(_), Key::Whole) => {
                return Err(format!(
                    "--only {item:?}: {unit} has keys of its own, name one"
                ));
            }
        }
        keys.insert((unit.to_owned(), key));
    }
    Ok(keys)
}

/// The keys of `unit` that `only` selects, in the order of `listed`, the
/// unit's listing, so that a selection runs in the order a whole leg does.
///
/// # Errors
///
/// Returns a selected key of `unit` that `listed` does not name.
fn select_listed<'o>(
    listed: &[String],
    only: &'o BTreeSet<(String, Key)>,
    unit: &str,
) -> Result<Vec<Key>, &'o Key> {
    let wanted = only
        .iter()
        .filter(|(selected, _)| selected == unit)
        .map(|(_, key)| key);
    if let Some(missing) = wanted
        .clone()
        .find(|key| !listed.iter().any(|name| key.as_str() == name))
    {
        return Err(missing);
    }
    Ok(listed
        .iter()
        .filter(|name| wanted.clone().any(|key| key.as_str() == name.as_str()))
        .map(|name| Key::Function(name.clone()))
        .collect())
}

/// Check that the `compatdb:` block of `exe_file`'s process in `output`
/// names what `expect` asks for; a `wined3d` line that says `unset` counts
/// as [`Wined3d::Gl`].
///
/// Whatever `expect` asks for, the block has to give `emulate_modeset` the
/// built-in rule's `true`: the session sets no
/// `EmulateModeset`, so the tests run with virtual display mode changes only
/// when ntdll took that value.
///
/// # Errors
///
/// Returns a message naming the setting and what the block says.
pub fn check_expect(expect: &Expect, output: &str, exe_file: &str) -> Result<(), String> {
    let processes = Processes::parse(output);
    let mismatch = |key: &str, got: &str, want: &str| {
        format!("{exe_file} runs with {key} = {got}, not {want}")
    };
    let unknown = |key: &str, e: crate::compatdb_log::ImplError| {
        format!("cannot tell the {key} of {exe_file}: {e}")
    };
    if let Some(want) = expect.dxgi {
        let got = processes.dxgi(exe_file).map_err(|e| unknown("dxgi", e))?;
        if got != want {
            return Err(mismatch("dxgi", got.as_str(), want.as_str()));
        }
    }
    if let Some(want) = expect.opengl {
        let got = processes
            .opengl(exe_file)
            .map_err(|e| unknown("opengl", e))?;
        if got != want {
            return Err(mismatch("opengl", got.as_str(), want.as_str()));
        }
    }
    if let Some(want) = expect.wined3d {
        let got = processes
            .wined3d(exe_file)
            .map_err(|e| unknown("wined3d", e))?
            .unwrap_or(Wined3d::Gl);
        if got != want {
            return Err(mismatch("wined3d", got.as_str(), want.as_str()));
        }
    }
    let emulate_modeset = processes
        .emulate_modeset(exe_file)
        .map_err(|e| unknown("emulate_modeset", e))?;
    match emulate_modeset {
        Some(true) => Ok(()),
        Some(false) => Err(mismatch("emulate_modeset", "false", "true")),
        None => Err(mismatch("emulate_modeset", "unset", "true")),
    }
}

/// What [`prepare`] checked and claimed: everything [`Prepared::run`]
/// needs before it starts the session.
pub struct Prepared<'c> {
    plans: Vec<Plan<'c>>,
    pub bundle: Bundle,
    /// The dist of vkd3d-proton's test programs, when a plan runs them.
    vkd3d_proton: Option<Vkd3dProtonTests>,
    /// The tree of Mullion's tests, when a plan runs them.
    mullion: Option<MullionTests>,
    /// The header of each plan's results: the bundle's, and for the
    /// vkd3d-proton and mullion suites also the commit of their programs.
    headers: Vec<Header>,
    triage: Triage,
    olds: Vec<Option<Baseline>>,
    /// `--validation`: the known messages of the validation layers.
    known: Option<Known>,
    /// The state directory, locked until the run ends.
    pub state: State,
    /// WindowServer's Mach port count before the run.
    ports: u64,
    /// The signature state of the bundle's `wine.app` before the run.
    seal: seal::Reading,
}

/// Check the baseline `old` at `path` of the executable of `plan` before a
/// `mode` command on the build `header` and the tree `dxgi` of `--dxgi`.
///
/// # Errors
///
/// Returns a message for a `run` without a baseline, a `run` or a partial
/// `record` whose baseline was recorded on another tree
/// ([`Baseline::check_dxgi`]), and a partial `record` on another build
/// ([`header::conflicts`]). A `record` of every test replaces the baseline,
/// so it takes one of any tree and build.
pub fn check_old(
    mode: Mode,
    plan: &Plan<'_>,
    header: &Header,
    dxgi: Option<Dxgi>,
    path: &Path,
    old: Option<&Baseline>,
) -> Result<(), String> {
    match (mode, old) {
        (Mode::Run, None) => Err(format!("no baseline {}: record one first", path.display())),
        (Mode::Run, Some(old)) => old.check_dxgi(dxgi, path),
        (Mode::Record, Some(old)) if !matches!(plan.scope, Scope::All) => {
            old.check_dxgi(dxgi, path)?;
            let changes = header::conflicts(&old.header, header);
            if changes.is_empty() {
                Ok(())
            } else {
                Err(format!(
                    "{}: {}",
                    plan.exe.name,
                    RecordError::HeaderDiffers(changes)
                ))
            }
        }
        (Mode::Record, _) => Ok(()),
    }
}

/// Check the inputs of `options` over `config` and claim the state
/// directory, all of which needs no Wine session.
///
/// # Errors
///
/// Returns [`Failure::Setup`] for a bad selection, a bad `--winedebug`
/// ([`check_winedebug`]), `--validation` ([`check_validation`]) or
/// `--shader-validation` ([`check_shader_validation`]), a game
/// controller macOS lists, or a list it cannot read, while the selection
/// has an executable whose tests need no controller attached
/// ([`controllers::refusal`]), a bundle without tests, a list of known
/// validation messages that does not parse, an old baseline [`check_old`]
/// refuses, a state directory that is not the runner's or is in use, a
/// wineserver of the bundle that serves another prefix, and a WindowServer
/// whose Mach ports cannot be read or are above [`PORT_THRESHOLD`]
/// ([`window_server::check`]).
pub fn prepare<'c>(config: &'c Config, options: &Options) -> Result<Prepared<'c>, Failure> {
    check_winedebug(options.mode, options.winedebug.as_deref()).map_err(Failure::Setup)?;
    check_validation(options.mode, options.validation.is_some()).map_err(Failure::Setup)?;
    let plans = plan_on(
        config,
        &options.suites,
        options.leg,
        options.only.as_deref(),
        options.dxgi,
    )
    .map_err(Failure::Setup)?;
    check_shader_validation(options.mode, options.shader_validation, &plans)
        .map_err(Failure::Setup)?;
    if let Some(exe) = needs_no_controller(&plans) {
        controllers::refusal(&exe.name, controllers::listed()).map_err(Failure::Setup)?;
    }
    let bundle = Bundle::open(&options.bundle).map_err(Failure::Setup)?;
    let header = Header::read(&bundle.tests).map_err(Failure::Setup)?;
    let vkd3d_proton = plans
        .iter()
        .any(|plan| plan.exe.program == Program::Vkd3dProton)
        .then(|| Vkd3dProtonTests::open(&options.vkd3d_proton_tests))
        .transpose()
        .map_err(Failure::Setup)?;
    let mullion = plans
        .iter()
        .any(|plan| plan.exe.program == Program::Mullion)
        .then(|| {
            let tests = MullionTests::open(&options.mullion_tests)?;
            check_mullion_commit(&tests.commit, &header)?;
            Ok(tests)
        })
        .transpose()
        .map_err(Failure::Setup)?;
    let headers: Vec<Header> = plans
        .iter()
        .map(|plan| plan_header(plan, &header, vkd3d_proton.as_ref(), mullion.as_ref()))
        .collect();
    let triage = load_triage(&options.baselines, options.dxgi).map_err(Failure::Setup)?;
    let known = options
        .validation
        .as_ref()
        .map(|_| Known::load(&options.known))
        .transpose()
        .map_err(Failure::Setup)?;
    let mut olds = Vec::new();
    for (plan, header) in plans.iter().zip(&headers) {
        let path = baseline_path(&options.baselines, &plan.exe.name);
        let old = Baseline::load(&path, &plan.exe.name).map_err(Failure::Setup)?;
        check_old(
            options.mode,
            plan,
            header,
            options.dxgi,
            &path,
            old.as_ref(),
        )
        .map_err(Failure::Setup)?;
        olds.push(old);
    }
    if let Some(tests) = &mullion {
        mullion::fetch_compilers(tests, &options.mullion_compilers).map_err(Failure::Setup)?;
    }
    let state = State::claim(&options.state).map_err(Failure::Setup)?;
    session::check_servers(&bundle, &state.prefix())?;
    let ports = window_server::check().map_err(Failure::Setup)?;
    let seal = seal::read(&bundle.app);
    Ok(Prepared {
        plans,
        bundle,
        vkd3d_proton,
        mullion,
        headers,
        triage,
        olds,
        known,
        state,
        ports,
        seal,
    })
}

impl Prepared<'_> {
    /// Run what [`prepare`] checked: start the session, run or record each
    /// executable, end the session; then check that the run left the
    /// bundle's `wine.app` as it found it ([`seal::compare`]).
    ///
    /// # Errors
    ///
    /// Returns [`Failure::Setup`] for a wineserver of the bundle that runs
    /// by now, a failed session step, an untrustworthy listing, an
    /// executable on the wrong implementation, an I/O error, and a
    /// WindowServer whose Mach ports are above [`PORT_THRESHOLD`] before a
    /// unit or a second pass ([`window_server::between_units`]; [`prepare`]
    /// refuses one whose ports cannot be read at the start), a game
    /// controller, or a list of them that cannot be read, before a unit or
    /// a second pass of an executable whose tests need no controller
    /// attached ([`controllers::refusal`]), and [`Failure::Interrupted`]
    /// once `stop` is set.
    ///
    /// Returns [`Failure::Setup`] with the files the run changed in
    /// `wine.app`, whatever the run gave otherwise ([`sealed`]). The check
    /// comes after the session ended and before the baselines are written
    /// and the resume files removed, so such a `record` writes no baseline,
    /// and the same command, once the files are gone, continues from the
    /// resume files.
    pub fn run(
        &self,
        options: &Options,
        caller_env: Vec<(OsString, OsString)>,
        claim: Claim,
        stop: &AtomicBool,
    ) -> Result<Conclusion, Failure> {
        if let Some(note) = self.seal.note(&self.bundle.app) {
            println!("{note}");
        }
        let ended = self.run_tests(options, caller_env, claim, stop);
        let changed = seal::compare(&self.bundle.app, &self.seal, &seal::read(&self.bundle.app));
        let ended = sealed(ended, changed, stop.load(Ordering::SeqCst))?;
        self.conclude(ended)
    }

    /// Start the session, run or record each executable, end the session.
    ///
    /// # Errors
    ///
    /// As [`Self::run`], but for the files the run changed in `wine.app`
    /// and the errors of [`Self::conclude`].
    fn run_tests(
        &self,
        options: &Options,
        caller_env: Vec<(OsString, OsString)>,
        claim: Claim,
        stop: &AtomicBool,
    ) -> Result<Ended, Failure> {
        let state = &self.state;
        let run_id = layout::run_id(SystemTime::now());
        let run_dir = state.runs().join(&run_id);
        fs::create_dir_all(&run_dir).map_err(|e| setup_io(&run_dir, &e))?;
        println!("conformance: raw logs in {}", run_dir.display());
        println!(
            "conformance: WindowServer holds {} Mach ports; the run stops before a unit when it \
             holds more than {PORT_THRESHOLD}",
            self.ports
        );
        if let Some(shaders) = options.shader_validation {
            println!(
                "conformance: the mullion suite runs under Metal's shader validation ({}); its \
                 baseline is the result without",
                shaders.as_str()
            );
        }
        let winedebug = options.winedebug.as_deref();
        let env = run_env(options, state, caller_env);
        // The session's own processes run without the layers: they are no
        // test.
        let layer_env = options
            .validation
            .as_ref()
            .map(|layers| validation::start(layers, &run_dir, "the test processes"))
            .transpose()
            .map_err(Failure::Setup)?;
        let session = Session::start(
            &self.bundle,
            state,
            &env,
            &run_dir.join("session.log"),
            stop,
        )?;
        let mut runner = Runner {
            bundle: &self.bundle,
            vkd3d_proton: self.vkd3d_proton.as_ref(),
            mullion: self.mullion.as_ref(),
            mullion_compilers: &options.mullion_compilers,
            state,
            run_id,
            run_dir,
            env: &env,
            winedebug,
            dxgi: options.dxgi,
            also_run: options.also_run,
            shader_validation: options.shader_validation,
            layer_env: layer_env.as_deref(),
            limits: options.limits,
            session,
            prefix: PrefixUse::Unused,
            claim,
            stop,
            timings: Vec::new(),
            resumed: 0,
            skipped: Vec::new(),
            started: Instant::now(),
            finished: Vec::new(),
            pending: Vec::new(),
            occurrences: Vec::new(),
            validated: Vec::new(),
        };
        let mut conclusion = match options.mode {
            Mode::Run => Conclusion::Run(Verdict::Match),
            Mode::Record => Conclusion::Record { unstable: 0 },
        };
        for ((plan, old), header) in self.plans.iter().zip(&self.olds).zip(&self.headers) {
            conclusion = match (conclusion, old) {
                (Conclusion::Run(verdict), Some(baseline)) => Conclusion::Run(
                    verdict.max(runner.run_exe(plan, header, baseline, &self.triage)?),
                ),
                (Conclusion::Record { unstable }, old) => Conclusion::Record {
                    unstable: unstable
                        + runner.record_exe(
                            plan,
                            header,
                            old.as_ref(),
                            &options.baselines,
                            &self.triage,
                        )?,
                },
                (Conclusion::Run(_), None) => {
                    return Err(Failure::Setup(format!("no baseline of {}", plan.exe.name)));
                }
                // Made below, after the last executable.
                (conclusion @ Conclusion::Validated { .. }, _) => conclusion,
            };
        }
        runner.session.end().map_err(Failure::Setup)?;
        Ok(Ended {
            totals: runner.totals(),
            run_dir: std::mem::take(&mut runner.run_dir),
            pending: std::mem::take(&mut runner.pending),
            finished: std::mem::take(&mut runner.finished),
            occurrences: std::mem::take(&mut runner.occurrences),
            validated: std::mem::take(&mut runner.validated),
            conclusion,
        })
    }

    /// End a run whose session has ended and which left `wine.app` as it
    /// found it: write what `record` recorded and remove the resume files
    /// ([`finalize`]), print the totals, and report the validation messages
    /// under `--validation`.
    ///
    /// # Errors
    ///
    /// Returns the [`Failure::Setup`] of [`finalize`] and of
    /// [`report_validation`].
    fn conclude(&self, ended: Ended) -> Result<Conclusion, Failure> {
        finalize(&self.state, &ended.run_dir, &ended.pending, ended.finished)?;
        print!("{}", ended.totals);
        println!(
            "{}",
            window_server::summary(self.ports, window_server::ports())
        );
        match (&self.known, ended.conclusion) {
            (Some(known), Conclusion::Run(verdict)) => {
                let new =
                    report_validation(&ended.occurrences, known, &ended.validated, &ended.run_dir)?;
                Ok(Conclusion::Validated { verdict, new })
            }
            (_, conclusion) => Ok(conclusion),
        }
    }
}

/// Why a test process runs, for its log and its claim on the activation.
#[derive(Clone, Copy)]
struct Occasion<'a> {
    /// The words for its log.
    what: &'a str,
    /// Whether it waits for the activation ([`Claim::before_test`]).
    needs_activation: bool,
}

/// Whether the test process of `unit` of `exe` for `selection` has to be
/// the active application ([`crate::model::Unit::needs_activation`]).
#[must_use]
pub fn needs_activation(exe: &Exe, unit: &str, selection: Select<'_>) -> bool {
    let key = match selection {
        Select::List => return false,
        Select::Whole => "*",
        Select::Key(name) => name,
    };
    exe.units
        .iter()
        .any(|of| of.name == unit && of.needs_activation.iter().any(|needs| needs == key))
}

/// The executable a test process of the suite `exe` on `leg` runs.
///
/// That is the copy of `source`, its program in the bundle or in
/// vkd3d-proton's dist, in the working directory ([`State::test_copy`]),
/// made when it is missing. A run writes nothing beside an executable in a
/// tree it did not make.
///
/// # Errors
///
/// Returns [`Failure::Setup`] when the copy cannot be made.
pub fn place_test(state: &State, exe: &str, leg: PeDir, source: &Path) -> Result<PathBuf, Failure> {
    let copy = state.test_copy(exe, leg, source);
    layout::place_test_copy(source, &copy).map_err(|e| {
        Failure::Setup(format!(
            "cannot copy {} to {}: {e}",
            source.display(),
            copy.display()
        ))
    })?;
    Ok(copy)
}

/// The environment of every Wine process of the invocation
/// ([`environment::wine_env`], with the rule of `--dxgi`), after a line for
/// each option that changes it.
fn run_env(
    options: &Options,
    state: &State,
    caller_env: Vec<(OsString, OsString)>,
) -> Vec<(OsString, OsString)> {
    let winedebug = options.winedebug.as_deref();
    if let Some(channels) = winedebug {
        println!(
            "conformance: WINEDEBUG={},{channels}: the traces are in the raw logs",
            environment::DEFAULT_WINEDEBUG
        );
    }
    let mut env = environment::wine_env(caller_env, &state.prefix(), &state.work(), winedebug);
    if let Some(dxgi) = options.dxgi {
        let rule = environment::dxgi_rule(dxgi);
        println!(
            "conformance: {}={} in every Wine process; baselines in {}",
            rule.0.display(),
            rule.1.display(),
            options.baselines.display()
        );
        env.push(rule);
    }
    env
}

/// What [`Prepared::run`] keeps of a run whose session has ended, for
/// [`Prepared::conclude`].
struct Ended {
    /// The totals line and the slowest tests.
    totals: String,
    run_dir: PathBuf,
    /// What `record` writes.
    pending: Vec<Pending>,
    /// The resume files to remove.
    finished: Vec<Resume>,
    occurrences: Vec<Occurrence>,
    /// The tests whose validation messages were read.
    validated: Vec<String>,
    conclusion: Conclusion,
}

/// The ending of a run that ended with `result`, after the check of
/// `wine.app` gave `changed` ([`seal::compare`]).
///
/// That is `result` when nothing changed, else [`Failure::Setup`] with the
/// message of the change, which `finish` in `main.rs` turns into an
/// interrupt when a stop was requested. An interrupted run keeps
/// [`Failure::Interrupted`] and its message is printed here, as is a
/// [`Failure::Setup`] it replaces. When `stopping`, that failure is not
/// printed, as `finish` would not, but the message is, since `finish`
/// prints only the interrupt.
///
/// # Errors
///
/// Returns the failure of `result` or the one for `changed`.
pub fn sealed<T>(
    result: Result<T, Failure>,
    changed: Result<(), String>,
    stopping: bool,
) -> Result<T, Failure> {
    let Err(changed) = changed else {
        return result;
    };
    match result {
        Err(Failure::Interrupted) => {
            eprintln!("conformance: {changed}");
            Err(Failure::Interrupted)
        }
        other => {
            if stopping {
                eprintln!("conformance: {changed}");
            } else if let Err(Failure::Setup(failure)) = &other {
                eprintln!("conformance: {failure}");
            }
            Err(Failure::Setup(changed))
        }
    }
}

/// Print the report of the validation messages of a run, write its detail
/// to [`validation::MESSAGES_FILE`] in `run_dir`, and return the number of
/// new pairs of a test and a message ID.
///
/// # Errors
///
/// Returns [`Failure::Setup`] when the detail cannot be written.
pub fn report_validation(
    occurrences: &[Occurrence],
    known: &Known,
    ran: &[String],
    run_dir: &Path,
) -> Result<usize, Failure> {
    let report = validation::report(occurrences, known, ran);
    let path = run_dir.join(validation::MESSAGES_FILE);
    fs::write(&path, &report.detail).map_err(|e| setup_io(&path, &e))?;
    print!("{}", report.summary);
    println!(
        "conformance: validation: every message by test is in {}",
        path.display()
    );
    Ok(report.new)
}

/// The triage file of the baselines in `baselines`, the directory of the
/// tree `dxgi`.
///
/// The directory of a tree other than the default may lack it, so its first
/// `record` needs no file made by hand: it then reads as one without notes.
/// The default directory must have one, so a mistyped `--baselines` stops
/// the run.
///
/// # Errors
///
/// Returns a message for a file that is missing where it must be, cannot
/// be read or does not parse.
pub fn load_triage(baselines: &Path, dxgi: Option<Dxgi>) -> Result<Triage, String> {
    let path = baselines.join(TRIAGE_FILE);
    if dxgi.is_some_and(|dxgi| dxgi != DEFAULT_DXGI) && !path.exists() {
        return Ok(Triage {
            notes: BTreeMap::new(),
        });
    }
    Triage::load(&path)
}

/// `<baselines>/<exe>.txt`.
fn baseline_path(baselines: &Path, exe: &str) -> PathBuf {
    baselines.join(format!("{exe}.txt"))
}

/// A setup failure for an I/O error on `path`.
fn setup_io(path: &Path, e: &std::io::Error) -> Failure {
    Failure::Setup(format!("{}: {e}", path.display()))
}

/// The state of one leg of an executable: its resume file and the
/// outcomes it holds.
struct LegRun {
    leg: PeDir,
    resume: Resume,
    first: Outcomes,
    confirm: Outcomes,
}

/// What the first pass of one executable gave.
struct FirstPass {
    results: BTreeMap<TestId, Outcome>,
    /// The keys in the order the pass ran them: leg by leg, the keys of each
    /// unit in the order of its listing.
    order: Vec<TestId>,
    /// The invocations whose run directories hold the log of each key
    /// ([`add_run`]).
    runs: Runs,
}

/// The ids of the invocations that ran each test, in the order of its
/// passes, each once: this one, or the one a resume record names.
type Runs = BTreeMap<TestId, Vec<String>>;

/// Add `run` to the invocations that ran `id`.
fn add_run(runs: &mut Runs, id: &TestId, run: String) {
    let ids = runs.entry(id.clone()).or_default();
    if !ids.contains(&run) {
        ids.push(run);
    }
}

/// Which test processes ran in the session's prefix since it was made
/// fresh. A test of an executable with `fresh_prefix` changes state of the
/// prefix that later tests read, such as the saved display mode and the
/// system parameters, so it runs in a fresh prefix, and so does the next
/// test of another executable.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum PrefixUse {
    /// None ran.
    Unused,
    /// Only those of executables without `fresh_prefix`.
    Shared,
    /// The last one was of an executable with `fresh_prefix`.
    Changed,
}

impl PrefixUse {
    /// Whether a test process of an executable with or without
    /// `fresh_prefix` needs a fresh prefix first.
    const fn needs_fresh(self, fresh_prefix: bool) -> bool {
        match self {
            Self::Unused => false,
            Self::Shared => fresh_prefix,
            Self::Changed => true,
        }
    }

    /// The use after a test process of an executable with or without
    /// `fresh_prefix`, in a prefix [`Self::needs_fresh`] made fresh when it
    /// had to.
    const fn after(fresh_prefix: bool) -> Self {
        if fresh_prefix {
            Self::Changed
        } else {
            Self::Shared
        }
    }
}

/// What every test of an invocation shares.
struct Runner<'a> {
    bundle: &'a Bundle,
    /// The dist of vkd3d-proton's test programs, when a plan runs them.
    vkd3d_proton: Option<&'a Vkd3dProtonTests>,
    /// The tree of Mullion's tests, when a plan runs them.
    mullion: Option<&'a MullionTests>,
    /// The cache of Microsoft's shader compilers, which [`prepare`] filled
    /// when a plan runs Mullion's tests.
    mullion_compilers: &'a Path,
    state: &'a State,
    /// The id of this invocation, whose directory `run_dir` is.
    run_id: String,
    run_dir: PathBuf,
    env: &'a [(OsString, OsString)],
    /// The channels of `--winedebug`, part of the resume scope.
    winedebug: Option<&'a str>,
    /// The tree of `--dxgi`, part of the resume scope and of where `record`
    /// keeps the raw logs.
    dxgi: Option<Dxgi>,
    /// `--stalled` and `--slow`, part of the resume scope
    /// ([`skipped_keys`]).
    also_run: AlsoRun,
    /// `--shader-validation`, which the mullion suite reads; part of the
    /// resume scope.
    shader_validation: Option<ShaderValidation>,
    /// `--validation`: the variables of [`validation::env`], which every
    /// test process gets on top of `env`; part of the resume scope.
    layer_env: Option<&'a [(OsString, OsString)]>,
    limits: Limits,
    session: Session<'a>,
    /// Which test processes ran in the session's prefix since it was made
    /// fresh.
    prefix: PrefixUse,
    /// The claim on the activation, settled before each test process.
    claim: Claim,
    stop: &'a AtomicBool,
    /// Each test run in this invocation: its time, label and status.
    timings: Vec<(Duration, String, Status)>,
    /// The tests taken from resume files.
    resumed: usize,
    /// Per executable, the keys its first pass took from the baseline
    /// ([`skipped_keys`]).
    skipped: Vec<(String, SkipCounts)>,
    started: Instant,
    /// The resume files of the executables that are done, removed once
    /// every executable is and the session has ended.
    finished: Vec<Resume>,
    /// The recorded executables, written after the resume files are gone.
    pending: Vec<Pending>,
    /// `--validation`: the messages of the layers in the tests' logs.
    occurrences: Vec<Occurrence>,
    /// `--validation`: the names of the tests whose logs were read.
    validated: Vec<String>,
}

impl Runner<'_> {
    /// The executable of `plan` on `leg`: a Wine test of the bundle, or
    /// vkd3d-proton's program of its dist, which [`prepare`] opened for
    /// every plan of [`Program::Vkd3dProton`]. For the mullion suite it is
    /// the `KEY` of the tree of its tests, whose digest identifies them in
    /// the resume state.
    fn test_exe(&self, plan: &Plan<'_>, leg: PeDir) -> PathBuf {
        match (plan.exe.program, self.vkd3d_proton, self.mullion) {
            (Program::Vkd3dProton, Some(tests), _) => tests.test_exe(leg),
            (Program::Mullion, _, Some(tests)) => tests.key_file(),
            _ => self.bundle.test_exe(leg, &plan.exe.name),
        }
    }

    /// `run` of one executable: the verdict of its diff, with the keys
    /// whose second run gave the baseline's result as unstable.
    fn run_exe(
        &mut self,
        plan: &Plan<'_>,
        header: &Header,
        baseline: &Baseline,
        triage: &Triage,
    ) -> Result<Verdict, Failure> {
        let exe = &plan.exe.name;
        let mut legs = self.open_legs(plan, Mode::Run, header)?;
        let FirstPass {
            results: first,
            order,
            mut runs,
        } = self.first_pass(plan, &mut legs, Some(baseline), triage)?;
        let report = diff::diff(exe, Some(baseline), header, &first, &plan.scope, triage);
        let again = run_again_in_order(&report, &order);
        if !again.is_empty() {
            check_window_server()?;
            check_controllers(plan.exe)?;
        }
        let mut second = BTreeMap::new();
        for (id, ran) in self.confirm_all(plan, &mut legs, again)? {
            add_run(&mut runs, &id, ran.run);
            second.insert(id, ran.outcome);
        }
        if self.layer_env.is_some() {
            self.read_validation(plan, &runs)?;
        }
        let decided = decide_run(exe, baseline, header, first, &second, &plan.scope, triage);
        print!("{}", decided.report.text());
        for (id, first) in &decided.unstable {
            println!(
                "unstable {exe} {id}: the first run gave {first}, the second the baseline's result"
            );
        }
        self.finished.extend(legs.into_iter().map(|leg| leg.resume));
        Ok(decided.verdict)
    }

    /// `record` of one executable: its new baseline, kept to be written
    /// once every executable is done; the number of unstable keys.
    fn record_exe(
        &mut self,
        plan: &Plan<'_>,
        header: &Header,
        old: Option<&Baseline>,
        baselines: &Path,
        triage: &Triage,
    ) -> Result<usize, Failure> {
        let exe = &plan.exe.name;
        let mut legs = self.open_legs(plan, Mode::Record, header)?;
        let FirstPass {
            results: first,
            order,
            mut runs,
        } = self.first_pass(plan, &mut legs, old, triage)?;
        let again = to_confirm_in_order(old, &first, &order);
        if !again.is_empty() {
            check_window_server()?;
            check_controllers(plan.exe)?;
        }
        let mut second = BTreeMap::new();
        for (id, ran) in self.confirm_all(plan, &mut legs, again)? {
            add_run(&mut runs, &id, ran.run);
            second.insert(id, ran.outcome);
        }
        let merge = decide_record(exe, old, header, &first, &second, &plan.scope)
            .map_err(|e| Failure::Setup(format!("{exe}: {e}")))?;
        let unstable = merge.unstable.len();
        self.finished.extend(legs.into_iter().map(|leg| leg.resume));
        self.pending.push(Pending::new(
            self.state, baselines, self.dxgi, plan, merge, runs,
        ));
        Ok(unstable)
    }

    /// The scope of the resume state of `plan`: its keys, and each option
    /// that changes how its tests run.
    fn resume_scope(&self, plan: &Plan<'_>) -> String {
        let scope = dxgi_scope(traced_scope(plan.scope_text(), self.winedebug), self.dxgi);
        let scope = validated_scope(scope, self.layer_env.is_some());
        shader_scope(skipped_scope(scope, self.also_run), self.shader_validation)
    }

    /// Open the resume file of each leg of `plan`.
    fn open_legs(
        &self,
        plan: &Plan<'_>,
        mode: Mode,
        header: &Header,
    ) -> Result<Vec<LegRun>, Failure> {
        let exe = &plan.exe.name;
        plan.legs
            .iter()
            .map(|&leg| {
                let path = self.test_exe(plan, leg);
                let digest = layout::file_digest(&path).map_err(|e| setup_io(&path, &e))?;
                let identity = Identity {
                    mode,
                    exe: exe.clone(),
                    leg,
                    digest,
                    scope: self.resume_scope(plan),
                    header: header.clone(),
                };
                let dir = self.state.resume();
                let opened = Resume::open(&dir, &identity).map_err(|e| setup_io(&dir, &e))?;
                if let Some(why) = &opened.discarded {
                    println!(
                        "conformance: {exe} {}: discarded the earlier state: {why}",
                        leg.as_str()
                    );
                }
                if !opened.records.is_empty() {
                    println!(
                        "conformance: {exe} {}: resuming with {} finished tests",
                        leg.as_str(),
                        opened.records.len()
                    );
                }
                let mut run = LegRun {
                    leg,
                    resume: opened.resume,
                    first: BTreeMap::new(),
                    confirm: BTreeMap::new(),
                };
                (run.first, run.confirm) = split_records(opened.records);
                Ok(run)
            })
            .collect()
    }

    /// Run every key of `plan` once, leg by leg, taking the resumed ones
    /// from the leg's state and those [`skipped_keys`] names from the
    /// baseline `old`; Mullion's tests in batches of its `run.py`
    /// ([`Self::mullion_first_pass`]).
    fn first_pass(
        &mut self,
        plan: &Plan<'_>,
        legs: &mut [LegRun],
        old: Option<&Baseline>,
        triage: &Triage,
    ) -> Result<FirstPass, Failure> {
        let skips = skipped_keys(old, plan, self.dxgi, self.also_run, triage);
        if plan.exe.program == Program::Mullion {
            return self.mullion_first_pass(plan, legs, old, &skips);
        }
        let mut results = BTreeMap::new();
        let mut order = Vec::new();
        let mut runs = Runs::new();
        let mut skipped = SkipCounts::default();
        for leg_run in legs {
            let leg = leg_run.leg;
            for unit in plan
                .exe
                .units
                .iter()
                .filter(|unit| plan.runs_unit(&unit.name))
            {
                check_window_server()?;
                check_controllers(plan.exe)?;
                let keys = match &unit.selection {
                    Selection::Whole => vec![Key::Whole],
                    Selection::Wrapped(_) => self.listed_keys(plan, leg, &unit.name)?,
                };
                for key in keys {
                    let id = TestId {
                        leg,
                        unit: unit.name.clone(),
                        key: key.clone(),
                    };
                    if let Some((skip, outcome)) = skips.get(&id) {
                        print_skipped(&plan.exe.name, &id, outcome);
                        skipped.add(*skip);
                        results.insert(id, *outcome);
                        continue;
                    }
                    let slot = (unit.name.clone(), key.clone());
                    let ran = if let Some(ran) = leg_run.first.get(&slot) {
                        self.resumed += 1;
                        ran.clone()
                    } else {
                        let outcome = self.run_test(plan, leg, &unit.name, &key, Pass::First)?;
                        let ran = Ran {
                            outcome,
                            run: self.run_id.clone(),
                        };
                        append(&mut leg_run.resume, Pass::First, &unit.name, &key, &ran)?;
                        ran
                    };
                    order.push(id.clone());
                    add_run(&mut runs, &id, ran.run);
                    results.insert(id, ran.outcome);
                }
            }
        }
        self.skipped.push((plan.exe.name.clone(), skipped));
        Ok(FirstPass {
            results,
            order,
            runs,
        })
    }

    /// Run each of `again` a second time, in this order, or take its second
    /// result from the state; Mullion's tests in batches of its `run.py`
    /// ([`Self::mullion_confirm`]).
    fn confirm_all(
        &mut self,
        plan: &Plan<'_>,
        legs: &mut [LegRun],
        again: Vec<TestId>,
    ) -> Result<Vec<(TestId, Ran)>, Failure> {
        if plan.exe.program == Program::Mullion {
            return self.mullion_confirm(plan, legs, again);
        }
        again
            .into_iter()
            .map(|id| {
                let ran = self.confirm(plan, legs, &id)?;
                Ok((id, ran))
            })
            .collect()
    }

    /// Run `id` a second time, or take its second result from the state.
    fn confirm(
        &mut self,
        plan: &Plan<'_>,
        legs: &mut [LegRun],
        id: &TestId,
    ) -> Result<Ran, Failure> {
        let leg_run = legs
            .iter_mut()
            .find(|run| run.leg == id.leg)
            .ok_or_else(|| Failure::Setup(format!("{id} is outside the run's legs")))?;
        if let Some(ran) = leg_run.confirm.get(&(id.unit.clone(), id.key.clone())) {
            self.resumed += 1;
            return Ok(ran.clone());
        }
        let outcome = self.run_test(plan, id.leg, &id.unit, &id.key, Pass::Confirm)?;
        let ran = Ran {
            outcome,
            run: self.run_id.clone(),
        };
        append(&mut leg_run.resume, Pass::Confirm, &id.unit, &id.key, &ran)?;
        Ok(ran)
    }

    /// The keys of `unit` the plan runs, in the order its listing prints
    /// them: all of them, or the `--only` ones, which the listing must
    /// print. Neither has those that do not run on the leg ([`leg_keys`]).
    fn listed_keys(
        &mut self,
        plan: &Plan<'_>,
        leg: PeDir,
        unit: &str,
    ) -> Result<Vec<Key>, Failure> {
        let listed = leg_keys(plan.exe, leg, unit, self.list(plan, leg, unit)?);
        let Some(only) = &plan.only else {
            return Ok(listed.into_iter().map(Key::Function).collect());
        };
        let only: BTreeSet<(String, Key)> = only
            .iter()
            .filter(|(of, key)| runs_on_leg(plan.exe, leg, of, key))
            .cloned()
            .collect();
        select_listed(&listed, &only, unit).map_err(|key| {
            Failure::Setup(format!(
                "{} {}: the listing of {unit} has no key {key}; it lists {}",
                plan.exe.name,
                leg.as_str(),
                listed.join(", ")
            ))
        })
    }

    /// The listing of `unit` on `leg`, which must be trustworthy and come
    /// from a process on the expected implementation.
    fn list(&mut self, plan: &Plan<'_>, leg: PeDir, unit: &str) -> Result<Vec<String>, Failure> {
        let exe = &plan.exe.name;
        let log = self
            .run_dir
            .join(leg.as_str())
            .join(exe)
            .join(format!("{unit}.list.log"));
        let occasion = Occasion {
            what: "listing",
            needs_activation: false,
        };
        let finished = self.spawn(plan, leg, unit, Select::List, &log, occasion)?;
        let label = format!("{exe} {} {unit}", leg.as_str());
        let see = format!("its output is in {}", log.display());
        if finished.ending == Ending::Stalled {
            return Err(Failure::Setup(format!(
                "{label}: the listing stalled; {see}"
            )));
        }
        let text = String::from_utf8_lossy(&finished.output);
        check_expect(&plan.expect, &text, &format!("{exe}_test.exe"))
            .map_err(|e| Failure::Setup(format!("{label}: {e}; {see}")))?;
        let stdout = String::from_utf8_lossy(&finished.stdout);
        if plan.exe.program == Program::Vkd3dProton {
            return vkd3d_output::parse_listing(&stdout, finished.ending)
                .map_err(|e| Failure::Setup(format!("{label}: {e}; {see}")));
        }
        let listing = output::parse_listing(&stdout, unit).map_err(|e| {
            let mut message = format!("{label}: the listing has no keys ({:?})", e.problem);
            for line in e.skips.iter().chain(&e.failures) {
                let _ = write!(message, "\n  {line}");
            }
            let _ = write!(message, "\n{see}");
            Failure::Setup(message)
        })?;
        if !listing.is_trustworthy() {
            let mut message = format!(
                "{label}: the listing's setup printed failures, so its keys are not trusted:"
            );
            for line in &listing.failures {
                let _ = write!(message, "\n  {line}");
            }
            let _ = write!(message, "\n{see}");
            return Err(Failure::Setup(message));
        }
        Ok(listing.keys)
    }

    /// Run one test, again after a session restart when a key was not
    /// reached, and print its progress line.
    ///
    /// Its second run waits for the activation, whatever the key: a result
    /// that differs from the baseline because the first ran in the
    /// background then shows as unstable and becomes no baseline unseen.
    fn run_test(
        &mut self,
        plan: &Plan<'_>,
        leg: PeDir,
        unit: &str,
        key: &Key,
        pass: Pass,
    ) -> Result<Outcome, Failure> {
        let exe = &plan.exe.name;
        let log = self
            .run_dir
            .join(leg.as_str())
            .join(exe)
            .join(unit)
            .join(layout::log_file(key));
        let selection = match key {
            Key::Whole => Select::Whole,
            Key::Function(name) => Select::Key(name),
        };
        let pass_name = match pass {
            Pass::First => "first",
            Pass::Confirm => "second",
        };
        let label = format!("{exe} {} {unit}/{key}", leg.as_str());
        let marked = needs_activation(plan.exe, unit, selection);
        let start = Instant::now();
        let waited = self.claim.waited();
        let mut attempt = 1;
        let outcome = loop {
            let what = format!("{pass_name} run, attempt {attempt}");
            let occasion = Occasion {
                what: &what,
                needs_activation: marked || pass == Pass::Confirm,
            };
            let handed = self.claim.handed();
            let finished = self.spawn(plan, leg, unit, selection, &log, occasion)?;
            if marked && self.claim.handed() == handed {
                println!(
                    "conformance: {label} needs the activation, but the runner did not hand it \
                     over; it may have run in the background"
                );
            }
            let text = String::from_utf8_lossy(&finished.output);
            if *key == Key::Whole && finished.ending != Ending::Stalled {
                check_expect(&plan.expect, &text, &format!("{exe}_test.exe")).map_err(|e| {
                    Failure::Setup(format!(
                        "{exe} {} {unit}: {e}; its output is in {}",
                        leg.as_str(),
                        log.display()
                    ))
                })?;
            }
            let stdout = String::from_utf8_lossy(&finished.stdout);
            let run = match plan.exe.program {
                Program::Vkd3dProton => {
                    vkd3d_output::parse_run(&stdout, unit, key, finished.ending)
                }
                Program::Wine | Program::Mullion => {
                    output::parse_run(&stdout, unit, key, finished.ending)
                }
            };
            append_log(
                &log,
                &format!(
                    "[conformance] parsed: {}{}\n",
                    run.outcome,
                    run.crash
                        .as_ref()
                        .map_or_else(String::new, |crash| format!(", {crash:?}"))
                ),
            )?;
            if run.outcome.status == Status::NotReached && attempt == 1 {
                self.session.restart()?;
                attempt += 1;
                continue;
            }
            break run.outcome;
        };
        let elapsed = start
            .elapsed()
            .saturating_sub(self.claim.waited().saturating_sub(waited));
        let note = if pass == Pass::Confirm {
            " (second run)"
        } else {
            ""
        };
        println!("{label} {outcome} {:.1}s{note}", elapsed.as_secs_f64());
        self.timings.push((elapsed, label, outcome.status));
        Ok(outcome)
    }

    /// Run the test process of `unit` on `leg` for `selection`
    /// ([`invocation`]), in a fresh prefix first when
    /// [`PrefixUse::needs_fresh`] says so and with the activation when
    /// `occasion` needs it, append its output and ending to `log`, and
    /// restart the session after a stall.
    fn spawn(
        &mut self,
        plan: &Plan<'_>,
        leg: PeDir,
        unit: &str,
        selection: Select<'_>,
        log: &Path,
        occasion: Occasion<'_>,
    ) -> Result<Finished, Failure> {
        let Occasion {
            what,
            needs_activation,
        } = occasion;
        if self.stop.load(Ordering::SeqCst) {
            return Err(Failure::Interrupted);
        }
        if self.prefix.needs_fresh(plan.exe.fresh_prefix) {
            self.session.renew()?;
        }
        self.prefix = PrefixUse::after(plan.exe.fresh_prefix);
        let dir = log.parent().unwrap_or(&self.run_dir).to_path_buf();
        fs::create_dir_all(&dir).map_err(|e| setup_io(&dir, &e))?;
        let exe_path = place_test(self.state, &plan.exe.name, leg, &self.test_exe(plan, leg))?;
        let (extra_args, extra_env) = invocation(plan.exe.program, unit, selection);
        let mut args = vec![exe_path.clone().into_os_string()];
        args.extend(extra_args.iter().map(OsString::from));
        let mut env = self.env.to_vec();
        env.extend(
            extra_env
                .iter()
                .map(|(name, value)| (OsString::from(name), OsString::from(value))),
        );
        if let Some(layer_env) = self.layer_env {
            env.extend(layer_env.iter().cloned());
        }
        let spec = Spec {
            program: &self.bundle.wine,
            args: &args,
            env: &env,
            cwd: &self.state.work(),
        };
        let sampler = Sampler {
            tool: PathBuf::from(SAMPLE_TOOL),
            dir,
            stem: log
                .file_stem()
                .map_or_else(String::new, |stem| stem.to_string_lossy().into_owned()),
            wineserver: Some(self.session.server()),
        };
        self.claim.before_test(needs_activation, self.stop)?;
        let finished = exec::run_tree(&spec, &self.limits, Some(&sampler), None, self.stop)
            .map_err(|e| match e {
                exec::Error::Interrupted => Failure::Interrupted,
                e => Failure::Setup(format!("{} {e}", self.bundle.wine.display())),
            })?;
        let mut selected = String::new();
        for (name, value) in &extra_env {
            let _ = write!(selected, " {name}={value}");
        }
        let mut text = format!(
            "[conformance] {what}:{selected} {} {} {}\n",
            self.bundle.wine.display(),
            exe_path.display(),
            extra_args.join(" ")
        );
        text.push_str(&String::from_utf8_lossy(&finished.output));
        if !text.ends_with('\n') {
            text.push('\n');
        }
        text.push_str(&finished.trailer(&self.limits));
        append_log(log, &text)?;
        if finished.ending == Ending::Stalled {
            self.session.restart()?;
        }
        if self.layer_env.is_some() {
            let scan = validation::scan(&String::from_utf8_lossy(&finished.output));
            if scan.without_layer() > 0 {
                return Err(Failure::Setup(format!(
                    "{} {} {unit}: {} of the {} Vulkan instances of the {what} ran without {}; \
                     its output is in {}",
                    plan.exe.name,
                    leg.as_str(),
                    scan.without_layer(),
                    scan.instances,
                    validation::LAYER,
                    log.display()
                )));
            }
        }
        Ok(finished)
    }

    /// Read the validation messages of the logs of the tests of `plan`, in
    /// the directory of each invocation in `runs` that ran one, resumed
    /// tests included, and of this run's listings of its units.
    ///
    /// # Errors
    ///
    /// Returns [`Failure::Setup`] for a log that is missing
    /// ([`validation_logs`]) or cannot be read and for a leg in which no
    /// test process created a Vulkan instance: then none ran under the
    /// layers, which cannot be told from a loader that logged nothing.
    fn read_validation(&mut self, plan: &Plan<'_>, runs: &Runs) -> Result<(), Failure> {
        let exe = &plan.exe.name;
        let mut logs = validation_logs(self.state, exe, runs)?;
        for &leg in &plan.legs {
            for unit in plan.exe.units.iter().filter(|u| plan.runs_unit(&u.name)) {
                let log = self
                    .run_dir
                    .join(leg.as_str())
                    .join(exe)
                    .join(format!("{}.list.log", unit.name));
                if log.is_file() {
                    logs.push((
                        format!("{exe}/{}/listing", unit.name),
                        format!("{exe} {} {} listing", leg.as_str(), unit.name),
                        leg,
                        log,
                    ));
                }
            }
        }
        let mut instances: BTreeMap<PeDir, usize> = plan.legs.iter().map(|&leg| (leg, 0)).collect();
        for (test, label, leg, log) in logs {
            let bytes = fs::read(&log).map_err(|e| setup_io(&log, &e))?;
            let scan = validation::scan(&String::from_utf8_lossy(&bytes));
            *instances.entry(leg).or_default() += scan.instances;
            for message in scan.messages {
                self.occurrences.push(Occurrence {
                    test: test.clone(),
                    label: label.clone(),
                    log: log.clone(),
                    message,
                });
            }
            self.validated.push(test);
        }
        if let Some((leg, _)) = instances.iter().find(|(_, count)| **count == 0) {
            return Err(Failure::Setup(format!(
                "{exe} {}: no test process created a Vulkan instance, so none ran under the \
                 validation layers: the tests run do not reach Vulkan, or the loader logged \
                 nothing; the logs are in {}",
                leg.as_str(),
                self.run_dir.display()
            )));
        }
        Ok(())
    }

    /// The totals of the invocation, the keys it took from the baselines and
    /// its slowest tests.
    fn totals(&self) -> String {
        let mut counts = String::new();
        for status in Status::ALL {
            let count = self.timings.iter().filter(|(_, _, s)| *s == status).count();
            let _ = write!(counts, ", {count} {status}");
        }
        let mut text = format!(
            "conformance: {} tests run, {} resumed, in {:.1} s{counts}\n",
            self.timings.len(),
            self.resumed,
            self.started.elapsed().as_secs_f64()
        );
        text.push_str(&skipped_summary(&self.skipped));
        let mut slowest: Vec<&(Duration, String, Status)> = self.timings.iter().collect();
        slowest.sort_by_key(|timing| std::cmp::Reverse(timing.0));
        if !slowest.is_empty() {
            text.push_str("conformance: the slowest tests:\n");
        }
        for (elapsed, label, status) in slowest.into_iter().take(SLOWEST) {
            let _ = writeln!(text, "  {:7.1}s {label} {status}", elapsed.as_secs_f64());
        }
        text
    }
}

/// Print the progress line of `id` of `exe`, which the first pass took from
/// the baseline with `outcome` ([`skipped_keys`]).
fn print_skipped(exe: &str, id: &TestId, outcome: &Outcome) {
    println!("{exe} {id} {outcome} (baseline, not run)");
}

/// The summary's lines per executable whose first pass took keys from the
/// baseline ([`skipped_keys`]), one for each kind it took, with `skipped`
/// the counts of each.
#[must_use]
pub fn skipped_summary(skipped: &[(String, SkipCounts)]) -> String {
    let mut text = String::new();
    for (exe, counts) in skipped {
        for (count, why, option) in [
            (counts.stalled, "their baseline is stall", "--stalled"),
            (counts.slow, "the triage marks them slow", "--slow"),
        ] {
            if count > 0 {
                let _ = writeln!(
                    text,
                    "conformance: {exe}: {count} keys not run: {why}; {option} runs them"
                );
            }
        }
    }
    text
}

/// Stop before the next unit or second pass when WindowServer's Mach ports
/// are above [`PORT_THRESHOLD`]; warn when they cannot be read.
fn check_window_server() -> Result<(), Failure> {
    if let Some(warning) =
        window_server::between_units(window_server::ports()).map_err(Failure::Setup)?
    {
        println!("{warning}");
    }
    Ok(())
}

/// Stop before the next unit or second pass of `exe` when its tests need no
/// game controller attached and macOS lists one: one attached after the
/// run started.
fn check_controllers(exe: &Exe) -> Result<(), Failure> {
    if exe.no_game_controller {
        controllers::refusal(&exe.name, controllers::listed()).map_err(Failure::Setup)?;
    }
    Ok(())
}

/// Append one finished test to a leg's resume file.
fn append(
    resume: &mut Resume,
    pass: Pass,
    unit: &str,
    key: &Key,
    ran: &Ran,
) -> Result<(), Failure> {
    resume
        .append(&Record {
            pass,
            run: ran.run.clone(),
            unit: unit.to_owned(),
            key: key.clone(),
            outcome: ran.outcome,
        })
        .map_err(|e| Failure::Setup(format!("cannot write the resume state: {e}")))
}

/// One finished run of a test: its outcome and the id of the invocation
/// that ran it, whose run directory holds its log.
#[derive(Clone, PartialEq, Eq, Debug)]
pub struct Ran {
    pub outcome: Outcome,
    pub run: String,
}

/// The first-pass and the second-pass runs of a leg's resume records, each
/// by unit and key; a later record of a key replaces an earlier one of its
/// pass.
#[must_use]
pub fn split_records(records: Vec<Record>) -> (Outcomes, Outcomes) {
    let mut first = BTreeMap::new();
    let mut confirm = BTreeMap::new();
    for record in records {
        let slot = match record.pass {
            Pass::First => &mut first,
            Pass::Confirm => &mut confirm,
        };
        slot.insert(
            (record.unit, record.key),
            Ran {
                outcome: record.outcome,
                run: record.run,
            },
        );
    }
    (first, confirm)
}

/// The finished runs of one pass of one leg by unit and key.
pub type Outcomes = BTreeMap<(String, Key), Ran>;

/// The keys `run` runs a second time, each with its baseline outcome: those
/// whose change gates and that the run listed.
#[must_use]
pub fn run_again(report: &diff::Report) -> Vec<(TestId, Outcome)> {
    report
        .changes
        .iter()
        .filter(|change| change.run.is_some() && change.class().is_some())
        .filter_map(|change| Some((change.id.clone(), change.baseline?)))
        .collect()
}

/// The keys [`run_again`] names, in `order`, the order the first pass ran
/// them, so that their second runs follow each other as in a whole leg.
fn run_again_in_order(report: &diff::Report, order: &[TestId]) -> Vec<TestId> {
    in_order(run_again(report).into_iter().map(|(id, _)| id), order)
}

/// The keys [`record::to_confirm`] names, in `order`, the order the first
/// pass ran them.
fn to_confirm_in_order(
    old: Option<&Baseline>,
    first: &BTreeMap<TestId, Outcome>,
    order: &[TestId],
) -> Vec<TestId> {
    in_order(record::to_confirm(old, first), order)
}

/// `ids` sorted by their place in `order`; an id `order` lacks comes after
/// those it has, in the order of `ids`.
fn in_order(ids: impl IntoIterator<Item = TestId>, order: &[TestId]) -> Vec<TestId> {
    let place: BTreeMap<&TestId, usize> = order
        .iter()
        .enumerate()
        .map(|(index, id)| (id, index))
        .collect();
    let mut ids: Vec<TestId> = ids.into_iter().collect();
    ids.sort_by_key(|id| place.get(id).copied().unwrap_or(usize::MAX));
    ids
}

/// What `run` concludes for one executable.
pub struct RunDecision {
    /// The diff of the results, the unstable keys at their baseline
    /// outcome.
    pub report: diff::Report,
    /// The unstable keys with their first outcome.
    pub unstable: Vec<(TestId, Outcome)>,
    /// The report's verdict, at least [`Verdict::Unstable`] when a key is.
    pub verdict: Verdict,
}

/// Decide `run` for one executable from its `first` pass and the `second`
/// outcomes of the keys [`run_again`] named.
///
/// A key whose second outcome is its baseline's is unstable: the diff takes
/// the baseline's outcome for it, so it is no regression, and the verdict
/// is at least [`Verdict::Unstable`]. Any other key keeps its first
/// outcome; a second outcome of a key `run_again` did not name is ignored.
#[must_use]
pub fn decide_run(
    exe: &str,
    baseline: &Baseline,
    header: &Header,
    first: BTreeMap<TestId, Outcome>,
    second: &BTreeMap<TestId, Outcome>,
    scope: &Scope,
    triage: &Triage,
) -> RunDecision {
    let report = diff::diff(exe, Some(baseline), header, &first, scope, triage);
    let mut results = first;
    let mut unstable = Vec::new();
    for (id, expected) in run_again(&report) {
        if second.get(&id) == Some(&expected)
            && let Some(first) = results.insert(id.clone(), expected)
        {
            unstable.push((id, first));
        }
    }
    let report = diff::diff(exe, Some(baseline), header, &results, scope, triage);
    let verdict = if unstable.is_empty() {
        report.verdict()
    } else {
        report.verdict().max(Verdict::Unstable)
    };
    RunDecision {
        report,
        unstable,
        verdict,
    }
}

/// Decide `record` for one executable: its new baseline.
///
/// The baseline comes from the `old` one, the `first` pass and the
/// `second` outcomes of the keys [`record::to_confirm`] named, with the
/// keys whose two outcomes differ written as [`record::unstable`] gives
/// them; a second outcome of another key is ignored.
///
/// # Errors
///
/// As [`record::merge`].
pub fn decide_record(
    exe: &str,
    old: Option<&Baseline>,
    header: &Header,
    first: &BTreeMap<TestId, Outcome>,
    second: &BTreeMap<TestId, Outcome>,
    scope: &Scope,
) -> Result<record::Merge, RecordError> {
    let confirm = record::to_confirm(old, first);
    let unstable = record::unstable(&confirm, first, second);
    record::merge(exe, old, header, first, scope, &unstable)
}

/// End an invocation whose executables are all done and whose session has
/// ended: write what `record` recorded, then remove the resume files.
///
/// Every step that can fail comes before anything is discarded, in this
/// order, and an error or a kill at each point leaves:
///
/// 1. Each `baseline-raw/<exe>` is claimed: an unmarked directory or a
///    symbolic link fails here. The old baselines and the resume files
///    stay.
/// 2. Each baseline is written to `<exe>.txt.new` beside its file. The old
///    baselines and the resume files stay; a `.txt.new` left behind is
///    replaced by the next record.
/// 3. The `.txt.new` files are renamed into place, one rename each. A kill
///    between two renames leaves the renamed baselines new and the others
///    old, with the resume files.
/// 4. The raw logs are copied. The new baselines and the resume files
///    stay; a resumed `record` takes every result from them and writes the
///    same baselines, though it may count fewer unstable keys, since it
///    compares with the new baselines.
/// 5. The resume files are removed.
///
/// # Errors
///
/// Returns [`Failure::Setup`] for the first step that fails.
fn finalize(
    state: &State,
    run_dir: &Path,
    pending: &[Pending],
    finished: Vec<Resume>,
) -> Result<(), Failure> {
    for record in pending {
        layout::claim_inner(&record.raw, BASELINE_RAW_TREE).map_err(Failure::Setup)?;
    }
    let mut written = Vec::new();
    for record in pending {
        let new = record.path.with_extension("txt.new");
        if let Some(dir) = new.parent() {
            fs::create_dir_all(dir).map_err(|e| setup_io(dir, &e))?;
        }
        fs::write(&new, record.merge.baseline.to_text()).map_err(|e| setup_io(&new, &e))?;
        written.push((new, &record.path));
    }
    for (new, path) in written {
        fs::rename(&new, path).map_err(|e| setup_io(path, &e))?;
    }
    for record in pending {
        copy_raw(state, run_dir, record)?;
        print!("{}", record.merge.text());
        println!("conformance: wrote {}", record.path.display());
    }
    for resume in finished {
        resume
            .finish()
            .map_err(|e| Failure::Setup(format!("cannot remove the resume state: {e}")))?;
    }
    Ok(())
}

/// Replace the recorded raw logs of a recorded executable with the logs of
/// its tests and this run's listings. A test whose passes ran in two
/// invocations, one of them resumed, gets both logs in one file; a log
/// whose run directory was deleted is named in a line and left out. A
/// record of all tests replaces the directory; a smaller one replaces their
/// files.
fn copy_raw(state: &State, run_dir: &Path, pending: &Pending) -> Result<(), Failure> {
    let exe = &pending.exe;
    let dest = &pending.raw;
    if pending.all {
        layout::fresh_dir(dest, BASELINE_RAW_TREE)
    } else {
        layout::claim_inner(dest, BASELINE_RAW_TREE)
    }
    .map_err(Failure::Setup)?;
    // Each target with its sources: a test's log from each invocation that
    // ran one of its passes, one after the other.
    let mut copies: Vec<(Vec<PathBuf>, PathBuf)> = Vec::new();
    for (id, runs) in &pending.runs {
        let Logs {
            found: sources,
            missing,
        } = logs_of(state, exe, id, runs);
        for log in &missing {
            println!("{}", missing_log(exe, id, log));
        }
        if !sources.is_empty() {
            let file = Path::new(&id.unit).join(layout::log_file(&id.key));
            copies.push((sources, dest.join(id.leg.as_str()).join(file)));
        }
    }
    for &leg in &pending.legs {
        let dir = run_dir.join(leg.as_str()).join(exe);
        let Ok(entries) = fs::read_dir(&dir) else {
            continue;
        };
        for entry in entries.flatten() {
            let name = entry.file_name();
            if name.to_string_lossy().ends_with(".list.log") {
                copies.push((vec![entry.path()], dest.join(leg.as_str()).join(name)));
            }
        }
    }
    for (sources, target) in copies {
        if let Some(parent) = target.parent() {
            fs::create_dir_all(parent).map_err(|e| setup_io(parent, &e))?;
        }
        let mut text = Vec::new();
        for source in &sources {
            text.extend(fs::read(source).map_err(|e| setup_io(source, &e))?);
        }
        fs::write(&target, text).map_err(|e| setup_io(&target, &e))?;
    }
    Ok(())
}

/// The raw logs of one test in the directories of the invocations that ran
/// it.
#[derive(PartialEq, Eq, Debug)]
struct Logs {
    /// The logs there are, in the order of the invocations.
    found: Vec<PathBuf>,
    /// The logs of invocations whose run directory no longer has them, as
    /// after a run directory was deleted by hand.
    missing: Vec<PathBuf>,
}

/// The raw logs of `id` of `exe`, `<leg>/<exe>/<unit>/<key>.log` in the
/// directory of each invocation of `runs`, in that order.
fn logs_of(state: &State, exe: &str, id: &TestId, runs: &[String]) -> Logs {
    let rel = Path::new(id.leg.as_str())
        .join(exe)
        .join(&id.unit)
        .join(layout::log_file(&id.key));
    let (found, missing) = runs
        .iter()
        .map(|run| state.runs().join(run).join(&rel))
        .partition(|path| path.is_file());
    Logs { found, missing }
}

/// The line that says the log of `id` of `exe` is missing at `log`.
fn missing_log(exe: &str, id: &TestId, log: &Path) -> String {
    format!(
        "conformance: {exe} {id}: its log {} is missing; the run directory of the invocation \
         that ran it was deleted",
        log.display()
    )
}

/// The logs of each test of `exe` in `runs` for the validation scan, each
/// with the test's name and label and its leg.
///
/// # Errors
///
/// Returns [`Failure::Setup`], after a line per missing log, when a test's
/// log is missing: the scan would not see its messages.
fn validation_logs(
    state: &State,
    exe: &str,
    runs: &Runs,
) -> Result<Vec<(String, String, PeDir, PathBuf)>, Failure> {
    let mut logs = Vec::new();
    let mut missing = 0;
    for (id, ids) in runs {
        let found = logs_of(state, exe, id, ids);
        for log in &found.missing {
            println!("{}", missing_log(exe, id, log));
            missing += 1;
        }
        for log in found.found {
            logs.push((
                format!("{exe}/{}/{}", id.unit, id.key),
                format!("{exe} {} {}/{}", id.leg.as_str(), id.unit, id.key),
                id.leg,
                log,
            ));
        }
    }
    if missing > 0 {
        return Err(Failure::Setup(format!(
            "{exe}: {missing} logs of tests taken from the resume files are missing, so their \
             validation messages cannot be read; run the suite again without the resume state"
        )));
    }
    Ok(logs)
}

/// A recorded executable whose baseline and raw logs are written once
/// every executable of the invocation is done.
struct Pending {
    exe: String,
    legs: Vec<PeDir>,
    /// Whether the record covers every test, so the raw logs are replaced
    /// as a whole.
    all: bool,
    path: PathBuf,
    /// Where its raw logs go ([`State::baseline_raw_on`]).
    raw: PathBuf,
    merge: record::Merge,
    /// The invocations that ran each recorded test.
    runs: Runs,
}

impl Pending {
    /// The record of `merge` over `plan` on the tree `dxgi` of `--dxgi`,
    /// whose baseline goes into `baselines`, that tree's directory
    /// ([`baseline::dxgi_dir`]), and names the tree ([`Baseline::dxgi`]), and
    /// whose raw logs go into the tree's `baseline-raw` of `state`.
    fn new(
        state: &State,
        baselines: &Path,
        dxgi: Option<Dxgi>,
        plan: &Plan<'_>,
        mut merge: record::Merge,
        runs: Runs,
    ) -> Self {
        let exe = &plan.exe.name;
        merge.baseline.dxgi = baseline::other_tree(dxgi);
        Self {
            exe: exe.clone(),
            legs: plan.legs.clone(),
            all: matches!(plan.scope, Scope::All),
            path: baseline_path(baselines, exe),
            raw: state.baseline_raw_on(exe, dxgi),
            merge,
            runs,
        }
    }
}

/// Append `text` to the raw log `path`.
fn append_log(path: &Path, text: &str) -> Result<(), Failure> {
    OpenOptions::new()
        .create(true)
        .append(true)
        .open(path)
        .and_then(|mut file| file.write_all(text.as_bytes()))
        .map_err(|e| setup_io(path, &e))
}

pub mod mullion;

#[cfg(test)]
mod tests;
