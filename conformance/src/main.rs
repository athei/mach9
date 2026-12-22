//! The `conformance` command line, on top of the library of the same name.

use std::{
    path::{Path, PathBuf},
    process::ExitCode,
    sync::atomic::Ordering,
    time::Duration,
};

use clap::{ArgGroup, Args, Parser, Subcommand, ValueEnum};
use compatdb_core::{Dxgi, FieldError};
use conformance::{
    activation::{self, Claim, Host},
    baseline,
    deqp::{self, groups::Groups},
    exec::Limits,
    interrupt, layout,
    model::{Config, PeDir},
    perf,
    resume::Mode,
    runner::{self, AlsoRun, Options, mullion::ShaderValidation},
    session::Failure,
    validation, wine_src,
};

#[derive(Parser)]
#[command(
    name = "conformance",
    about = "Tooling for Wine's graphics conformance tests"
)]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand)]
enum Command {
    /// Check or write the generated test selection blocks in a Wine source
    /// tree.
    WineMacros(WineMacros),
    /// Run the tests of the suites and compare them with their committed
    /// baselines.
    ///
    /// Exits with 0 when every test matches, 1 for a regression, a stale
    /// baseline or unstable keys (the last line says which), and 2 for a
    /// usage or setup error.
    Run(RunArgs),
    /// Run the tests of the suites, again where a result changed, and write
    /// their baselines.
    ///
    /// Exits with 0 when the baseline is stable, 1 when keys were unstable,
    /// and 2 for a usage or setup error.
    Record(RunArgs),
    /// Print, per suite, the tests that pass on one DXGI-family tree and
    /// not on the other, from the committed baselines of both.
    ///
    /// Exits with 0 after the report and 2 for a usage error or a missing
    /// baseline.
    Compare(CompareArgs),
    /// Run the groups of `deqp-vk.toml` on KosmicKrisp with `deqp-vk`, or
    /// record their expected results.
    #[command(subcommand)]
    DeqpVk(DeqpCommand),
    /// Run the workloads of bench/engine.c on two bundles in turns and
    /// compare their times. bench/engine.sh builds the programs, fetches the
    /// last release and runs this.
    ///
    /// Exits with 0 when no workload is slower than its limit, 1 when one
    /// is, and 2 for a usage or setup error or a workload that fails.
    Perf(PerfArgs),
}

#[derive(Args)]
struct PerfArgs {
    /// The bundle to compare with, the last release's.
    #[arg(long, value_name = "DIR")]
    base: PathBuf,
    /// The bundle that must not be slower; by default `<root>/dist/wine`,
    /// where `<root>` is `WINE_BUILD_ROOT` or the directory that holds this
    /// checkout.
    #[arg(long, value_name = "DIR")]
    bundle: Option<PathBuf>,
    /// The directory of the programs bench/engine.sh builds.
    #[arg(long, value_name = "DIR")]
    programs: PathBuf,
    /// The two prefixes and the logs of the runs; by default
    /// `<root>/build/perf`.
    #[arg(long, value_name = "DIR")]
    state_dir: Option<PathBuf>,
    /// How often each workload runs on each engine; the fastest counts.
    #[arg(long, value_name = "N", default_value_t = 5,
          value_parser = clap::value_parser!(u64).range(1..))]
    rounds: u64,
    /// Run this workload only; may be given several times.
    #[arg(long, value_name = "WORKLOAD")]
    only: Vec<String>,
    /// Compare N times and print the lowest and highest ratio of each
    /// workload instead of a verdict. With a copy of one bundle as the
    /// other, that is the noise the limits have to be above.
    #[arg(long, value_name = "N",
          value_parser = clap::value_parser!(u64).range(1..))]
    repeat: Option<u64>,
}

#[derive(Args)]
struct CompareArgs {
    /// The two trees, in compatdb's spelling: `--dxgi dxmt-vkd3d dxmt-mullion`.
    #[arg(long, num_args = 2, required = true, value_names = ["A", "B"],
          value_parser = parse_dxgi)]
    dxgi: Vec<Dxgi>,
    /// The suites; by default each one with a baseline on both trees.
    #[arg(value_name = "SUITE")]
    suites: Vec<String>,
    /// The baselines of the default tree, whose `<impl>/` holds those of
    /// another; by default the committed `conformance/baselines`.
    #[arg(long, value_name = "DIR")]
    baselines: Option<PathBuf>,
}

