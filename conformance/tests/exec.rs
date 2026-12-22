//! The spawn, drain and watchdog code of `conformance::exec` against
//! `stub-wine.sh`, a shell script that prints what a test executable prints.

use std::{
    ffi::OsString,
    fs,
    path::{Path, PathBuf},
    slice,
    sync::atomic::{AtomicBool, Ordering},
    thread,
    time::{Duration, Instant},
};

use conformance::{
    exec::{self, Error, Finished, Limits, Sampler, Spec, Stall, Written},
    outcome::{Key, Status},
    output::{Crash, Ending, parse_listing, parse_run},
};
use scratch::Scratch;

#[path = "../src/scratch.rs"]
mod scratch;

/// The limits of a test that expects no stall: a program that exits by itself
/// does not wait for them, and no slow machine reaches them.
const LIMITS: Limits = Limits {
    idle: Duration::from_secs(20),
    total: Duration::from_secs(120),
};

/// The idle limit fires: silence past it. The total limit lies far past it.
const IDLE_STALL: Limits = Limits {
    idle: Duration::from_secs(5),
    total: Duration::from_secs(30),
};

/// The total limit fires: the idle limit lies past it.
const TOTAL_STALL: Limits = Limits {
    idle: Duration::from_secs(10),
    total: Duration::from_secs(5),
};

/// Output on stderr keeps the idle limit off: the idle limit is thirty times
/// the 0.2 s between the lines, and the total limit, which ends the run, lies
/// past it, so a run that took stderr for no output ends idle.
const STDERR_KEEPS_IDLE_OFF: Limits = Limits {
    idle: Duration::from_secs(6),
    total: Duration::from_secs(7),
};

/// A written file keeps the idle limit off: the idle limit is over ten times
/// the 0.4 s between the writes and ends before [`WRITER`] does.
const FILE_KEEPS_IDLE_OFF: Limits = Limits {
    idle: Duration::from_secs(5),
    total: Duration::from_secs(120),
};

/// How long [`Written::longest`] lets the capped file be written.
const FILE_STALL: Duration = Duration::from_secs(1);

/// A step runs past its limit.
const STEP_TIMEOUT: Duration = Duration::from_millis(500);

/// How long the stub's silent cases and its holder sleep: a run that ends
/// sooner did not wait for them.
const STUB_SLEEP: Duration = Duration::from_secs(30);

fn tests_dir() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("tests")
}

/// The stub's environment: `PATH` for `sleep` and `perl`, and the
/// selection variable.
fn env(selection: &str, value: &str) -> Vec<(OsString, OsString)> {
    vec![
        (
            OsString::from("PATH"),
            OsString::from("/bin:/usr/bin:/usr/sbin"),
        ),
        (OsString::from(selection), OsString::from(value)),
    ]
}

fn run_stub(selection: &str, value: &str, sampler: Option<&Sampler>) -> Finished {
    let stop = AtomicBool::new(false);
    run_stopped(selection, value, sampler, &stop).unwrap()
}

fn run_stopped(
    selection: &str,
    value: &str,
    sampler: Option<&Sampler>,
    stop: &AtomicBool,
) -> Result<Finished, Error> {
    run_with(selection, value, None, sampler, &LIMITS, stop)
}

/// Run the stub to its end under `limits`.
fn run_limited(value: &str, sampler: Option<&Sampler>, limits: &Limits) -> Finished {
    let stop = AtomicBool::new(false);
    run_with("WT_ONLY", value, None, sampler, limits, &stop).unwrap()
}

/// Run the stub with `ready` as its `STUB_READY`, when given.
fn run_with(
    selection: &str,
    value: &str,
    ready: Option<&Path>,
    sampler: Option<&Sampler>,
    limits: &Limits,
    stop: &AtomicBool,
) -> Result<Finished, Error> {
    let program = tests_dir().join("stub-wine.sh");
    let args = [OsString::from("d3d12_test.exe"), OsString::from("d3d12")];
    let mut env = env(selection, value);
    if let Some(ready) = ready {
        env.push((OsString::from("STUB_READY"), ready.as_os_str().to_owned()));
    }
    let spec = Spec {
        program: &program,
        args: &args,
        env: &env,
        cwd: &tests_dir(),
    };
    exec::run_tree(&spec, limits, sampler, None, stop)
}

/// The merged stdout and stderr, as the raw log holds them.
fn text(finished: &Finished) -> String {
    String::from_utf8_lossy(&finished.output).into_owned()
}

