use super::*;
use crate::mullion_output::{TestResult, Verdict};

fn listed(name: &str, timeout: u64, program: &str) -> Listed {
    Listed {
        name: name.to_owned(),
        timeout,
        program: program.to_owned(),
    }
}

fn tests() -> Vec<Listed> {
    vec![
        listed("d3d12_clear", 600, "/t/d3d12_clear.exe"),
        listed("host_airconv", 30, "/t/host_airconv"),
        listed("d3d12_streamout", 300, "/t/d3d12_streamout.exe"),
        listed("d3d11_streamout", 300, "/t/d3d11_streamout.exe"),
    ]
}

fn result(family: &str, verdict: Verdict, name: &str, said: &str) -> TestResult {
    TestResult {
        family: family.to_owned(),
        verdict,
        name: name.to_owned(),
        seconds: Some(1.0),
        said: said.to_owned(),
    }
}

fn report(results: Vec<TestResult>, not_run: &[(&str, &str)]) -> Report {
    Report {
        results,
        not_run: not_run
            .iter()
            .map(|(name, why)| ((*name).to_owned(), (*why).to_owned()))
            .collect(),
        logs: PathBuf::from("/t/logs"),
    }
}

#[test]
fn run_py_runs_the_bundle_s_mullion_with_the_cached_compilers() {
    let tree = MullionTests {
        dir: PathBuf::from("/m"),
        commit: String::from("9b78f8fe"),
        tests: tests(),
    };
    let args = run_py_args(
        &tree,
        Path::new("/dist/wine"),
        Path::new("/state/prefix"),
        Path::new("/cache/mullion-compilers"),
        Some("native-metal3"),
        false,
        &["d3d12_clear"],
    );
    let args: Vec<&str> = args.iter().map(|arg| arg.to_str().unwrap()).collect();
    assert_eq!(
        args,
        [
            "python3",
            "/m/src/tests/run.py",
            "--build",
            "/m/arm64x",
            "--wine",
            "/dist/wine",
            "--prefix",
            "/state/prefix",
            "--no-install",
            "--fresh",
            "--compilers",
            "/cache/mullion-compilers",
            "--family",
            "native-metal3",
            "--exact",
            "d3d12_clear",
        ]
    );
    let every = run_py_args(
        &tree,
        Path::new("/w"),
        Path::new("/p"),
        Path::new("/c"),
        None,
        true,
        &["a", "b"],
    );
    assert!(every.ends_with(&[
        OsString::from("--validate"),
        OsString::from("--family"),
        OsString::from("native-metal3,native"),
        OsString::from("--exact"),
        OsString::from("a"),
        OsString::from("b")
    ]));
}

#[test]
fn a_test_may_run_while_it_writes_up_to_its_timeout() {
    let tests = tests();
    let batch: Vec<&Listed> = vec![&tests[0], &tests[2]];
    let every = batch_limits(&batch, None);
    assert_eq!(every.idle, NO_PROGRESS);
    let both = Duration::from_mins(15) + SAMPLING * 2;
    assert_eq!(every.total, both * 2 + OVERHEAD);
    let one = batch_limits(&batch, Some("native"));
    assert_eq!(one.idle, NO_PROGRESS);
    assert_eq!(one.total, both + OVERHEAD);
}

/// A result of `name` as `family`, as the runner keeps it.
fn kept(name: &str, family: &str) -> Found {
    Found {
        unit: unit_of(family),
        name: name.to_owned(),
        outcome: outcome(Verdict::Passed, "passed"),
        seconds: 1.0,
        log: None,
        said: String::from("passed"),
    }
}

