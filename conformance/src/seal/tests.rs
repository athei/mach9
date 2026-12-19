use super::*;

const APP: &str = "/r/dist/wine/wine.app";

/// codesign's output on a bundle that verifies.
const VALID: &str = "\
--prepared:/r/dist/wine/wine.app/Contents/Frameworks/winerealloc.dylib
--validated:/r/dist/wine/wine.app/Contents/Frameworks/winerealloc.dylib
/r/dist/wine/wine.app: valid on disk
/r/dist/wine/wine.app: satisfies its Designated Requirement
";

/// codesign's output on the bundle of mach9 #383, after a d3d11 run.
const STRAY: &str = "\
--prepared:/r/dist/wine/wine.app/Contents/Frameworks/winerealloc.dylib
--validated:/r/dist/wine/wine.app/Contents/Frameworks/winerealloc.dylib
/r/dist/wine/wine.app: a sealed resource is missing or invalid
file added: /r/dist/wine/wine.app/Contents/SharedSupport/wine/lib/wine/tests/i386-windows/mtld3d_shaders.bin.lock
file added: /r/dist/wine/wine.app/Contents/SharedSupport/wine/lib/wine/tests/i386-windows/mtld3d-logs/d3d11_test-81349.log
";

const LOCK: &str =
    "file added: Contents/SharedSupport/wine/lib/wine/tests/i386-windows/mtld3d_shaders.bin.lock";
const LOG: &str = "file added: \
                   Contents/SharedSupport/wine/lib/wine/tests/i386-windows/mtld3d-logs/\
                   d3d11_test-81349.log";

fn reading(valid: bool, output: &str) -> Reading {
    Reading::parse(Path::new(APP), valid, output)
}

#[test]
fn codesign_s_file_lines_are_read_relative_to_the_bundle() {
    let valid = reading(true, VALID);
    assert!(valid.valid);
    assert!(valid.files.is_empty());
    let stray = reading(false, STRAY);
    assert!(!stray.valid);
    let files: Vec<&str> = stray.files.iter().map(String::as_str).collect();
    assert_eq!(files, [LOG, LOCK]);
    let other = reading(
        false,
        "file modified: /r/dist/wine/wine.app/Contents/MacOS/wine\n\
         file missing: /elsewhere/x\n\
         nested code is modified or invalid\n",
    );
    let files: Vec<&str> = other.files.iter().map(String::as_str).collect();
    assert_eq!(
        files,
        [
            "file missing: /elsewhere/x",
            "file modified: Contents/MacOS/wine"
        ]
    );
}

#[test]
fn a_run_that_adds_files_fails_naming_them() {
    let error = compare(
        Path::new(APP),
        &reading(true, VALID),
        &reading(false, STRAY),
    )
    .unwrap_err();
    assert_eq!(
        error,
        format!(
            "the run changed {APP}, so its signature no longer verifies; delete what the run \
             added or bundle again:\n  {LOG}\n  {LOCK}"
        )
    );
}

#[test]
fn an_unchanged_bundle_passes_whether_it_verified_or_not() {
    let app = Path::new(APP);
    assert_eq!(
        compare(app, &reading(true, VALID), &reading(true, VALID)),
        Ok(())
    );
    assert_eq!(
        compare(app, &reading(false, STRAY), &reading(false, STRAY)),
        Ok(())
    );
    let unsigned = "/r/dist/wine/wine.app: code object is not signed at all\n";
    assert_eq!(
        compare(app, &reading(false, unsigned), &reading(false, unsigned)),
        Ok(())
    );
}

#[test]
fn only_the_files_the_run_changes_count_on_a_bundle_that_did_not_verify() {
    let app = Path::new(APP);
    let before = reading(false, STRAY);
    let more = format!("{STRAY}file modified: {APP}/Contents/Info.plist\n");
    let error = compare(app, &before, &reading(false, &more)).unwrap_err();
    assert!(
        error.ends_with(":\n  file modified: Contents/Info.plist"),
        "{error}"
    );
    let error = compare(app, &before, &reading(true, VALID)).unwrap_err();
    assert!(
        error.ends_with(&format!(
            ":\n  before the run only: {LOG}\n  before the run only: {LOCK}"
        )),
        "{error}"
    );
}

#[test]
fn a_bundle_that_stops_verifying_without_a_file_line_fails_with_codesign_s_output() {
    let after = reading(
        false,
        "/r/dist/wine/wine.app: invalid signature (code or signature have been modified)\n",
    );
    let error = compare(Path::new(APP), &reading(true, VALID), &after).unwrap_err();
    assert_eq!(
        error,
        format!(
            "the run changed {APP}: its signature no longer verifies: {APP}: invalid signature \
             (code or signature have been modified)"
        )
    );
}

#[test]
fn only_a_bundle_that_does_not_verify_gets_a_note() {
    let app = Path::new(APP);
    assert_eq!(reading(true, VALID).note(app), None);
    let note = reading(false, STRAY).note(app).unwrap_or_default();
    assert!(note.contains("(2 files differ from its seal)"), "{note}");
    let note = reading(false, "not signed\n").note(app).unwrap_or_default();
    assert!(
        note.ends_with("cannot tell the files it changes: not signed"),
        "{note}"
    );
}

#[test]
fn a_missing_bundle_reads_as_not_verified() {
    let reading = read(Path::new("/nonexistent/conformance-seal/wine.app"));
    assert!(!reading.valid);
    assert!(reading.files.is_empty());
}
