//! `perf`: the same workloads on two engines, alternating between them, and
//! a limit per workload on how much slower the new engine may be.
//!
//! The workloads are those of `bench/engine.c`, which `bench/engine.sh`
//! builds before it runs this command with the last release's bundle as the
//! base. [`execute`] starts a session ([`crate::session`]) of each bundle
//! with a prefix of its own, runs every workload on both in each round, and
//! compares the fastest time of each engine. A workload over its limit is
//! measured again before it counts as slower.
//!
//! The programs time themselves, so neither the start of a process nor the
//! watchdog's poll is in a time.

use std::{
    ffi::OsString,
    fmt::Write as _,
    fs,
    path::{Path, PathBuf},
    sync::atomic::AtomicBool,
    time::{Duration, SystemTime},
};

use crate::{
    environment,
    exec::{self, Limits, Spec},
    header::{self, Header},
    layout::{self, Bundle, State},
    model::PeDir,
    output::Ending,
    session::{Failure, Session},
};

/// The tree name of the state directory of one engine.
const STATE_TREE: &str = "perf";

/// A workload ends within a few seconds, and each prints one line at its
/// end.
const LIMITS: Limits = Limits {
    idle: Duration::from_secs(60),
    total: Duration::from_secs(60),
};

/// One workload of `bench/engine.c` on one architecture.
pub struct Workload {
    name: &'static str,
    leg: PeDir,
    /// The highest ratio of the new engine's time to the base's that is not
    /// slower.
    limit: f64,
}

impl Workload {
    /// The architecture as the names of the programs spell it.
    const fn arch(&self) -> &'static str {
        match self.leg {
            PeDir::I386 => "i686",
            PeDir::X86_64 => "x86_64",
            PeDir::Aarch64 => "aarch64",
        }
    }

    /// The name in the table and in the log names.
    fn label(&self) -> String {
        format!("{}-{}", self.name, self.arch())
    }
}

/// The workloads in the order they run, with their limits.
///
/// A limit is 1.05 plus twice the noise, rounded up to the next 0.05. The noise
/// is the widest difference from 1, in either direction, of the ratios that
/// `--repeat` prints for an engine against a copy of itself. For `loader` and
/// `coldstart` it also covers single rounds beside other work.
pub const WORKLOADS: [Workload; 20] = [
    workload("loader", PeDir::X86_64, 1.25),
    workload("loader", PeDir::I386, 1.25),
    workload("coldstart", PeDir::X86_64, 1.2),
    workload("coldstart", PeDir::I386, 1.2),
    workload("exceptions", PeDir::X86_64, 1.1),
    workload("exceptions", PeDir::I386, 1.1),
    workload("syscalls", PeDir::X86_64, 1.1),
    workload("syscalls", PeDir::I386, 1.1),
    workload("server", PeDir::X86_64, 1.1),
    workload("threads", PeDir::X86_64, 1.15),
    workload("threads", PeDir::I386, 1.15),
    workload("integer", PeDir::X86_64, 1.1),
    workload("integer", PeDir::I386, 1.1),
    workload("sse", PeDir::X86_64, 1.1),
    workload("sse", PeDir::I386, 1.1),
    workload("x87", PeDir::X86_64, 1.15),
    workload("x87", PeDir::I386, 1.1),
    workload("d3d11", PeDir::X86_64, 1.1),
    workload("d3d11", PeDir::I386, 1.1),
    workload("d3d12", PeDir::X86_64, 1.1),
];

const fn workload(name: &'static str, leg: PeDir, limit: f64) -> Workload {
    Workload { name, leg, limit }
}

/// What `perf` compares and how.
pub struct Options {
    /// The bundle the times are compared with.
    pub base: PathBuf,
    /// The bundle that must not be slower.
    pub bundle: PathBuf,
    /// The directory of `engine-<arch>.exe` and `coldstart-<arch>.exe`.
    pub programs: PathBuf,
    /// The directory of the two engines' state directories.
    pub state: PathBuf,
    /// How often each workload runs on each engine.
    pub rounds: usize,
    /// The names of the workloads to run; every one when empty.
    pub only: Vec<String>,
    /// Compare this many times and print the range of the ratios instead of
    /// a verdict.
    pub repeat: Option<usize>,
}

