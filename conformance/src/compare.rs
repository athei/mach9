//! `compare`: per suite, the tests that pass on one DXGI-family tree and
//! not on the other, read from the committed baselines of both trees
//! ([`crate::baseline::dxgi_dir`]).
//!
//! A test passes when its baseline status is [`Status::Ok`]. A test that
//! passes on one tree passes there only when the other tree's baseline has
//! another status for it or no line at all; tests with no line on one tree
//! and no pass on the other are only counted. The baselines are the
//! recorded results of each tree, so a comparison needs no run and shows
//! what the last record of each tree gave. When their headers name another
//! Wine or another commit of a component both name, the report warns: the
//! difference may be the build's, not the tree's.

use std::{collections::BTreeSet, fmt::Write as _, path::Path};

use compatdb_core::Dxgi;

use crate::{
    baseline::{self, Baseline},
    header::{self, HeaderChange},
    outcome::{Outcome, Status, TestId},
};

/// The comparison of one suite's baselines on two trees.
#[derive(PartialEq, Eq, Debug)]
pub struct Comparison {
    pub exe: String,
    /// The tests both baselines have.
    pub both: usize,
    /// Of those, the tests that pass on both trees.
    pub pass_both: usize,
    /// The tests that pass on the first tree and not on the second, with
    /// the second tree's outcome, `None` for no line.
    pub first_only: Vec<(TestId, Option<Outcome>)>,
    /// The tests that pass on the second tree and not on the first, with
    /// the first tree's outcome.
    pub second_only: Vec<(TestId, Option<Outcome>)>,
    /// The tests only the first baseline has, and only the second.
    pub unpaired: (usize, usize),
    /// The tests that pass on both trees with another count of skips,
    /// with the count on the first tree and on the second: a pass that
    /// skipped more checked less.
    pub skips_differ: Vec<(TestId, u32, u32)>,
    /// How the second baseline's header differs from the first's in what
    /// both trees share: the Wine version and the components both name. A
    /// difference there makes the comparison one of two builds as well as
    /// of two trees.
    pub header: Vec<HeaderChange>,
}

/// Compare the baselines `first` and `second` of one suite.
#[must_use]
pub fn compare(first: &Baseline, second: &Baseline) -> Comparison {
    let ids: BTreeSet<&TestId> = first.entries.keys().chain(second.entries.keys()).collect();
    let passes = |outcome: Option<&Outcome>| outcome.is_some_and(|o| o.status == Status::Ok);
    let mut comparison = Comparison {
        exe: first.exe.clone(),
        both: 0,
        pass_both: 0,
        first_only: Vec::new(),
        second_only: Vec::new(),
        unpaired: (0, 0),
        skips_differ: Vec::new(),
        header: header::changes(&first.header, &second.header)
            .into_iter()
            .filter(|change| match change {
                HeaderChange::Wine { .. } => true,
                HeaderChange::Component { from, to, .. } => from.is_some() && to.is_some(),
            })
            .collect(),
    };
    for id in ids {
        let a = first.entries.get(id);
        let b = second.entries.get(id);
        match (a, b) {
            (Some(_), Some(_)) => comparison.both += 1,
            (Some(_), None) => comparison.unpaired.0 += 1,
            (None, _) => comparison.unpaired.1 += 1,
        }
        match (passes(a), passes(b)) {
            (true, true) => {
                comparison.pass_both += 1;
                if let (Some(a), Some(b)) = (a, b)
                    && a.skipped != b.skipped
                {
                    comparison
                        .skips_differ
                        .push((id.clone(), a.skipped, b.skipped));
                }
            }
            (true, false) => comparison.first_only.push((id.clone(), b.copied())),
            (false, true) => comparison.second_only.push((id.clone(), a.copied())),
            (false, false) => {}
        }
    }
    comparison
}

impl Comparison {
    /// The report of the comparison of the trees `first` and `second`: a
    /// warning per header difference, a line of counts, then each test that
    /// passes on one tree only, with the outcome on the other, and each
    /// that passes on both with other skips.
    #[must_use]
    pub fn text(&self, first: Dxgi, second: Dxgi) -> String {
        let mut text = String::new();
        for change in &self.header {
            let _ = writeln!(
                text,
                "{}: warning: other builds: {first} -> {second}: {change}",
                self.exe
            );
        }
        let _ = writeln!(
            text,
            "{}: {} tests on both trees, {} pass on both ({} with other skips), {} pass on \
             {first} only, {} on {second} only",
            self.exe,
            self.both,
            self.pass_both,
            self.skips_differ.len(),
            self.first_only.len(),
            self.second_only.len()
        );
        for (passing, other, list) in [
            (first, second, &self.first_only),
            (second, first, &self.second_only),
        ] {
            for (id, outcome) in list {
                let got = outcome.map_or_else(|| String::from("no line"), |o| o.to_string());
                let _ = writeln!(text, "  pass on {passing} only: {id}: {other} {got}");
            }
        }
        for (id, a, b) in &self.skips_differ {
            let _ = writeln!(
                text,
                "  pass on both, other skips: {id}: {first} skipped={a}, {second} skipped={b}"
            );
        }
        if self.unpaired != (0, 0) {
            let _ = writeln!(
                text,
                "  {} tests only in the {first} baseline, {} only in the {second} one",
                self.unpaired.0, self.unpaired.1
            );
        }
        text
    }
}

/// The report of `compare` over the baselines of the trees `first` and
/// `second` under `base`: each of `suites`, or without any, each suite with
/// a baseline on both trees, in the order of their names.
///
/// # Errors
///
/// Returns a message for the same tree twice, a suite without a baseline
/// on either tree, no suite with a baseline on both, a baseline that
/// cannot be read or does not parse, and one whose header names another
/// tree than that of its directory ([`Baseline::check_dxgi`]).
pub fn report(base: &Path, first: Dxgi, second: Dxgi, suites: &[String]) -> Result<String, String> {
    if first == second {
        return Err(format!("--dxgi names {first} twice"));
    }
    let dirs = [
        baseline::dxgi_dir(base, Some(first)),
        baseline::dxgi_dir(base, Some(second)),
    ];
    let names: Vec<String> = if suites.is_empty() {
        let [a, b] = &dirs;
        let on_first: BTreeSet<String> = baseline::load_dir(a)?
            .into_iter()
            .map(|baseline| baseline.exe)
            .collect();
        let on_both: Vec<String> = baseline::load_dir(b)?
            .into_iter()
            .map(|baseline| baseline.exe)
            .filter(|exe| on_first.contains(exe))
            .collect();
        if on_both.is_empty() {
            return Err(format!(
                "no suite has a baseline on both {first} ({}) and {second} ({})",
                a.display(),
                b.display()
            ));
        }
        on_both
    } else {
        suites.to_vec()
    };
    let mut text = String::new();
    for exe in &names {
        let [a, b] = [(&dirs[0], first), (&dirs[1], second)].map(|(dir, tree)| {
            let path = dir.join(format!("{exe}.txt"));
            let baseline = Baseline::load(&path, exe)?
                .ok_or_else(|| format!("no baseline {}: record it first", path.display()))?;
            baseline.check_dxgi(Some(tree), &path)?;
            Ok::<_, String>(baseline)
        });
        text.push_str(&compare(&a?, &b?).text(first, second));
    }
    Ok(text)
}

#[cfg(test)]
mod tests;