#[derive(Subcommand)]
enum DeqpCommand {
    /// Run the cases of the groups and compare them with their committed
    /// expected results.
    ///
    /// Exits with 0 when every case matches, 1 for a regression, stale
    /// expected results or unstable cases (the last line says which), and 2
    /// for a usage or setup error.
    Run(DeqpArgs),
    /// Run the cases of the groups, again where a result changed, and write
    /// their expected results.
    ///
    /// Exits with 0 when the results are stable, 1 when cases were
    /// unstable, and 2 for a usage or setup error.
    Record(DeqpArgs),
}

#[derive(Args)]
struct DeqpArgs {
    /// Run this group of deqp-vk.toml; may be given several times. By
    /// default every group.
    #[arg(long = "group", value_name = "NAME")]
    groups: Vec<String>,
    /// `run` only: run the cases of the groups this pattern matches (`*`
    /// matches any run of characters), and compare only those; may be given
    /// several times.
    #[arg(long = "cases", value_name = "PATTERN")]
    cases: Vec<String>,
    /// The Vulkan stack: a full bundle or a `MESA_DIST` of
    /// bin/build-mesa.sh; by default `<root>/dist/wine`, where `<root>` is
    /// `WINE_BUILD_ROOT` or the directory that holds this checkout.
    #[arg(long, value_name = "DIR")]
    vulkan: Option<PathBuf>,
    /// The deqp-vk that bin/build-vk-gl-cts.sh staged; by default
    /// `<root>/build/vk-gl-cts/dist`.
    #[arg(long, value_name = "DIR")]
    deqp: Option<PathBuf>,
    /// The runner's raw logs; by default `<root>/build/deqp-vk`.
    #[arg(long, value_name = "DIR")]
    state_dir: Option<PathBuf>,
    /// The expected results and their triage file; by default the
    /// committed `conformance/baselines/deqp-vk`.
    #[arg(long, value_name = "DIR")]
    expected: Option<PathBuf>,
    /// How many deqp-vk processes run at a time.
    #[arg(long, value_name = "N", default_value_t = DEQP_JOBS,
          value_parser = clap::value_parser!(u64).range(1..))]
    jobs: u64,
    /// How many cases one deqp-vk process runs at most.
    #[arg(long, value_name = "N", default_value_t = 500,
          value_parser = clap::value_parser!(u64).range(1..))]
    batch: u64,
    /// A case that runs this long is a stall: a case prints a line when it
    /// starts and when it ends.
    #[arg(long, value_name = "SECONDS", default_value_t = 60,
          value_parser = clap::value_parser!(u64).range(1..))]
    idle_limit: u64,
    /// A deqp-vk process that runs longer than this is a stall.
    #[arg(long, value_name = "SECONDS", default_value_t = 3600,
          value_parser = clap::value_parser!(u64).range(1..))]
    time_limit: u64,
    #[command(flatten)]
    validation: ValidationArgs,
}

/// The default of `deqp-vk --jobs`.
const DEQP_JOBS: u64 = 8;

#[derive(Args)]
#[command(group(ArgGroup::new("mode").required(true).args(["check", "write"])))]
struct WineMacros {
    /// Fail when a block is missing or out of date, or when a call in a
    /// `START_TEST` body is neither wrapped nor setup.
    #[arg(long)]
    check: bool,
    /// Write or replace the blocks; a second run changes nothing.
    #[arg(long)]
    write: bool,
    /// The root of the Wine source tree.
    wine_src: PathBuf,
}