/// stdout alone, which the runner parses.
fn stdout(finished: &Finished) -> String {
    String::from_utf8_lossy(&finished.stdout).into_owned()
}

/// The root exited with `code`; a stall names the limit that fired.
#[track_caller]
fn assert_exited(finished: &Finished, code: i32) {
    assert_eq!(
        finished.ending,
        Ending::Exited(code),
        "{:?} after {:?}",
        finished.stall,
        finished.elapsed
    );
}

fn status(finished: &Finished, key: &str) -> Status {
    let key = Key::Function(key.to_owned());
    parse_run(&stdout(finished), "d3d12", &key, finished.ending)
        .outcome
        .status
}

#[test]
fn a_listing_gives_its_keys() {
    let finished = run_stub("WT_LIST", "1", None);
    assert_exited(&finished, 0);
    let listing = parse_listing(&stdout(&finished), "d3d12").unwrap();
    assert_eq!(listing.keys, ["test_pass", "test_fail"]);
    assert!(finished.pipe_closed);
}

/// stdout holds only what the tree wrote to stdout; the merged output
/// holds the lines of both, each whole.
#[test]
fn a_passing_run_keeps_stdout_apart_and_merges_both() {
    let finished = run_stub("WT_ONLY", "test_pass", None);
    assert_exited(&finished, 0);
    assert_eq!(status(&finished, "test_pass"), Status::Ok);
    let out = stdout(&finished);
    assert!(out.starts_with("0024:wt-run:test_pass\n"), "{out}");
    assert!(out.contains("stub.c:11: a trace on stdout\n"), "{out}");
    assert!(!out.contains("on stderr"), "{out}");
    let output = text(&finished);
    let lines: Vec<&str> = output.lines().collect();
    assert!(lines.contains(&"stub.c:10: a trace on stderr"), "{output}");
    assert!(lines.contains(&"stub.c:11: a trace on stdout"), "{output}");
    assert!(output.starts_with("0024:wt-run:test_pass\n"), "{output}");
    assert!(
        finished
            .trailer(&LIMITS)
            .starts_with("[conformance] exited with code 0 after")
    );
}

#[test]
fn a_failing_run_passes_its_exit_code_through() {
    let finished = run_stub("WT_ONLY", "test_fail", None);
    assert_exited(&finished, 1);
    assert_eq!(status(&finished, "test_fail"), Status::Fail);
}

/// A line on stderr written between the writes of a check line on stdout
/// leaves the check line whole: the failure counts as a failure line, not
/// as an unexplained one, from stdout and from the merged raw log alike.
#[test]
fn a_stderr_line_does_not_split_a_check_line() {
    let finished = run_stub("WT_ONLY", "test_split", None);
    assert_exited(&finished, 1);
    let key = Key::Function(String::from("test_split"));
    let run = parse_run(&stdout(&finished), "d3d12", &key, finished.ending);
    assert_eq!(run.outcome.status, Status::Fail);
    assert_eq!(run.outcome.failed, 1);
    assert_eq!(run.outcome.unexplained, 0);
    assert_eq!(run.crash, None);
    let output = text(&finished);
    let lines: Vec<&str> = output.lines().collect();
    assert!(
        lines.contains(&"stub.c:15: Test failed: expected 1, got 2"),
        "{output}"
    );
    assert!(
        lines.contains(&"0024:trace:seh:RtlGetExtendedContextLength a line of another thread"),
        "{output}"
    );
    let replayed = parse_run(&output, "d3d12", &key, finished.ending);
    assert_eq!(replayed.outcome.to_string(), run.outcome.to_string());
}

#[test]
fn a_run_without_summary_is_a_crash() {
    let finished = run_stub("WT_ONLY", "test_crash", None);
    assert_exited(&finished, 5);
    let key = Key::Function(String::from("test_crash"));
    let run = parse_run(&stdout(&finished), "d3d12", &key, finished.ending);
    assert_eq!(run.outcome.status, Status::Crash);
    assert_eq!(run.crash, Some(Crash::NoSummary));
}

