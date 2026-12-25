use std::os::unix::fs::PermissionsExt as _;

use super::*;
use crate::scratch::Scratch;

/// A flag no test sets.
static RUNNING: AtomicBool = AtomicBool::new(false);

const LOADER: Workload = workload("loader", PeDir::X86_64, 1.5);
const THREADS: Workload = workload("threads", PeDir::I386, 1.25);

/// A bundle `dir/<side>` whose `wine` is a shell script: it adds `side` and
/// the workload to `dir/order`, then runs `body`.
fn fake_bundle(dir: &Path, side: &str, body: &str) -> Bundle {
    let bundle = dir.join(side);
    fs::create_dir_all(&bundle).unwrap();
    let wine = bundle.join("wine");
    let order = dir.join("order");
    fs::write(
        &wine,
        format!(
            "#!/bin/sh\necho \"{side} $2\" >> '{}'\n{body}\n",
            order.display()
        ),
    )
    .unwrap();
    fs::set_permissions(&wine, fs::Permissions::from_mode(0o755)).unwrap();
    Bundle {
        app: bundle.join("wine.app"),
        wineserver: bundle.join("wineserver"),
        tests: bundle.join("tests"),
        wine,
        dir: bundle,
    }
}

/// The comparison of `base` and `new` in `dir`, of two rounds.
fn comparison<'a>(dir: &'a Path, base: &'a Bundle, new: &'a Bundle) -> Comparison<'a> {
    let engine = |side, bundle| Engine {
        side,
        bundle,
        env: &[],
        work: dir.to_path_buf(),
    };
    Comparison {
        base: engine("base", base),
        new: engine("new", new),
        programs: dir,
        logs: dir.to_path_buf(),
        rounds: 2,
        stop: &RUNNING,
    }
}

fn times(base: &[f64], new: &[f64]) -> Times {
    Times {
        base: base.to_vec(),
        new: new.to_vec(),
    }
}

/// A workload at its limit passes and one above it is named, by the fastest
/// time of each side.
#[test]
fn a_workload_above_its_limit_is_slower() {
    let workloads = [&LOADER, &THREADS];
    let within = [times(&[10.0, 90.0], &[15.0, 99.0]), times(&[8.0], &[4.0])];
    assert_eq!(verdict(&workloads, &within), Verdict::Within);
    let slower = [times(&[10.0], &[15.1]), times(&[8.0], &[8.0])];
    let verdict = verdict(&workloads, &slower);
    assert_eq!(
        verdict,
        Verdict::Slower(vec![String::from("loader-x86_64")])
    );
    assert_eq!(verdict.exit_code(), 1);
    assert_eq!(
        verdict.last_line(),
        "conformance: slower than the limit: loader-x86_64"
    );
}

#[test]
fn the_table_has_a_line_per_workload_and_marks_the_slower_ones() {
    let text = table(
        &[&LOADER, &THREADS],
        &[times(&[10.0], &[300.0]), times(&[8.0], &[4.0])],
    );
    assert_eq!(
        text,
        "workload                base ms     new ms   ratio   limit\n\
         loader-x86_64              10.0      300.0  30.000    1.50  slower\n\
         threads-i686                8.0        4.0   0.500    1.25\n"
    );
}

#[test]
fn the_ranges_are_the_lowest_and_highest_ratio() {
    assert_eq!(
        ranges(&[&THREADS], &[vec![1.04, 0.97, 1.01]]),
        "workload              lowest highest   limit\n\
         threads-i686           0.970   1.040    1.25\n"
    );
}

#[test]
fn the_time_is_that_of_the_workload_s_own_line() {
    let output = b"0024:err: x\r\nperf: d3d11 7.250\r\nperf: d3d12 9\r\n";
    assert_eq!(parse_time(output, "d3d11"), Some(7.25));
    assert_eq!(parse_time(output, "d3d12"), Some(9.0));
    assert_eq!(parse_time(output, "loader"), None);
    for bad in ["perf: loader", "perf: loader nan", "perf: loader 0.000"] {
        assert_eq!(parse_time(bad.as_bytes(), "loader"), None, "{bad}");
    }
}

#[test]
fn only_selects_every_architecture_of_a_workload() {
    let labels = |only: &[&str]| {
        let only: Vec<String> = only.iter().map(|&name| String::from(name)).collect();
        select(&only).map(|found| found.iter().map(|w| w.label()).collect::<Vec<_>>())
    };
    assert_eq!(
        labels(&["loader"]).unwrap(),
        ["loader-x86_64", "loader-i686"]
    );
    assert_eq!(labels(&[]).unwrap().len(), WORKLOADS.len());
    assert!(labels(&["loader", "d3d9"]).unwrap_err().contains("d3d9"));
}

