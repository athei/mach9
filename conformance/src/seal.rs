//! Checks that `run` and `record` leave the bundle's signed `wine.app` as
//! they found it.
//!
//! The tests run from copies in the working directory
//! ([`crate::layout::State::test_copy`]), since mtld3d writes its shader
//! cache and its logs beside the executable. A file a test process writes
//! into the bundle all the same breaks its code signature, and a signed
//! bundle whose signature does not verify is no bundle the launcher runs.
//!
//! So the runner reads `codesign --verify --strict -vv` of `wine.app`
//! before and after the run ([`read`]) and fails the run when the files
//! codesign names as added, modified or missing differ ([`compare`]), or
//! when a bundle that verified before no longer does. A bundle that does
//! not verify before the run, such as a copy with a binary swapped in by
//! hand, is no error: only the changes the run makes count. A file that was
//! modified before the run and is modified again keeps its line, so that
//! change is not seen.

use std::{collections::BTreeSet, fmt::Write as _, path::Path, process::Command};

/// The tool that verifies the signature.
const CODESIGN: &str = "/usr/bin/codesign";

/// The prefixes of the lines in which codesign names a file that differs
/// from the bundle's seal.
const FILE_LINES: [&str; 3] = ["file added: ", "file modified: ", "file missing: "];

/// The state of the bundle's signature at one time.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Reading {
    /// Whether codesign verified the bundle.
    pub valid: bool,
    /// codesign's `file added`, `file modified` and `file missing` lines,
    /// without the bundle's path in front of the file.
    pub files: BTreeSet<String>,
    /// codesign's output, or why it could not run.
    pub output: String,
}

impl Reading {
    /// The reading of codesign's merged output `output` on `app`, which
    /// ended with success when `valid`.
    #[must_use]
    pub fn parse(app: &Path, valid: bool, output: &str) -> Self {
        let app = app.to_string_lossy();
        let files = output
            .lines()
            .filter_map(|line| {
                FILE_LINES.iter().find_map(|prefix| {
                    line.strip_prefix(prefix).map(|path| {
                        let path = path
                            .strip_prefix(app.as_ref())
                            .and_then(|rest| rest.strip_prefix('/'))
                            .unwrap_or(path);
                        format!("{prefix}{path}")
                    })
                })
            })
            .collect();
        Self {
            valid,
            files,
            output: output.to_owned(),
        }
    }

    /// The line `run` and `record` print about the reading before the run:
    /// `None` for a bundle that verifies.
    #[must_use]
    pub fn note(&self, app: &Path) -> Option<String> {
        if self.valid {
            return None;
        }
        Some(if self.files.is_empty() {
            format!(
                "conformance: {} does not verify before the run and codesign names no file that \
                 differs, so the run cannot tell the files it changes: {}",
                app.display(),
                self.output.trim_end()
            )
        } else {
            format!(
                "conformance: {} does not verify before the run ({} files differ from its \
                 seal); the run fails only on the files it changes",
                app.display(),
                self.files.len()
            )
        })
    }
}

/// Read the signature state of `app` with
/// `codesign --verify --strict -vv`.
///
/// A codesign that cannot run gives a reading that does not verify and
/// names no file, with the error as its output.
#[must_use]
pub fn read(app: &Path) -> Reading {
    match Command::new(CODESIGN)
        .args(["--verify", "--strict", "-vv"])
        .arg(app)
        .output()
    {
        Ok(out) => {
            let mut text = String::from_utf8_lossy(&out.stdout).into_owned();
            text.push_str(&String::from_utf8_lossy(&out.stderr));
            Reading::parse(app, out.status.success(), &text)
        }
        Err(e) => Reading {
            valid: false,
            files: BTreeSet::new(),
            output: format!("{CODESIGN} cannot be run: {e}"),
        },
    }
}

/// Compare the readings of `app` before and after a run.
///
/// # Errors
///
/// Returns a message that names `app` and each of codesign's file lines
/// that came or went during the run; when none did and a bundle that
/// verified before does not verify after the run, one with codesign's
/// output after the run.
pub fn compare(app: &Path, before: &Reading, after: &Reading) -> Result<(), String> {
    let came: Vec<&String> = after.files.difference(&before.files).collect();
    let went: Vec<&String> = before.files.difference(&after.files).collect();
    if came.is_empty() && went.is_empty() {
        if before.valid && !after.valid {
            return Err(format!(
                "the run changed {}: its signature no longer verifies: {}",
                app.display(),
                after.output.trim_end()
            ));
        }
        return Ok(());
    }
    let mut message = format!(
        "the run changed {}, so its signature no longer verifies; delete what the run added \
         or bundle again:",
        app.display()
    );
    for line in came {
        let _ = write!(message, "\n  {line}");
    }
    for line in went {
        let _ = write!(message, "\n  before the run only: {line}");
    }
    Err(message)
}

#[cfg(test)]
mod tests;