/// How a comparison ended.
#[derive(Debug, PartialEq, Eq)]
pub enum Verdict {
    /// No workload is slower than its limit.
    Within,
    /// The workloads slower than their limit.
    Slower(Vec<String>),
    /// `--repeat` printed the ranges and judged nothing.
    Repeated,
}

impl Verdict {
    /// 1 when a workload is slower than its limit, else 0.
    #[must_use]
    pub const fn exit_code(&self) -> u8 {
        match self {
            Self::Within | Self::Repeated => 0,
            Self::Slower(_) => 1,
        }
    }

    /// The last line the command prints.
    #[must_use]
    pub fn last_line(&self) -> String {
        match self {
            Self::Within => String::from("conformance: no workload is slower than its limit"),
            Self::Slower(labels) => {
                format!("conformance: slower than the limit: {}", labels.join(", "))
            }
            Self::Repeated => String::from("conformance: the limits belong above these ratios"),
        }
    }
}

/// The times of one workload in milliseconds.
#[derive(Default)]
struct Times {
    base: Vec<f64>,
    new: Vec<f64>,
}

impl Times {
    /// The fastest time on the new engine by the fastest on the base. The
    /// noise of a machine only ever adds time, so the fastest runs differ
    /// least from one comparison to the next.
    fn ratio(&self) -> f64 {
        fastest(&self.new) / fastest(&self.base)
    }
}

fn fastest(times: &[f64]) -> f64 {
    times.iter().copied().fold(f64::INFINITY, f64::min)
}

/// One of the two engines, running.
struct Engine<'a> {
    side: &'static str,
    bundle: &'a Bundle,
    env: &'a [(OsString, OsString)],
    work: PathBuf,
}

/// The comparison of two running engines.
struct Comparison<'a> {
    base: Engine<'a>,
    new: Engine<'a>,
    programs: &'a Path,
    logs: PathBuf,
    rounds: usize,
    stop: &'a AtomicBool,
}

impl Comparison<'_> {
    /// Run `workload` once on `engine` and return its time.
    fn run(&self, engine: &Engine<'_>, workload: &Workload) -> Result<f64, Failure> {
        let label = workload.label();
        let args = [
            self.programs
                .join(format!("engine-{}.exe", workload.arch()))
                .into_os_string(),
            OsString::from(workload.name),
        ];
        let spec = Spec {
            program: &engine.bundle.wine,
            args: &args,
            env: engine.env,
            cwd: &engine.work,
        };
        let finished =
            exec::run_tree(&spec, &LIMITS, None, None, self.stop).map_err(|e| match e {
                exec::Error::Interrupted => Failure::Interrupted,
                e => Failure::Setup(format!("{label} on the {} engine {e}", engine.side)),
            })?;
        if let (Ending::Exited(0), Some(time)) =
            (finished.ending, parse_time(&finished.stdout, workload.name))
        {
            return Ok(time);
        }
        let log = self.logs.join(format!("{label}-{}.log", engine.side));
        let mut output = finished.output.clone();
        output.extend_from_slice(finished.trailer(&LIMITS).as_bytes());
        fs::write(&log, output).map_err(|e| Failure::Setup(format!("{}: {e}", log.display())))?;
        Err(Failure::Setup(format!(
            "{label} gave no time on the {} engine; its output is in {}",
            engine.side,
            log.display()
        )))
    }

    /// Run each of `workloads` on both engines in every round and add the
    /// times to the workload's `times`. Which engine goes first changes with
    /// each round and each workload.
    fn measure(&self, workloads: &[&Workload], times: &mut [Times]) -> Result<(), Failure> {
        for round in 0..self.rounds {
            for (index, (workload, times)) in workloads.iter().zip(times.iter_mut()).enumerate() {
                if (round + index) % 2 == 0 {
                    times.base.push(self.run(&self.base, workload)?);
                    times.new.push(self.run(&self.new, workload)?);
                } else {
                    times.new.push(self.run(&self.new, workload)?);
                    times.base.push(self.run(&self.base, workload)?);
                }
            }
        }
        Ok(())
    }

    /// Compare the engines once, measure what is over its limit again, and
    /// print the table.
    fn judge(&self, workloads: &[&Workload]) -> Result<Verdict, Failure> {
        let mut times: Vec<Times> = workloads.iter().map(|_| Times::default()).collect();
        self.measure(workloads, &mut times)?;
        for (&workload, times) in workloads.iter().zip(&mut times) {
            if times.ratio() > workload.limit {
                println!(
                    "conformance: {} is at {:.3}, over its limit {:.2}; measuring it again",
                    workload.label(),
                    times.ratio(),
                    workload.limit
                );
                self.measure(&[workload], std::slice::from_mut(times))?;
            }
        }
        print!("{}", table(workloads, &times));
        Ok(verdict(workloads, &times))
    }

    /// Compare the engines `count` times, each with times of its own, and
    /// print the lowest and highest ratio of each workload.
    fn repeat(&self, workloads: &[&Workload], count: usize) -> Result<Verdict, Failure> {
        let mut ratios: Vec<Vec<f64>> = vec![Vec::new(); workloads.len()];
        for index in 1..=count {
            let mut times: Vec<Times> = workloads.iter().map(|_| Times::default()).collect();
            self.measure(workloads, &mut times)?;
            println!("conformance: comparison {index} of {count}");
            print!("{}", table(workloads, &times));
            for (ratios, times) in ratios.iter_mut().zip(&times) {
                ratios.push(times.ratio());
            }
        }
        print!("{}", ranges(workloads, &ratios));
        Ok(Verdict::Repeated)
    }
}

