use super::*;

/// What run.py prints for two tests as both families, one of them failing,
/// and a third its prefix has no compiler for.
const REPORT: &str = "\
native  passed   d3d12_clear                         1.5 s  passed: 0 wrong results
native  failed   d3d11_streamout                     2.0 s  failed: 3 wrong values
                 streamout.cpp:120: Test failed: 1 != 2
                 log: /t/arm64x/meson-logs/tests/d3d11_streamout.native.0.txt
native-metal3  skipped  d3d12_clear                         0.4 s  skipped: no Metal 3 path

                   native  native-metal3
d3d12_clear        passed        skipped
d3d11_streamout    failed              -

1 tests not run: the prefix has no Microsoft DXC for aa64 programs (--compilers) (d3d12_dxil)

1 passed, 1 failed, 1 skipped; logs in /t/arm64x/meson-logs/tests
0 known, each with its cause in /t/src/tests/known-validated.txt
new: native(Apple M4) d3d11_streamout failed: 3 wrong values
";

#[test]
fn a_report_gives_each_result_and_test_not_run() {
    let report = parse_report(REPORT).unwrap();
    let results: Vec<_> = report
        .results
        .iter()
        .map(|r| (r.family.as_str(), r.verdict, r.name.as_str(), r.seconds))
        .collect();
    assert_eq!(
        results,
        [
            ("native", Verdict::Passed, "d3d12_clear", Some(1.5)),
            ("native", Verdict::Failed, "d3d11_streamout", Some(2.0)),
            ("native-metal3", Verdict::Skipped, "d3d12_clear", Some(0.4)),
        ]
    );
    assert_eq!(report.results[1].said, "failed: 3 wrong values");
    assert_eq!(
        report.not_run,
        [(
            String::from("d3d12_dxil"),
            String::from("the prefix has no Microsoft DXC for aa64 programs (--compilers)")
        )]
    );
    assert_eq!(
        report.log("d3d12_clear", "native-metal3"),
        PathBuf::from("/t/arm64x/meson-logs/tests/d3d12_clear.native-metal3.0.txt")
    );
}

#[test]
fn a_run_without_totals_is_an_error() {
    let cut = REPORT.split("1 passed,").next().unwrap();
    assert!(parse_report(cut).is_err());
    assert!(parse_report("no such test: d3d12_none\n").is_err());
}

#[test]
fn totals_that_do_not_count_the_results_are_an_error() {
    let text = REPORT.replace("1 passed, 1 failed", "2 passed, 1 failed");
    assert!(parse_report(&text).is_err());
}

#[test]
fn a_kept_result_has_no_time() {
    let text = "native  passed   d3d12_clear                         kept s  passed\n\
                1 passed, 0 failed, 0 skipped; logs in /t\n";
    let report = parse_report(text).unwrap();
    assert_eq!(report.results[0].seconds, None);
    assert_eq!(report.results[0].said, "passed");
}

#[test]
fn a_garbled_result_line_is_an_error() {
    let text = "native  passed   d3d12_clear  soon s  passed\n\
                1 passed, 0 failed, 0 skipped; logs in /t\n";
    assert!(parse_report(text).is_err());
}

#[test]
fn rows_and_explanations_are_no_results() {
    let text = "d3d12_clear  passed  passed\n\
                \x20                native  failed   d3d12_x  1.0 s  echoed by a test\n\
                0 passed, 0 failed, 0 skipped; logs in /t\n";
    assert_eq!(parse_report(text).unwrap().results, []);
}

#[test]
fn several_reasons_not_to_run() {
    let text = "3 tests not run: no Wine runs here (a, b); the prefix has no Microsoft \
                d3dcompiler_47 (and more) for i386 programs (--compilers) (c)\n\
                0 passed, 0 failed, 0 skipped; logs in /t\n";
    let report = parse_report(text).unwrap();
    let names: Vec<_> = report
        .not_run
        .iter()
        .map(|(name, _)| name.as_str())
        .collect();
    assert_eq!(names, ["a", "b", "c"]);
    assert_eq!(
        report.not_run[2].1,
        "the prefix has no Microsoft d3dcompiler_47 (and more) for i386 programs (--compilers)"
    );
}

