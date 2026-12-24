use clap::error::ErrorKind;

use super::*;

/// `--validation` skips a run on the dxmt-mullion tree and exits with 0, so with
/// `--shader-validation` it would pass without a test.
#[test]
fn a_run_takes_one_of_the_two_validations() {
    let parse = |options: &[&str]| {
        let run = ["conformance", "run", "--dxgi", "dxmt-mullion", "mullion"];
        Cli::try_parse_from(run.iter().chain(options)).map(drop)
    };
    for checks in ["full", "no-global-memory"] {
        assert!(parse(&["--shader-validation", checks]).is_ok());
        let error = parse(&["--validation", "--shader-validation", checks]).unwrap_err();
        assert_eq!(error.kind(), ErrorKind::ArgumentConflict);
        assert_eq!(error.exit_code(), 2);
    }
    assert!(parse(&["--validation"]).is_ok());
}