#[derive(Args)]
struct RunArgs {
    /// Test executables as wine-tests.toml names them (d3d11, dxgi, ddraw,
    /// vulkan-1, ...), `vkd3d-proton` for vkd3d-proton's d3d12 tests,
    /// `mullion` for Mullion's own tests (with `--dxgi dxmt-mullion`), or `all`,
    /// the Wine tests, and Mullion's with `--dxgi dxmt-mullion`.
    #[arg(required = true, value_name = "SUITE")]
    suites: Vec<String>,
    /// Run this leg only; by default every leg the executable is built for.
    #[arg(long, value_enum)]
    leg: Option<Leg>,
    /// Run these keys only, of exactly one suite; `<unit>/*` for a unit
    /// that runs as a whole.
    #[arg(long, value_name = "UNIT/KEY,...")]
    only: Option<String>,
    /// Also run the keys whose baseline is `stall`. Without it a run takes
    /// their baseline line as their result and a record keeps it; `--only`
    /// runs the keys it names either way. A unit that runs as a whole runs
    /// either way.
    #[arg(long)]
    stalled: bool,
    /// Also run the keys the triage file marks `slow`, whatever their
    /// baseline status. Without it a run takes their baseline line as their
    /// result and a record keeps it; `--only` runs the keys it names either
    /// way. A slow key without a baseline line and a unit that runs as a
    /// whole run either way.
    #[arg(long)]
    slow: bool,
    /// The bundle; by default `<root>/dist/wine`, where `<root>` is
    /// `WINE_BUILD_ROOT` or the directory that holds this checkout.
    #[arg(long, value_name = "DIR")]
    bundle: Option<PathBuf>,
    /// The runner's prefix, raw logs and resume state; by default
    /// `<root>/build/conformance`.
    #[arg(long, value_name = "DIR")]
    state_dir: Option<PathBuf>,
    /// The baselines and the triage file of the default tree, whose
    /// `<impl>/` holds those of another `--dxgi` tree; by default the
    /// committed `conformance/baselines`.
    #[arg(long, value_name = "DIR")]
    baselines: Option<PathBuf>,
    /// A test that prints nothing for this long is a stall.
    #[arg(long, value_name = "SECONDS", default_value_t = 45,
          value_parser = clap::value_parser!(u64).range(1..))]
    idle_limit: u64,
    /// A test that runs longer than this is a stall.
    #[arg(long, value_name = "SECONDS", default_value_t = 900,
          value_parser = clap::value_parser!(u64).range(1..))]
    time_limit: u64,
    /// `run` only: channels such as `+win,+event`, to trace a test. They
    /// follow the default in the WINEDEBUG of every Wine process, which
    /// keeps Wine's err class and traces exceptions and DLL loads, and the
    /// traces go into the raw logs.
    #[arg(long, value_name = "CHANNELS")]
    winedebug: Option<String>,
    /// Run every test process on this DXGI-family tree (dxmt-vkd3d,
    /// dxmt-mullion or wined3d) through a `WINE_COMPATDB` rule, and compare
    /// with or record that tree's baselines: `baselines/<impl>/`, or
    /// `baselines/` itself for dxmt-vkd3d, the default. `all` then names the
    /// suites on a DXGI-family tree, for dxmt-mullion those with D3D12
    /// tests.
    #[arg(long, value_name = "IMPL", value_parser = parse_dxgi)]
    dxgi: Option<Dxgi>,
    /// The test program of the vkd3d-proton suite, which
    /// bin/build-vkd3d-proton-tests.sh staged; by default
    /// `<root>/build/vkd3d-proton-tests/dist`.
    #[arg(long, value_name = "DIR")]
    vkd3d_proton_tests: Option<PathBuf>,
    /// The tree of Mullion's tests, which the mullion suite runs and
    /// bin/build-mullion-tests.sh built; by default
    /// `<root>/build/mullion-tests`.
    #[arg(long, value_name = "DIR")]
    mullion_tests: Option<PathBuf>,
    /// Where Mullion's tests/compilers.py keeps Microsoft's shader compilers
    /// for the mullion suite, downloading them when it is empty; by default
    /// `<root>/cache/mullion-compilers`.
    #[arg(long, value_name = "DIR")]
    mullion_compilers: Option<PathBuf>,
    /// `run` only: also run the tests of the mullion suite under Metal's
    /// shader validation. The baseline is the result without it, and bugs of
    /// macOS' shader validation make correct tests fail.
    #[arg(long, value_enum, value_name = "CHECKS", conflicts_with = "validation")]
    shader_validation: Option<ShaderChecks>,
    #[command(flatten)]
    validation: ValidationArgs,
}