#[test]
fn a_not_run_count_that_differs_from_its_names_is_an_error() {
    let text = "2 tests not run: no Wine runs here (a)\n\
                0 passed, 0 failed, 0 skipped; logs in /t\n";
    assert!(parse_report(text).is_err());
}

#[test]
fn verdicts_give_outcomes() {
    let ok = outcome(Verdict::Passed, "passed: 0 wrong results");
    assert_eq!((ok.status, ok.failed, ok.skipped), (Status::Ok, 0, 0));
    let skipped = outcome(Verdict::Skipped, "skipped: no MetalFX");
    assert_eq!((skipped.status, skipped.skipped), (Status::Ok, 1));
    let wrong = outcome(Verdict::Failed, "failed: 7 wrong of 9 checks");
    assert_eq!(
        (wrong.status, wrong.failed, wrong.sites),
        (Status::Fail, 7, 1)
    );
    let other = outcome(Verdict::Failed, "failed: HLSL did not compile");
    assert_eq!((other.status, other.failed), (Status::Fail, 1));
    let zero = outcome(Verdict::Failed, "failed: 0 wrong results");
    assert_eq!(zero.failed, 1);
    let faulted = outcome(Verdict::Failed, "said 'passed' after: GPU fault");
    assert_eq!(faulted.status, Status::Fail);
    for said in [
        "exit status 3 after: nothing",
        "failed: exception c0000005 at d3d12+0x10 while: drawing",
    ] {
        let crash = outcome(Verdict::Failed, said);
        assert_eq!(
            (crash.status, crash.failed, crash.sites),
            (Status::Crash, 0, 0)
        );
    }
    let stall = outcome(Verdict::Failed, "still running after 600 s: frame 3");
    assert_eq!(stall.status, Status::Stall);
    assert_eq!(not_run().status, Status::NotReached);
}

#[test]
fn units_name_families() {
    assert_eq!(unit_of("native-metal3"), "native_metal3");
    assert_eq!(family_of("native_metal3"), Some("native-metal3"));
    assert_eq!(family_of("native"), Some("native"));
    assert_eq!(family_of("metal3"), None);
}

#[test]
fn a_list_gives_each_test() {
    let tests = parse_list(
        "d3d12_clear 600 /t/arm64x/tests/d3d12/d3d12_clear.exe\n\
         host_airconv 30 /t/arm64x/tests/host/host_airconv\n",
    )
    .unwrap();
    assert_eq!(tests.len(), 2);
    assert_eq!(tests[0].timeout, 600);
    assert!(tests[0].runs_in_wine());
    assert_eq!(tests[0].file_name(), "d3d12_clear.exe");
    assert!(!tests[1].runs_in_wine());
}

#[test]
fn the_suite_has_only_the_dxgi_tests_of_d3d12_swap_chains() {
    let tests = parse_list(
        "d3d12_clear 600 /t/d3d12_clear.exe\n\
         d3d11_clear 600 /t/d3d11_clear.exe\n\
         d3d10_device 600 /t/d3d10_device.exe\n\
         dxgi_factory 600 /t/dxgi_factory.exe\n\
         dxgi_replace 600 /t/dxgi_replace.exe\n\
         dxgi_resize_queues 600 /t/dxgi_resize_queues.exe\n\
         nvapi_driver 600 /t/nvapi_driver.exe\n\
         host_airconv 30 /t/host_airconv\n",
    )
    .unwrap();
    let suite: Vec<&str> = tests
        .iter()
        .filter(|test| test.in_suite())
        .map(|test| test.name.as_str())
        .collect();
    assert_eq!(
        suite,
        [
            "d3d12_clear",
            "dxgi_replace",
            "dxgi_resize_queues",
            "nvapi_driver"
        ]
    );
}

#[test]
fn a_bad_list_is_an_error() {
    for text in [
        "",
        "d3d12_clear 600\n",
        "d3d12-clear 600 /t/a.exe\n",
        "d3d12_clear soon /t/a.exe\n",
        "a 1 /t/a.exe\na 1 /t/b.exe\n",
    ] {
        assert!(parse_list(text).is_err(), "{text:?}");
    }
}