/// The families and names of `runs`.
fn runs_of(runs: &[FamilyRun<'_>]) -> Vec<(Option<&'static str>, Vec<String>)> {
    runs.iter()
        .map(|(family, tests)| {
            (
                *family,
                tests.iter().map(|test| test.name.clone()).collect(),
            )
        })
        .collect()
}

/// After a stall in a run as every family, a test with its `native`
/// result is finished, one with only its `native-metal3` result still runs
/// as `native`, and one without a result runs as both; after one as a
/// family, a test without its result runs as it again.
#[test]
fn after_a_stall_each_test_runs_as_the_families_it_lacks() {
    let tests = [
        listed("a", 600, "/t/a.exe"),
        listed("b", 600, "/t/b.exe"),
        listed("c", 600, "/t/c.exe"),
        listed("d", 600, "/t/d.exe"),
    ];
    let pending: Vec<&Listed> = tests.iter().collect();
    let in_metal3 = [kept("a", "native-metal3"), kept("b", "native-metal3")];
    assert_eq!(
        runs_of(&left_after(&pending, &in_metal3, None)),
        [
            (Some("native"), vec![String::from("a"), String::from("b")]),
            (None, vec![String::from("c"), String::from("d")]),
        ]
    );
    let in_native = [
        kept("a", "native-metal3"),
        kept("b", "native-metal3"),
        kept("a", "native"),
        kept("b", "native"),
        kept("c", "native"),
    ];
    assert_eq!(
        runs_of(&left_after(&pending, &in_native, None)),
        [(None, vec![String::from("d")])]
    );
    let one = [kept("a", "native")];
    assert_eq!(
        runs_of(&left_after(&pending, &one, Some("native"))),
        [(
            Some("native"),
            vec![String::from("b"), String::from("c"), String::from("d")]
        )]
    );
    let all: Vec<Found> = ["a", "b", "c", "d"]
        .into_iter()
        .map(|name| kept(name, "native-metal3"))
        .collect();
    let none: Vec<(Option<&str>, Vec<String>)> = Vec::new();
    assert_eq!(
        runs_of(&left_after(&pending, &all, Some("native-metal3"))),
        none
    );
}

/// The stalled test's time is what the results before it left of run.py's.
#[test]
fn a_stalled_test_took_the_time_the_others_left() {
    let before = [kept("a", "native"), kept("b", "native")];
    let quiet = Stalled {
        ran: Duration::from_secs(50),
        why: stall_reason(Some(Stall::Idle), &batch_limits(&[], None)),
    };
    let stalled = stall(&before, Path::new("/t/logs"), "c", "native-metal3", &quiet);
    assert_eq!(stalled.unit, unit_of("native-metal3"));
    assert_eq!(stalled.outcome.status, Status::Stall);
    assert!((stalled.seconds - 48.0).abs() < 1e-9);
    assert_eq!(
        stalled.log.as_deref(),
        Some(Path::new("/t/logs/c.native-metal3.0.txt"))
    );
    assert_eq!(
        stalled.said,
        "still running after 48 s, with no output for the runner's limit of 45 s"
    );
}

/// A test's log may be written for its timeout, run.py's sampling and the
/// leeway; other files of the logs have no limit.
#[test]
fn a_test_s_log_may_be_written_up_to_its_timeout_and_the_sampling() {
    let tests = tests();
    let batch: Vec<&Listed> = tests.iter().collect();
    let limit = Duration::from_secs(300) + SAMPLING + LEEWAY;
    for log in [
        "/l/d3d11_streamout.native.0.txt",
        "/l/d3d11_streamout.native-metal3.0.txt",
    ] {
        assert_eq!(log_limit(&batch, Path::new(log)), Some(limit), "{log}");
    }
    for other in [
        "/l/d3d11_streamout.native.0.txt.4242.sample",
        "/l/d3d11_streamout.other.0.txt",
        "/l/d3d12_unknown.native.0.txt",
        "/l/test-peaks.json",
    ] {
        assert_eq!(log_limit(&batch, Path::new(other)), None, "{other}");
    }
}

/// A test whose log was written past its limit is the stall of the run,
/// and the tests after it run again; with no test running, the run cannot
/// say which test stalled.
#[test]
fn a_test_written_past_its_limit_stalls_and_the_rest_run_again() {
    let dir = crate::scratch::Scratch::new("runner-mullion", "capped");
    let since = SystemTime::now() - Duration::from_mins(15);
    let done = File::create(dir.join("a.native.0.txt")).unwrap();
    done.set_modified(since + Duration::from_secs(1)).unwrap();
    let running = File::create(dir.join("b.native.0.txt")).unwrap();
    running
        .set_modified(since + Duration::from_mins(14))
        .unwrap();
    let stdout =
        "native  passed   a                                   1.0 s  passed: 0 wrong results\n";
    let limits = batch_limits(&[], Some("native"));
    let capped = Stalled {
        ran: Duration::from_secs(701),
        why: stall_reason(Some(Stall::File), &limits),
    };
    let found = stalled_run(
        stdout,
        &dir,
        &["a", "b", "c"],
        Some("native"),
        since,
        &capped,
    )
    .unwrap();
    let got: Vec<(&str, Status)> = found
        .iter()
        .map(|f| (f.name.as_str(), f.outcome.status))
        .collect();
    assert_eq!(got, [("a", Status::Ok), ("b", Status::Stall)]);
    assert_eq!(
        found[1].said,
        "still running after 700 s, past the runner's limit of its timeout and 80 s"
    );
    let tests = [
        listed("a", 600, "/t/a.exe"),
        listed("b", 600, "/t/b.exe"),
        listed("c", 600, "/t/c.exe"),
    ];
    let pending: Vec<&Listed> = tests.iter().collect();
    assert_eq!(
        runs_of(&left_after(&pending, &found, Some("native"))),
        [(Some("native"), vec![String::from("c")])]
    );
    let after = stalled_run(stdout, &dir, &["a"], Some("native"), since, &capped).unwrap_err();
    assert!(after.contains("with no test running"), "{after}");
}

#[test]
fn the_running_test_is_the_newest_log_without_a_result() {
    let dir = crate::scratch::Scratch::new("runner-mullion", "running");
    let before = SystemTime::now() - Duration::from_secs(60);
    let old = File::create(dir.join("a.native-metal3.0.txt")).unwrap();
    old.set_modified(before - Duration::from_secs(60)).unwrap();
    let done = File::create(dir.join("a.native.0.txt")).unwrap();
    done.set_modified(before + Duration::from_secs(1)).unwrap();
    let running = File::create(dir.join("b.native.0.txt")).unwrap();
    running
        .set_modified(before + Duration::from_secs(2))
        .unwrap();
    let mut partial = report(vec![result("native", Verdict::Passed, "a", "passed")], &[]);
    partial.logs = dir.to_path_buf();
    assert_eq!(
        running_test(&dir, &["a", "b"], &partial, before),
        Some((String::from("b"), "native"))
    );
    assert_eq!(running_test(&dir, &["a"], &partial, before), None);
}

#[test]
fn a_partial_report_has_the_results_printed_before_the_end() {
    let stdout =
        "native  passed   d3d12_clear                         1.0 s  passed: 0 wrong results\n";
    let partial = parse_partial(stdout, Path::new("/t/logs")).unwrap();
    let found = results_of(&partial, &["d3d12_clear", "d3d12_late"], None).unwrap();
    let got: Vec<(&str, Status)> = found
        .iter()
        .map(|f| (f.name.as_str(), f.outcome.status))
        .collect();
    assert_eq!(got, [("d3d12_clear", Status::Ok)]);
    assert!(parse_report(stdout).is_err());
}

#[test]
fn a_first_pass_runs_the_tests_in_wine_or_those_selected() {
    let tests = tests();
    let names = |runs: &[FamilyRun<'_>]| -> Vec<(Option<String>, Vec<String>)> {
        runs.iter()
            .map(|(family, chosen)| {
                (
                    family.map(str::to_owned),
                    chosen.iter().map(|test| test.name.clone()).collect(),
                )
            })
            .collect()
    };
    let none = BTreeSet::new();
    let all = first_runs(&tests, None, &none, &none).unwrap();
    assert_eq!(
        names(&all),
        [(
            None,
            vec![String::from("d3d12_clear"), String::from("d3d12_streamout")]
        )]
    );
    let only: BTreeSet<(String, Key)> = [
        ("native_metal3", "d3d12_clear"),
        ("native", "d3d12_streamout"),
        ("native", "d3d12_clear"),
    ]
    .into_iter()
    .map(|(unit, key)| (unit.to_owned(), Key::Function(key.to_owned())))
    .collect();
    let selected = first_runs(&tests, Some(&only), &none, &none).unwrap();
    assert_eq!(
        names(&selected),
        [
            (
                Some(String::from("native")),
                vec![String::from("d3d12_clear"), String::from("d3d12_streamout")]
            ),
            (
                Some(String::from("native-metal3")),
                vec![String::from("d3d12_clear")]
            ),
        ]
    );
    let host: BTreeSet<(String, Key)> = [(
        String::from("native"),
        Key::Function(String::from("host_airconv")),
    )]
    .into();
    let error = first_runs(&tests, Some(&host), &none, &none)
        .err()
        .unwrap_or_default();
    assert!(
        error.contains("no host_airconv that runs in Wine"),
        "{error}"
    );
}

/// `(unit, key)` slots of a first pass, each a family and a test name.
fn slots(keys: &[(&str, &str)]) -> BTreeSet<(String, Key)> {
    keys.iter()
        .map(|(family, name)| (unit_of(family), Key::Function((*name).to_owned())))
        .collect()
}

/// A test whose baseline stalls in a family is not handed to run.py in it:
/// it runs alone as the other family when the baseline has a key there and
/// that key did not stall, and not at all otherwise. A selection runs what
/// it names whatever stalled.
#[test]
fn a_first_pass_hands_run_py_no_stalled_key() {
    let tests = [
        listed("plain", 600, "/t/plain.exe"),
        listed("native_only", 600, "/t/native_only.exe"),
        listed("native_stalls", 600, "/t/native_stalls.exe"),
        listed("metal3_stalls", 600, "/t/metal3_stalls.exe"),
        listed("both_stall", 600, "/t/both_stall.exe"),
        listed("host_tool", 30, "/t/host_tool"),
    ];
    let recorded = slots(&[
        (EVERY, "plain"),
        (METAL3, "plain"),
        (EVERY, "native_only"),
        (EVERY, "native_stalls"),
        (METAL3, "native_stalls"),
        (EVERY, "metal3_stalls"),
        (METAL3, "metal3_stalls"),
        (EVERY, "both_stall"),
        (METAL3, "both_stall"),
    ]);
    let stalled = slots(&[
        (EVERY, "native_only"),
        (EVERY, "native_stalls"),
        (METAL3, "metal3_stalls"),
        (EVERY, "both_stall"),
        (METAL3, "both_stall"),
    ]);
    let runs = first_runs(&tests, None, &stalled, &recorded).unwrap();
    let names = |list: &[&str]| list.iter().map(|name| (*name).to_owned()).collect();
    assert_eq!(
        runs_of(&runs),
        [
            (None, names(&["plain"])),
            (Some(EVERY), names(&["metal3_stalls"])),
            (Some(METAL3), names(&["native_stalls"])),
        ]
    );

    let none = BTreeSet::new();
    let unchanged = first_runs(&tests, None, &none, &recorded).unwrap();
    assert_eq!(runs_of(&unchanged).len(), 1);
    assert_eq!(unchanged[0].1.len(), 5);

    let only = slots(&[(EVERY, "both_stall")]);
    let selected = first_runs(&tests, Some(&only), &stalled, &recorded).unwrap();
    assert_eq!(runs_of(&selected), [(Some(EVERY), names(&["both_stall"]))]);

    let every_stalled = slots(&[(EVERY, "plain"), (METAL3, "plain")]);
    let alone = [listed("plain", 600, "/t/plain.exe")];
    let skipped = first_runs(&alone, None, &every_stalled, &recorded).unwrap();
    assert_eq!(runs_of(&skipped), []);
}

/// A stalled key is taken from the baseline only for a test of the tree
/// that runs in Wine, on the pass's leg.
#[test]
fn a_stalled_key_of_a_test_the_tree_lacks_is_not_skipped() {
    let stall = Outcome {
        status: Status::Stall,
        failed: 0,
        sites: 0,
        todo_succeeded: 0,
        skipped: 0,
        unexplained: 0,
    };
    let id = |leg, unit: &str, name: &str| TestId {
        leg,
        unit: unit.to_owned(),
        key: Key::Function(name.to_owned()),
    };
    let kept = id(PeDir::Aarch64, "native_metal3", "d3d12_clear");
    let stalled: BTreeMap<TestId, Outcome> = [
        (kept.clone(), stall),
        (id(PeDir::Aarch64, "native", "d3d12_gone"), stall),
        (id(PeDir::Aarch64, "native", "host_airconv"), stall),
        (id(PeDir::X86_64, "native", "d3d12_clear"), stall),
    ]
    .into();
    let got: Vec<&TestId> = skipped_tests(&stalled, &tests(), PeDir::Aarch64)
        .into_keys()
        .collect();
    assert_eq!(got, [&kept]);
}

#[test]
fn every_result_and_every_test_not_run_is_an_outcome() {
    let report = report(
        vec![
            result("native", Verdict::Passed, "d3d12_clear", "passed"),
            result(
                "native",
                Verdict::Failed,
                "d3d12_clear_dxil",
                "failed: 2 wrong results",
            ),
            result(
                "native-metal3",
                Verdict::Failed,
                "d3d12_clear",
                "failed: 2 wrong results",
            ),
        ],
        &[(
            "d3d12_dxil",
            "the prefix has no Microsoft DXC (--compilers)",
        )],
    );
    let found = found(&report, &["d3d12_clear", "d3d12_dxil", "d3d11_lost"], None).unwrap();
    let got: Vec<(&str, &str, Status)> = found
        .iter()
        .map(|f| (f.unit.as_str(), f.name.as_str(), f.outcome.status))
        .collect();
    assert_eq!(
        got,
        [
            ("native", "d3d12_clear", Status::Ok),
            ("native_metal3", "d3d12_clear", Status::Fail),
            ("native", "d3d12_dxil", Status::NotReached),
            ("native", "d3d11_lost", Status::NotReached),
        ]
    );
    assert_eq!(
        found[1].log,
        Some(PathBuf::from("/t/logs/d3d12_clear.native-metal3.0.txt"))
    );
    assert_eq!(found[1].outcome.failed, 2);
    assert_eq!(found[2].log, None);
    assert!(
        found[2].said.contains("no Microsoft DXC"),
        "{}",
        found[2].said
    );
    assert_eq!(found[3].said, "run.py gave no result");
}

#[test]
fn a_run_as_one_family_keeps_its_unit() {
    let metal3 = report(
        vec![result(
            "native-metal3",
            Verdict::Passed,
            "d3d12_clear",
            "passed",
        )],
        &[],
    );
    let found = found(
        &metal3,
        &["d3d12_clear", "d3d12_gone"],
        Some("native-metal3"),
    )
    .unwrap();
    let got: Vec<(&str, &str)> = found
        .iter()
        .map(|f| (f.unit.as_str(), f.name.as_str()))
        .collect();
    assert_eq!(
        got,
        [
            ("native_metal3", "d3d12_clear"),
            ("native_metal3", "d3d12_gone")
        ]
    );
    let error = super::found(&metal3, &["d3d12_clear"], Some("native"))
        .err()
        .unwrap_or_default();
    assert!(error.contains("not only as native"), "{error}");
    let twice = report(
        vec![
            result("native", Verdict::Passed, "d3d12_clear", "passed"),
            result("native", Verdict::Passed, "d3d12_clear", "passed"),
        ],
        &[],
    );
    assert!(super::found(&twice, &["d3d12_clear"], None).is_err());
}

/// The variables `pairs` as an environment.
fn env(pairs: &[(&str, &str)]) -> Vec<(OsString, OsString)> {
    pairs
        .iter()
        .map(|(name, value)| (OsString::from(name), OsString::from(value)))
        .collect()
}

const API_VALIDATION: (&str, &str) = ("MTL_DEBUG_LAYER", "1");

#[test]
fn run_py_s_tests_trace_no_faults_and_keep_the_caller_s_channels() {
    let ran = |debug: &str| run_py_env(&env(&[("WINEPREFIX", "/p"), ("WINEDEBUG", debug)]), None);
    let expected = |debug: &str| env(&[("WINEPREFIX", "/p"), ("WINEDEBUG", debug), API_VALIDATION]);
    assert_eq!(ran(DEFAULT_WINEDEBUG), expected("fixme-all,+loaddll"));
    assert_eq!(
        ran(&format!("{DEFAULT_WINEDEBUG},+win")),
        expected("fixme-all,+loaddll,+win")
    );
    let other = ("NOT_WINEDEBUG", DEFAULT_WINEDEBUG);
    assert_eq!(
        run_py_env(&env(&[other]), None),
        env(&[other, API_VALIDATION])
    );
}

/// Metal's API validation is on in every run; its shader validation comes
/// with run.py's `--validate`, and the environment only narrows it.
#[test]
fn run_py_s_tests_run_under_metal_s_api_validation() {
    let prefix = ("WINEPREFIX", "/p");
    let ran = |shaders| run_py_env(&env(&[prefix]), shaders);
    assert_eq!(ran(None), env(&[prefix, API_VALIDATION]));
    assert_eq!(
        ran(Some(ShaderValidation::Full)),
        env(&[prefix, API_VALIDATION])
    );
    assert_eq!(
        ran(Some(ShaderValidation::NoGlobalMemory)),
        env(&[
            prefix,
            API_VALIDATION,
            ("MTL_SHADER_VALIDATION_GLOBAL_MEMORY", "0")
        ])
    );
}

#[test]
fn a_key_keeps_the_head_of_a_long_log() {
    let dir = crate::scratch::Scratch::new("runner-mullion", "head");
    let short = dir.join("short.txt");
    fs::write(&short, "compatdb: x\n").unwrap();
    assert_eq!(read_head(&short).unwrap(), (b"compatdb: x\n".to_vec(), 12));
    let long = dir.join("long.txt");
    File::create(&long).unwrap().set_len(LOG_KEPT + 5).unwrap();
    let (head, size) = read_head(&long).unwrap();
    assert_eq!(
        (u64::try_from(head.len()).unwrap(), size),
        (LOG_KEPT, LOG_KEPT + 5)
    );
}

#[test]
fn a_wine_that_runs_no_test_stops_the_run() {
    for why in ["the Wine runs no aarch64 programs", "no Wine runs here"] {
        let none = report(Vec::new(), &[("d3d12_clear", why)]);
        let error = found(&none, &["d3d12_clear"], None)
            .err()
            .unwrap_or_default();
        assert!(error.contains(why), "{error}");
    }
}

#[test]
fn a_pass_orders_its_keys_by_family_then_as_listed() {
    let tests = tests();
    let key = |name: &str| Key::Function(name.to_owned());
    let mut keys = [
        ("native_metal3", key("d3d12_clear")),
        ("native", key("d3d11_streamout")),
        ("native", key("d3d12_clear")),
    ];
    keys.sort_by_key(|(unit, key)| position(&tests, unit, key));
    assert_eq!(
        keys,
        [
            ("native", key("d3d12_clear")),
            ("native", key("d3d11_streamout")),
            ("native_metal3", key("d3d12_clear")),
        ]
    );
}