/// What `--shader-validation` checks, as the command line spells it.
#[derive(Clone, Copy, ValueEnum)]
enum ShaderChecks {
    /// Everything; on macOS 27 a Direct3D 12 shader then reads 0 from its
    /// own constant arrays and reports each read.
    Full,
    /// Everything but most accesses of device and constant memory, which
    /// leaves those reads alone. An invalid load that Metal reports "at
    /// offset N" still appears.
    NoGlobalMemory,
}

impl From<ShaderChecks> for ShaderValidation {
    fn from(checks: ShaderChecks) -> Self {
        match checks {
            ShaderChecks::Full => Self::Full,
            ShaderChecks::NoGlobalMemory => Self::NoGlobalMemory,
        }
    }
}

/// A `--dxgi` value, in compatdb's spelling.
fn parse_dxgi(text: &str) -> Result<Dxgi, String> {
    text.parse().map_err(|e: FieldError| e.to_string())
}

#[derive(Args)]
struct ValidationArgs {
    /// `run` only: run the test processes under Khronos' Vulkan validation
    /// layers and fail on a message the list of known ones does not name.
    #[arg(long)]
    validation: bool,
    /// The layers bin/build-vulkan-validation-layers.sh staged; by default
    /// `<root>/build/vulkan-validation-layers/dist`.
    #[arg(long, value_name = "DIR", requires = "validation")]
    validation_layers: Option<PathBuf>,
}

impl ValidationArgs {
    /// The layers to run under: those staged at the pin of `pins/redist.env`
    /// in `--validation-layers` or under `root`, or none without
    /// `--validation`.
    fn open(self, root: &Path) -> Result<Option<validation::Layers>, String> {
        if !self.validation {
            return Ok(None);
        }
        let dir = self
            .validation_layers
            .unwrap_or_else(|| layout::default_validation_layers(root));
        validation::Layers::open(&dir, &validation::pin()?).map(Some)
    }
}

/// A leg as the command line spells it.
#[derive(Clone, Copy, ValueEnum)]
enum Leg {
    #[value(name = "i386")]
    I386,
    #[value(name = "x86_64")]
    X86_64,
    #[value(name = "aarch64")]
    Aarch64,
}

impl From<Leg> for PeDir {
    fn from(leg: Leg) -> Self {
        match leg {
            Leg::I386 => Self::I386,
            Leg::X86_64 => Self::X86_64,
            Leg::Aarch64 => Self::Aarch64,
        }
    }
}

fn main() -> ExitCode {
    if let Err(e) = interrupt::install() {
        eprintln!("conformance: {e}");
        return ExitCode::from(2);
    }
    let command = Cli::parse().command;
    let config = match Config::builtin() {
        Ok(config) => config,
        Err(e) => {
            eprintln!("conformance: {e}");
            return ExitCode::from(2);
        }
    };
    match command {
        Command::WineMacros(args) => wine_macros(&config, &args),
        Command::Run(args) => run(&config, Mode::Run, args),
        Command::Record(args) => run(&config, Mode::Record, args),
        Command::Compare(args) => compare(&args),
        Command::DeqpVk(DeqpCommand::Run(args)) => deqp_vk(Mode::Run, args),
        Command::DeqpVk(DeqpCommand::Record(args)) => deqp_vk(Mode::Record, args),
        Command::Perf(args) => perf(args),
    }
}

/// `perf`.
fn perf(args: PerfArgs) -> ExitCode {
    let manifest = Path::new(env!("CARGO_MANIFEST_DIR"));
    let root = layout::root(std::env::var_os("WINE_BUILD_ROOT").as_deref(), manifest);
    let options = perf::Options {
        base: args.base,
        bundle: args.bundle.unwrap_or_else(|| layout::default_bundle(&root)),
        programs: args.programs,
        state: args
            .state_dir
            .unwrap_or_else(|| layout::default_perf_state(&root)),
        rounds: count(args.rounds),
        only: args.only,
        repeat: args.repeat.map(count),
    };
    let caller_env: Vec<_> = std::env::vars_os().collect();
    match perf::execute(&options, &caller_env, &interrupt::REQUESTED) {
        Ok(verdict) => {
            println!("{}", verdict.last_line());
            ExitCode::from(verdict.exit_code())
        }
        Err(failure) => fail(
            failure,
            "interrupted; the times measured so far are not kept",
        ),
    }
}