/// Compare the two bundles of `options` and print the table.
///
/// # Errors
///
/// Returns [`Failure::Setup`] when an option names no workload, a bundle or
/// a program is missing, both bundles are one directory, a session does not
/// start, or a workload fails or hangs on either engine, and
/// [`Failure::Interrupted`] when `stop` is set meanwhile.
pub fn execute(
    options: &Options,
    caller_env: &[(OsString, OsString)],
    stop: &AtomicBool,
) -> Result<Verdict, Failure> {
    let workloads = select(&options.only).map_err(Failure::Setup)?;
    check_programs(&options.programs, &workloads).map_err(Failure::Setup)?;
    let programs = std::path::absolute(&options.programs)
        .map_err(|e| Failure::Setup(format!("{}: {e}", options.programs.display())))?;
    let base = Bundle::open(&options.base).map_err(Failure::Setup)?;
    let new = Bundle::open(&options.bundle).map_err(Failure::Setup)?;
    if is_same_dir(&base.dir, &new.dir) {
        return Err(Failure::Setup(format!(
            "both bundles are {}; to compare an engine with itself, copy the bundle with `cp -cR` \
             and name the copy as the base",
            base.dir.display()
        )));
    }
    print_builds(&base, &new).map_err(Failure::Setup)?;

    let claim = |side| State::claim_tree(&options.state.join(side), STATE_TREE);
    let base_state = claim("base").map_err(Failure::Setup)?;
    let new_state = claim("new").map_err(Failure::Setup)?;
    let logs = new_state.runs().join(layout::run_id(SystemTime::now()));
    fs::create_dir_all(&logs).map_err(|e| Failure::Setup(format!("{}: {e}", logs.display())))?;
    let base_env = engine_env(caller_env, &base_state);
    let new_env = engine_env(caller_env, &new_state);
    let mut base_session = Session::start(
        &base,
        &base_state,
        &base_env,
        &logs.join("session-base.log"),
        stop,
    )?;
    let mut new_session = Session::start(
        &new,
        &new_state,
        &new_env,
        &logs.join("session-new.log"),
        stop,
    )?;

    let comparison = Comparison {
        base: Engine {
            side: "base",
            bundle: &base,
            env: &base_env,
            work: base_state.work(),
        },
        new: Engine {
            side: "new",
            bundle: &new,
            env: &new_env,
            work: new_state.work(),
        },
        programs: &programs,
        logs,
        rounds: options.rounds,
        stop,
    };
    let verdict = options.repeat.map_or_else(
        || comparison.judge(&workloads),
        |count| comparison.repeat(&workloads, count),
    )?;
    base_session.end().map_err(Failure::Setup)?;
    new_session.end().map_err(Failure::Setup)?;
    Ok(verdict)
}

/// The environment of an engine's processes: that of a test run, without the
/// traces of its `WINEDEBUG`, which would be most of the time of an
/// exception.
fn engine_env(caller: &[(OsString, OsString)], state: &State) -> Vec<(OsString, OsString)> {
    let mut env =
        environment::wine_env(caller.iter().cloned(), &state.prefix(), &state.work(), None);
    env.retain(|(name, _)| name != "WINEDEBUG");
    env.push((OsString::from("WINEDEBUG"), OsString::from("fixme-all")));
    env
}