/// No output for the idle limit is a stall; the stalled process is sampled
/// before its group is killed.
#[test]
fn silence_past_the_idle_limit_is_a_stall_and_is_sampled() {
    let dir = Scratch::new("exec", "idle");
    let sampler = Sampler {
        tool: tests_dir().join("stub-sample.sh"),
        dir: dir.to_path_buf(),
        stem: String::from("test_silent"),
        wineserver: Some((PathBuf::from("/nonexistent/wineserver"), dir.to_path_buf())),
    };
    let start = Instant::now();
    let finished = run_limited("test_silent", Some(&sampler), &IDLE_STALL);
    assert!(start.elapsed() < STUB_SLEEP, "{:?}", start.elapsed());
    assert_eq!(finished.ending, Ending::Stalled);
    assert_eq!(finished.stall, Some(Stall::Idle));
    assert_eq!(status(&finished, "test_silent"), Status::Stall);
    let report = dir.join("test_silent.sample.txt");
    let sample = fs::read_to_string(&report).unwrap();
    assert!(sample.starts_with("stub sample of "), "{sample}");
    let args = format!(" 2 -mayDie -file {}\n", report.display());
    assert!(sample.ends_with(&args), "{sample}");
    assert!(!dir.join("test_silent.sample.log").exists());
    let server = fs::read_to_string(dir.join("test_silent.wineserver-sample.txt")).unwrap();
    assert!(
        server.starts_with("no /nonexistent/wineserver serves"),
        "{server}"
    );
    let trailer = finished.trailer(&IDLE_STALL);
    assert!(trailer.contains("stall: no output for 5 s"), "{trailer}");
    assert!(trailer.contains("test_silent.sample.txt"), "{trailer}");
}

/// When the sampler writes no report, the sample file holds its messages,
/// and a report of an earlier stall of the key is gone.
#[test]
fn a_sample_without_report_keeps_the_tool_s_messages() {
    let dir = Scratch::new("exec", "unsampled");
    let report = dir.join("test_silent.sample.txt");
    fs::write(&report, "report of an earlier stall\n").unwrap();
    let sampler = Sampler {
        tool: tests_dir().join("stub-sample-fails.sh"),
        dir: dir.to_path_buf(),
        stem: String::from("test_silent"),
        wineserver: None,
    };
    let finished = run_limited("test_silent", Some(&sampler), &IDLE_STALL);
    assert_eq!(finished.stall, Some(Stall::Idle));
    assert_eq!(finished.samples, slice::from_ref(&report));
    let sample = fs::read_to_string(&report).unwrap();
    assert!(
        sample.starts_with("stub sample cannot examine process "),
        "{sample}"
    );
    assert!(!dir.join("test_silent.sample.log").exists());
}

/// Output that never stops is a stall at the total limit, and the sampler
/// skips quietly when its tool does not exist.
#[test]
fn a_run_past_the_total_limit_is_a_stall() {
    let dir = Scratch::new("exec", "total");
    let sampler = Sampler {
        tool: PathBuf::from("/nonexistent/sample"),
        dir: dir.to_path_buf(),
        stem: String::from("test_chatty"),
        wineserver: None,
    };
    let finished = run_limited("test_chatty", Some(&sampler), &TOTAL_STALL);
    assert_eq!(finished.stall, Some(Stall::Total));
    assert!(finished.elapsed >= TOTAL_STALL.total);
    assert!(text(&finished).contains("still busy"));
    assert_eq!(finished.samples, Vec::<PathBuf>::new());
    assert!(fs::read_dir(&dir).unwrap().next().is_none());
}

/// Output on stderr alone counts as output: it keeps the idle limit off,
/// and the total limit ends the run.
#[test]
fn stderr_alone_keeps_a_run_from_the_idle_limit() {
    let finished = run_limited("test_chatty_stderr", None, &STDERR_KEEPS_IDLE_OFF);
    assert_eq!(finished.ending, Ending::Stalled);
    assert_eq!(finished.stall, Some(Stall::Total));
    assert!(finished.elapsed >= STDERR_KEEPS_IDLE_OFF.total);
    assert!(text(&finished).contains("still busy on stderr"));
    assert_eq!(stdout(&finished), "0024:wt-run:test_chatty_stderr\n");
}

/// A stdout the tree closed is no output: silence on the other pipe is
/// still a stall at the idle limit.
#[test]
fn a_closed_stdout_does_not_keep_a_silent_run_from_the_idle_limit() {
    let start = Instant::now();
    let finished = run_limited("test_stdout_closed", None, &IDLE_STALL);
    assert!(start.elapsed() < STUB_SLEEP, "{:?}", start.elapsed());
    assert_eq!(finished.ending, Ending::Stalled);
    assert_eq!(finished.stall, Some(Stall::Idle));
    assert!(text(&finished).contains("stdout is closed"));
}