/// A count of the command line as an index type.
fn count(n: u64) -> usize {
    usize::try_from(n).unwrap_or(usize::MAX)
}

/// `compare`.
fn compare(args: &CompareArgs) -> ExitCode {
    let [first, second] = args.dxgi[..] else {
        eprintln!("conformance: --dxgi takes two trees");
        return ExitCode::from(2);
    };
    let base = args.baselines.clone().unwrap_or_else(baseline::dir);
    match conformance::compare::report(&base, first, second, &args.suites) {
        Ok(text) => {
            print!("{text}");
            ExitCode::SUCCESS
        }
        Err(e) => {
            eprintln!("conformance: {e}");
            ExitCode::from(2)
        }
    }
}

/// `deqp-vk run` and `deqp-vk record`.
fn deqp_vk(mode: Mode, args: DeqpArgs) -> ExitCode {
    let groups = match Groups::builtin() {
        Ok(groups) => groups,
        Err(e) => {
            eprintln!("conformance: {e}");
            return ExitCode::from(2);
        }
    };
    let manifest = Path::new(env!("CARGO_MANIFEST_DIR"));
    let root = layout::root(std::env::var_os("WINE_BUILD_ROOT").as_deref(), manifest);
    let validation = match open_validation(mode, args.validation, &root) {
        Ok(validation) => validation,
        Err(e) => return finish(Err(Failure::Setup(e))),
    };
    let options = deqp::run::Options {
        mode,
        groups: args.groups,
        cases: args.cases,
        vulkan: args.vulkan.unwrap_or_else(|| layout::default_bundle(&root)),
        deqp: args.deqp.unwrap_or_else(|| layout::default_deqp(&root)),
        state: args
            .state_dir
            .unwrap_or_else(|| layout::default_deqp_state(&root)),
        expected: args.expected.unwrap_or_else(deqp::expected::dir),
        jobs: count(args.jobs),
        batch: count(args.batch),
        limits: Limits {
            idle: Duration::from_secs(args.idle_limit),
            total: Duration::from_secs(args.time_limit),
        },
        validation,
    };
    finish(deqp::run::execute(
        &groups,
        &options,
        &std::env::vars_os().collect::<Vec<_>>(),
        &interrupt::REQUESTED,
    ))
}

/// The layers of `--validation` for `mode`, checked before they are opened.
fn open_validation(
    mode: Mode,
    args: ValidationArgs,
    root: &Path,
) -> Result<Option<validation::Layers>, String> {
    runner::check_validation(mode, args.validation)?;
    args.open(root)
}

/// Print how a command ended and give its exit code.
fn finish(result: Result<runner::Conclusion, Failure>) -> ExitCode {
    match result {
        Ok(conclusion) => {
            println!("{}", conclusion.last_line());
            ExitCode::from(conclusion.exit_code())
        }
        Err(failure) => fail(failure, &Failure::Interrupted.to_string()),
    }
}

/// Print why a command stopped, `interrupted` for an interrupt, and give its
/// exit code.
fn fail(failure: Failure, interrupted: &str) -> ExitCode {
    // A step the interrupt killed fails as a setup error.
    let failure = if interrupt::REQUESTED.load(Ordering::SeqCst) {
        Failure::Interrupted
    } else {
        failure
    };
    match &failure {
        Failure::Setup(message) => eprintln!("conformance: {message}"),
        Failure::Interrupted => eprintln!("conformance: {interrupted}"),
    }
    ExitCode::from(failure.exit_code())
}