/// Every workload is one of `bench/engine.c`, and each of its workloads is
/// measured.
#[test]
fn the_workloads_are_those_of_engine_c() {
    let source = fs::read_to_string(
        Path::new(env!("CARGO_MANIFEST_DIR"))
            .parent()
            .unwrap()
            .join("bench/engine.c"),
    )
    .unwrap();
    let mut programs: Vec<&str> = source
        .lines()
        .filter_map(|line| line.trim().strip_prefix("WORKLOAD(")?.strip_suffix("),"))
        .collect();
    let mut names: Vec<&str> = WORKLOADS.iter().map(|w| w.name).collect();
    names.dedup();
    programs.sort_unstable();
    names.sort_unstable();
    assert_eq!(names, programs);
}

/// The engine that goes first changes with the round and the workload.
#[test]
fn the_engines_alternate() {
    let dir = Scratch::new("perf", "alternate");
    let base = fake_bundle(&dir, "base", "echo \"perf: $2 10\"");
    let new = fake_bundle(&dir, "new", "echo \"perf: $2 11\"");
    let verdict = comparison(&dir, &base, &new)
        .judge(&[&LOADER, &THREADS])
        .unwrap();
    assert_eq!(verdict, Verdict::Within);
    assert_eq!(
        fs::read_to_string(dir.join("order")).unwrap(),
        "base loader\nnew loader\nnew threads\nbase threads\n\
         new loader\nbase loader\nbase threads\nnew threads\n"
    );
}

/// A workload over its limit in the first rounds is measured again, and is
/// not slower when the new engine then reaches the base's time.
#[test]
fn a_workload_over_its_limit_is_measured_again() {
    let dir = Scratch::new("perf", "again");
    let base = fake_bundle(&dir, "base", "echo \"perf: $2 10\"");
    let new = fake_bundle(
        &dir,
        "new",
        "if [ $(wc -l < order) -gt 4 ]; then echo \"perf: $2 10\"; else echo \"perf: $2 40\"; fi",
    );
    let comparison = comparison(&dir, &base, &new);
    assert_eq!(comparison.judge(&[&LOADER]).unwrap(), Verdict::Within);
    let order = fs::read_to_string(dir.join("order")).unwrap();
    assert_eq!(order.lines().count(), 8);
}

#[test]
fn a_workload_that_stays_slower_fails_the_comparison() {
    let dir = Scratch::new("perf", "slower");
    let base = fake_bundle(&dir, "base", "echo \"perf: $2 10\"");
    let new = fake_bundle(&dir, "new", "echo \"perf: $2 300\"");
    assert_eq!(
        comparison(&dir, &base, &new).judge(&[&LOADER]).unwrap(),
        Verdict::Slower(vec![String::from("loader-x86_64")])
    );
}

/// A workload that fails is no time: the comparison ends and names the log.
#[test]
fn a_workload_that_fails_ends_the_comparison() {
    let dir = Scratch::new("perf", "fails");
    let base = fake_bundle(&dir, "base", "echo \"perf: $2 10\"");
    let new = fake_bundle(&dir, "new", "echo \"perf: $2 10\"; exit 1");
    let failure = comparison(&dir, &base, &new).judge(&[&LOADER]).unwrap_err();
    assert_eq!(failure.exit_code(), 2);
    let message = failure.to_string();
    assert!(message.contains("on the new engine"), "{message}");
    let log = fs::read_to_string(dir.join("loader-x86_64-new.log")).unwrap();
    assert!(log.contains("exited with code 1"), "{log}");
}

/// The traces of a test run are off, whatever the caller sets.
#[test]
fn the_engines_run_without_traces() {
    let dir = Scratch::new("perf", "environment");
    let state = State::claim_tree(&dir.join("base"), STATE_TREE).unwrap();
    let caller = [(OsString::from("WINEDEBUG"), OsString::from("+relay"))];
    let env = engine_env(&caller, &state);
    let debug: Vec<_> = env
        .iter()
        .filter(|(name, _)| name == "WINEDEBUG")
        .map(|(_, value)| value.to_str().unwrap())
        .collect();
    assert_eq!(debug, ["fixme-all"]);
}