/// A child left in the test's process group is killed with it, so the pipe
/// ends at once.
#[test]
fn a_child_in_the_group_does_not_hold_the_run() {
    let start = Instant::now();
    let finished = run_stub("WT_ONLY", "test_child", None);
    assert!(start.elapsed() < LIMITS.idle, "{:?}", start.elapsed());
    assert_exited(&finished, 0);
    assert!(finished.pipe_closed);
    assert_eq!(status(&finished, "test_child"), Status::Ok);
}

/// Kills the holder whose pid the stub wrote to a file, also when the test
/// fails.
struct Holder(PathBuf);

impl Holder {
    fn pid(&self) -> Option<String> {
        fs::read_to_string(&self.0)
            .ok()
            .map(|text| text.trim().to_owned())
    }
}

impl Drop for Holder {
    fn drop(&mut self) {
        if let Some(pid) = self.pid() {
            let _ = std::process::Command::new("/bin/kill")
                .args(["-KILL", &pid])
                .status();
        }
    }
}

/// A process in a group of its own that holds the pipe survives the group
/// kill and does not keep the run waiting past the drain.
#[test]
fn a_holder_outside_the_group_is_drained_for_a_bounded_time() {
    let dir = Scratch::new("exec", "holder");
    let holder = Holder(dir.join("ready"));
    let stop = AtomicBool::new(false);
    let start = Instant::now();
    let finished = run_with(
        "WT_ONLY",
        "test_holder",
        Some(&holder.0),
        None,
        &LIMITS,
        &stop,
    )
    .unwrap();
    assert!(start.elapsed() < STUB_SLEEP, "{:?}", start.elapsed());
    let pid = holder.pid().unwrap();
    let alive = std::process::Command::new("/bin/kill")
        .args(["-0", &pid])
        .status()
        .unwrap();
    assert!(
        alive.success(),
        "the holder {pid} did not survive the group kill"
    );
    assert_exited(&finished, 0);
    assert!(!finished.pipe_closed);
    assert_eq!(status(&finished, "test_holder"), Status::Ok);
    assert!(
        finished
            .trailer(&LIMITS)
            .contains("still held an output pipe")
    );
}

/// A burst right before the exit is read to its last line.
#[test]
fn a_burst_before_the_exit_is_read_whole() {
    let finished = run_stub("WT_ONLY", "test_burst", None);
    assert_exited(&finished, 0);
    let output = text(&finished);
    assert!(output.contains("stub.c:14: burst line 200000\n"));
    assert_eq!(output.matches("burst line").count(), 200_000);
    assert_eq!(status(&finished, "test_burst"), Status::Ok);
}

#[test]
fn the_interrupt_flag_kills_the_tree() {
    let dir = Scratch::new("exec", "interrupt");
    let ready = dir.join("ready");
    let stop = AtomicBool::new(false);
    thread::scope(|scope| {
        // The flag is set once the tree runs; a tree that never says so ends
        // the wait, and the test fails on the file.
        scope.spawn(|| {
            let start = Instant::now();
            while !ready.exists() && start.elapsed() < LIMITS.idle {
                thread::yield_now();
            }
            stop.store(true, Ordering::SeqCst);
        });
        let start = Instant::now();
        let result = run_with("WT_ONLY", "test_silent", Some(&ready), None, &LIMITS, &stop);
        assert!(matches!(result, Err(Error::Interrupted)));
        assert!(start.elapsed() < LIMITS.idle);
        assert!(ready.exists());
    });
}

#[test]
fn a_step_runs_into_its_log_and_has_a_limit() {
    let dir = Scratch::new("exec", "step");
    let log_path = dir.join("session.log");
    let log = fs::File::create(&log_path).unwrap();
    let program = tests_dir().join("stub-wine.sh");
    let args = [OsString::from("x.exe"), OsString::from("unit")];
    let stop = AtomicBool::new(false);
    let failing = env("WT_ONLY", "test_fail");
    let spec = Spec {
        program: &program,
        args: &args,
        env: &failing,
        cwd: &dir,
    };
    let status = exec::run_step(&spec, &log, LIMITS.total, &stop).unwrap();
    assert_eq!(status.code(), Some(1));
    let logged = fs::read_to_string(&log_path).unwrap();
    assert!(
        logged.contains("Test failed: expected 1, got 2"),
        "{logged}"
    );

    let silent = env("WT_ONLY", "test_silent");
    let spec = Spec {
        env: &silent,
        ..spec
    };
    let result = exec::run_step(&spec, &log, STEP_TIMEOUT, &stop);
    assert!(matches!(result, Err(Error::TimedOut(_))));
}