/// `run` and `record`.
fn run(config: &Config, mode: Mode, args: RunArgs) -> ExitCode {
    let manifest = Path::new(env!("CARGO_MANIFEST_DIR"));
    let root = layout::root(std::env::var_os("WINE_BUILD_ROOT").as_deref(), manifest);
    let skipped = runner::skip_validation(
        config,
        mode,
        args.validation.validation,
        &args.suites,
        args.leg.map(PeDir::from),
        args.only.as_deref(),
        args.dxgi,
    );
    match skipped {
        Some(Ok(line)) => {
            println!("{line}");
            return ExitCode::SUCCESS;
        }
        Some(Err(failure)) => return finish(Err(failure)),
        None => {}
    }
    let validation = match open_validation(mode, args.validation, &root) {
        Ok(validation) => validation,
        Err(e) => return finish(Err(Failure::Setup(e))),
    };
    let base = args.baselines.unwrap_or_else(baseline::dir);
    let options = Options {
        mode,
        suites: args.suites,
        leg: args.leg.map(PeDir::from),
        only: args.only,
        also_run: AlsoRun {
            stalled: args.stalled,
            slow: args.slow,
        },
        bundle: args.bundle.unwrap_or_else(|| layout::default_bundle(&root)),
        state: args
            .state_dir
            .unwrap_or_else(|| layout::default_state(&root)),
        baselines: baseline::dxgi_dir(&base, args.dxgi),
        limits: Limits {
            idle: Duration::from_secs(args.idle_limit),
            total: Duration::from_secs(args.time_limit),
        },
        winedebug: args.winedebug,
        shader_validation: args.shader_validation.map(ShaderValidation::from),
        validation,
        known: base.join(validation::KNOWN_FILE),
        dxgi: args.dxgi,
        vkd3d_proton_tests: args
            .vkd3d_proton_tests
            .unwrap_or_else(|| layout::default_vkd3d_proton_tests(&root)),
        mullion_tests: args
            .mullion_tests
            .unwrap_or_else(|| layout::default_mullion_tests(&root)),
        mullion_compilers: args
            .mullion_compilers
            .unwrap_or_else(|| layout::default_mullion_compilers(&root)),
    };
    // Read before the runner becomes an application, which may set
    // variables of its own.
    let caller_env: Vec<_> = std::env::vars_os().collect();
    // Everything that needs no session is checked before the runner takes
    // the activation, so a run that cannot start takes none, and none from
    // a run already in progress.
    let started = runner::prepare(config, &options).and_then(|prepared| {
        let claim = Claim::open(&activation::claim_files())?;
        let host = Host::start(
            &prepared.bundle.dir,
            &prepared.state.prefix(),
            &claim,
            &interrupt::REQUESTED,
        )?;
        Ok((prepared, claim, host))
    });
    let (prepared, claim, host) = match started {
        Ok(started) => started,
        Err(failure) => return finish(Err(failure)),
    };
    finish(host.serve(move || prepared.run(&options, caller_env, claim, &interrupt::REQUESTED)))
}

/// `wine-macros`.
fn wine_macros(config: &Config, args: &WineMacros) -> ExitCode {
    let result = if args.write {
        wine_src::write(config, &args.wine_src).map(|written| {
            for file in &written {
                println!("wrote {file}");
            }
            println!("{} files changed", written.len());
        })
    } else {
        wine_src::check(config, &args.wine_src).map(|units| {
            for unit in &units {
                let pe_dirs: Vec<&str> = config
                    .exes
                    .iter()
                    .filter(|exe| exe.name == unit.exe)
                    .flat_map(|exe| exe.pe_dirs.iter().map(PeDir::as_str))
                    .collect();
                let label = format!("{}/{} ({})", unit.exe, unit.unit, pe_dirs.join(", "));
                match &unit.keys {
                    Some(keys) => println!("{label}: {} keys", keys.len()),
                    None => println!("{label}: runs as a whole"),
                }
            }
            println!("{} units up to date", units.len());
        })
    };
    match result {
        Ok(()) => ExitCode::SUCCESS,
        Err(errors) => {
            for error in &errors {
                eprintln!("{error}");
            }
            eprintln!("conformance: {} problems", errors.len());
            ExitCode::FAILURE
        }
    }
}

#[cfg(test)]
mod tests;
