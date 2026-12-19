use super::*;

fn key(name: &str) -> Key {
    Key::Function(name.to_owned())
}

const PASS: &str = "\
d3d12: ======== test_clear begin ========\r
d3d12: ======== test_clear end ==========\r
d3d12: 12 tests executed (0 failures, 0 successful todo, 0 skipped, 0 todo, 0 bugs).\r
";

const FAILURES: &str = "\
d3d12: ======== test_clear begin ========
test_clear:120: Test failed: Got 0x1, expected 0x2.
test_clear:120:format 3: Test failed: Got 0x1, expected 0x2.
test_clear:140: Todo succeeded: Got 1.
test_clear:150: Test skipped: No MSAA.
test_clear:151: Todo: Got 0.
test_clear:152: Bug: Got 2.
test_clear:160: Trace with Test failed: inside.
test_clear:161: Todo: Got 1; a check said: Test failed: earlier.
test_clear:162:format 2: Bug: Got 3, see: Test skipped: no.
test_clear:163: Fixed bug: Got 4: Todo succeeded: no.
d3d12: ======== test_clear end ==========
d3d12: 30 tests executed (3 failures, 1 successful todo, 1 skipped, 1 todo, 1 bugs).
";

#[test]
fn a_clean_run_passes() {
    let run = parse_run(PASS, "d3d12", &key("test_clear"), Ending::Exited(0));
    assert_eq!(run.outcome.status, Status::Ok);
    assert_eq!(run.outcome.failed, 0);
    assert_eq!(run.crash, None);
}

#[test]
fn failures_and_todo_successes_are_counted_by_line() {
    let run = parse_run(FAILURES, "d3d12", &key("test_clear"), Ending::Exited(1));
    let outcome = run.outcome;
    assert_eq!(outcome.status, Status::Fail);
    assert_eq!(outcome.failed, 2);
    assert_eq!(outcome.sites, 1);
    assert_eq!(outcome.todo_succeeded, 1);
    assert_eq!(outcome.skipped, 1);
    assert_eq!(outcome.unexplained, 1);
}

#[test]
fn a_summary_with_a_lost_failure_line_fails() {
    let text = PASS.replace("(0 failures", "(1 failures");
    let run = parse_run(&text, "d3d12", &key("test_clear"), Ending::Exited(1));
    assert_eq!(run.outcome.status, Status::Fail);
    assert_eq!(run.outcome.unexplained, 1);
}

#[test]
fn a_run_without_summary_or_with_another_exit_code_crashes() {
    let cut = "d3d12: ======== test_clear begin ========\n";
    let run = parse_run(cut, "d3d12", &key("test_clear"), Ending::Exited(5));
    assert_eq!(run.outcome.status, Status::Crash);
    assert_eq!(run.crash, Some(Crash::NoSummary));
    let run = parse_run(PASS, "d3d12", &key("test_clear"), Ending::Exited(5));
    assert_eq!(
        run.crash,
        Some(Crash::ExitCode {
            code: 5,
            failures: 0
        })
    );
    let run = parse_run(PASS, "d3d12", &key("test_clear"), Ending::Signaled(11));
    assert_eq!(run.crash, Some(Crash::Signal(11)));
    let run = parse_run(cut, "d3d12", &key("test_clear"), Ending::Stalled);
    assert_eq!(run.outcome.status, Status::Stall);
}

#[test]
fn a_key_without_its_begin_line_was_not_reached() {
    let run = parse_run(PASS, "d3d12", &key("test_other"), Ending::Exited(0));
    assert_eq!(run.outcome.status, Status::NotReached);
}

#[test]
fn the_listing_drops_the_stress_tests() {
    let names = parse_listing(
        "test_create_device\r\ntest_clear\ntest_stress_suballocation\n\n",
        Ending::Exited(0),
    )
    .unwrap();
    assert_eq!(names, ["test_create_device", "test_clear"]);
}

#[test]
fn a_listing_that_did_not_end_cleanly_or_printed_other_lines_is_refused() {
    let crashed = parse_listing("test_clear\n", Ending::Exited(5)).unwrap_err();
    assert!(crashed.contains("Exited(5)"), "{crashed}");
    let other = parse_listing("test_clear\nwarning: x\n", Ending::Exited(0)).unwrap_err();
    assert!(other.contains("\"warning: x\""), "{other}");
    assert!(parse_listing("\n", Ending::Exited(0)).is_err());
}