/// The workloads `only` names, every one when it is empty.
fn select(only: &[String]) -> Result<Vec<&'static Workload>, String> {
    if let Some(unknown) = only
        .iter()
        .find(|name| WORKLOADS.iter().all(|w| w.name != name.as_str()))
    {
        let mut names: Vec<&str> = WORKLOADS.iter().map(|w| w.name).collect();
        names.dedup();
        return Err(format!(
            "no workload {unknown}; there are {}",
            names.join(", ")
        ));
    }
    Ok(WORKLOADS
        .iter()
        .filter(|w| only.is_empty() || only.iter().any(|name| name == w.name))
        .collect())
}

/// Check that `dir` has the programs of `workloads`.
fn check_programs(dir: &Path, workloads: &[&Workload]) -> Result<(), String> {
    for workload in workloads {
        for program in ["engine", "coldstart"] {
            let path = dir.join(format!("{program}-{}.exe", workload.arch()));
            if !path.is_file() {
                return Err(format!(
                    "{} is missing; bench/engine.sh builds it",
                    path.display()
                ));
            }
        }
    }
    Ok(())
}

/// Whether `a` and `b` lead to one directory.
fn is_same_dir(a: &Path, b: &Path) -> bool {
    matches!((a.canonicalize(), b.canonicalize()), (Ok(a), Ok(b)) if a == b)
}

/// Print where the two bundles are and what differs between their builds.
fn print_builds(base: &Bundle, new: &Bundle) -> Result<(), String> {
    let base_header = Header::read(&base.tests)?;
    let new_header = Header::read(&new.tests)?;
    for (side, bundle, header) in [("base", base, &base_header), ("new", new, &new_header)] {
        println!(
            "conformance: {side}: {} in {}",
            header.wine_version,
            bundle.dir.display()
        );
    }
    for change in header::changes(&base_header, &new_header) {
        println!("conformance:   {change}");
    }
    Ok(())
}

/// The time in the line `perf: <name> <ms>` of a program's output.
fn parse_time(stdout: &[u8], name: &str) -> Option<f64> {
    String::from_utf8_lossy(stdout)
        .lines()
        .filter_map(|line| line.strip_prefix("perf: ")?.split_once(' '))
        .find(|(workload, _)| *workload == name)
        .and_then(|(_, time)| time.trim().parse().ok())
        .filter(|time: &f64| time.is_finite() && *time > 0.0)
}

/// A line per workload with the fastest time on each engine, their ratio and
/// the limit.
fn table(workloads: &[&Workload], times: &[Times]) -> String {
    let mut text = format!(
        "{:<20}{:>11}{:>11}{:>8}{:>8}\n",
        "workload", "base ms", "new ms", "ratio", "limit"
    );
    for (workload, times) in workloads.iter().zip(times) {
        let ratio = times.ratio();
        let _ = writeln!(
            text,
            "{:<20}{:>11.1}{:>11.1}{ratio:>8.3}{:>8.2}{}",
            workload.label(),
            fastest(&times.base),
            fastest(&times.new),
            workload.limit,
            if ratio > workload.limit {
                "  slower"
            } else {
                ""
            }
        );
    }
    text
}

/// A line per workload with the lowest and the highest of its `ratios` and
/// the limit.
fn ranges(workloads: &[&Workload], ratios: &[Vec<f64>]) -> String {
    let mut text = format!(
        "{:<20}{:>8}{:>8}{:>8}\n",
        "workload", "lowest", "highest", "limit"
    );
    for (workload, ratios) in workloads.iter().zip(ratios) {
        let _ = writeln!(
            text,
            "{:<20}{:>8.3}{:>8.3}{:>8.2}",
            workload.label(),
            fastest(ratios),
            ratios.iter().copied().fold(0.0, f64::max),
            workload.limit
        );
    }
    text
}

/// Which workloads are over their limit.
fn verdict(workloads: &[&Workload], times: &[Times]) -> Verdict {
    let slower: Vec<String> = workloads
        .iter()
        .zip(times)
        .filter(|(workload, times)| times.ratio() > workload.limit)
        .map(|(workload, _)| workload.label())
        .collect();
    if slower.is_empty() {
        Verdict::Within
    } else {
        Verdict::Slower(slower)
    }
}

#[cfg(test)]
mod tests;