#[test]
fn a_missing_program_is_a_spawn_error() {
    let stop = AtomicBool::new(false);
    let program = PathBuf::from("/nonexistent/wine");
    let spec = Spec {
        program: &program,
        args: &[],
        env: &[],
        cwd: &tests_dir(),
    };
    assert!(matches!(
        exec::run_tree(&spec, &LIMITS, None, None, &stop),
        Err(Error::Spawn(_))
    ));
}

/// Run `/bin/sh -c script dir`, with `written` watching `dir`.
fn run_writer(
    script: &str,
    dir: &Path,
    limits: &Limits,
    written: Option<&Written<'_>>,
) -> Finished {
    let program = PathBuf::from("/bin/sh");
    let args = [
        OsString::from("-c"),
        OsString::from(script),
        OsString::from("sh"),
        dir.as_os_str().to_owned(),
    ];
    let env = env("STUB", "1");
    let spec = Spec {
        program: &program,
        args: &args,
        env: &env,
        cwd: &tests_dir(),
    };
    let stop = AtomicBool::new(false);
    exec::run_tree(&spec, limits, None, written, &stop).unwrap()
}

/// Writes into `<dir>/log` every 0.4 s for 6 s, printing nothing.
const WRITER: &str =
    "for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do echo $i >> \"$1/log\"; sleep 0.4; done";

/// [`WRITER`] without an end that a run under [`FILE_KEEPS_IDLE_OFF`] reaches:
/// it writes for [`STUB_SLEEP`] at the least.
const LONG_WRITER: &str = "i=0; while [ $i -lt 75 ]; do echo $i >> \"$1/log\"; i=$((i+1)); \
                           sleep 0.4; done";

/// A tree that writes into a file of the directory it is watched in is
/// not idle, though it prints nothing; the same tree watched without the
/// directory stalls.
#[test]
fn a_file_written_in_the_watched_directory_counts_as_output() {
    let dir = Scratch::new("exec", "written");
    let unlimited = |_: &Path| None;
    let written = Written {
        dir: &dir,
        longest: &unlimited,
    };
    // Side by side, each in a directory of its own, to keep the test short.
    let other = Scratch::new("exec", "unwatched");
    thread::scope(|scope| {
        let unwatched = scope.spawn(|| run_writer(LONG_WRITER, &other, &FILE_KEEPS_IDLE_OFF, None));
        let watched = run_writer(WRITER, &dir, &FILE_KEEPS_IDLE_OFF, Some(&written));
        assert_exited(&watched, 0);
        let unwatched = unwatched.join().unwrap();
        assert_eq!(unwatched.ending, Ending::Stalled);
        assert_eq!(unwatched.stall, Some(Stall::Idle));
    });
}

/// A file with a limit written past it is a stall, though the tree keeps
/// writing and writes other files in between; a file without a limit is
/// not.
///
/// The capped tree writes until it is killed, so a limit of the watchdog
/// ends it: the file's, or the idle or total limit for a tree starved of
/// time, and the stall says which. The file's limit ends it no sooner than
/// the limit after the first look that found the file written.
#[test]
fn a_file_written_past_its_limit_is_a_stall() {
    let dir = Scratch::new("exec", "written-long");
    let log_only = |path: &Path| (path.file_name() == Some("log".as_ref())).then_some(FILE_STALL);
    let written = Written {
        dir: &dir,
        longest: &log_only,
    };
    let both = "while :; do echo . >> \"$1/log\"; sleep 0.2; echo . >> \"$1/other\"; sleep 0.2; \
                done";
    let capped = run_writer(both, &dir, &LIMITS, Some(&written));
    assert_eq!(capped.ending, Ending::Stalled);
    assert_eq!(capped.stall, Some(Stall::File), "{:?}", capped.elapsed);
    assert_eq!(capped.over, Some(dir.join("log")));
    assert!(capped.elapsed >= FILE_STALL, "{:?}", capped.elapsed);
    let other = WRITER.replace("$1/log", "$1/other");
    let free = run_writer(&other, &dir, &LIMITS, Some(&written));
    assert_exited(&free, 0);
}
