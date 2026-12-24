use std::fs;

use super::*;
use crate::scratch::Scratch;

const DXMT: &str = "\
# wine: wine-11.21-37-g53def89293a
# component: dxmt=8c0b5f1aa
# component: fex=0123456789ab

[x86_64-windows d3d12]
test_a ok failed=0 sites=0 todo_succeeded=0 skipped=0
test_g ok failed=0 sites=0 todo_succeeded=0 skipped=1
test_b ok failed=0 sites=0 todo_succeeded=0 skipped=0
test_c fail failed=2 sites=1 todo_succeeded=0 skipped=0
test_d ok failed=0 sites=0 todo_succeeded=0 skipped=0
test_e crash failed=0 sites=0 todo_succeeded=0 skipped=0
";

const MULLION: &str = "\
# wine: wine-11.21-37-g53def89293a
# component: fex=0123456789ab
# component: mullion=5d6e7f8a9b

[x86_64-windows d3d12]
test_a ok failed=0 sites=0 todo_succeeded=0 skipped=0
test_b fail failed=3 sites=2 todo_succeeded=0 skipped=0
test_c ok failed=0 sites=0 todo_succeeded=0 skipped=0
test_f ok failed=0 sites=0 todo_succeeded=0 skipped=0
test_g ok failed=0 sites=0 todo_succeeded=0 skipped=4
";

/// `text` with the header line of a baseline of the dxmt-mullion tree.
fn on_mullion(text: &str) -> String {
    format!("# dxgi: dxmt-mullion\n{text}")
}

fn baseline(text: &str) -> Baseline {
    Baseline::parse(text, "d3d12", "d3d12.txt").unwrap()
}

fn id(key: &str) -> TestId {
    TestId {
        leg: crate::model::PeDir::X86_64,
        unit: String::from("d3d12"),
        key: crate::outcome::Key::Function(key.to_owned()),
    }
}

#[test]
fn a_test_passes_on_one_tree_only_when_the_other_has_no_pass() {
    let got = compare(&baseline(DXMT), &baseline(MULLION));
    let first: Vec<TestId> = got.first_only.iter().map(|(id, _)| id.clone()).collect();
    let second: Vec<TestId> = got.second_only.iter().map(|(id, _)| id.clone()).collect();
    assert_eq!(first, [id("test_b"), id("test_d")]);
    assert_eq!(second, [id("test_c"), id("test_f")]);
    assert_eq!(got.first_only[1].1, None);
    assert_eq!(got.both, 4);
    assert_eq!(got.pass_both, 2);
    assert_eq!(got.skips_differ, [(id("test_g"), 1, 4)]);
    assert_eq!(got.unpaired, (2, 1));
}

#[test]
fn only_what_both_headers_name_is_compared() {
    let same = compare(&baseline(DXMT), &baseline(MULLION));
    assert_eq!(same.header, []);
    let other = MULLION
        .replace("g53def89293a", "g99aa88bb77c")
        .replace("fex=0123456789ab", "fex=fedcba987654");
    let got: Vec<String> = compare(&baseline(DXMT), &baseline(&other))
        .header
        .iter()
        .map(ToString::to_string)
        .collect();
    assert_eq!(
        got,
        [
            "Wine wine-11.21-37-g53def89293a -> wine-11.21-37-g99aa88bb77c",
            "fex 0123456789ab -> fedcba987654",
        ]
    );
}

#[test]
fn the_report_names_each_test_with_the_other_tree_s_outcome() {
    let text =
        compare(&baseline(DXMT), &baseline(MULLION)).text(Dxgi::DxmtVkd3d, Dxgi::DxmtMullion);
    assert_eq!(
        text,
        "d3d12: 4 tests on both trees, 2 pass on both (1 with other skips), 2 pass on \
         dxmt-vkd3d only, 2 on dxmt-mullion only\n\
         \x20 pass on dxmt-vkd3d only: x86_64-windows d3d12/test_b: dxmt-mullion fail failed=3 \
         sites=2 todo_succeeded=0 skipped=0\n\
         \x20 pass on dxmt-vkd3d only: x86_64-windows d3d12/test_d: dxmt-mullion no line\n\
         \x20 pass on dxmt-mullion only: x86_64-windows d3d12/test_c: dxmt-vkd3d fail failed=2 \
         sites=1 todo_succeeded=0 skipped=0\n\
         \x20 pass on dxmt-mullion only: x86_64-windows d3d12/test_f: dxmt-vkd3d no line\n\
         \x20 pass on both, other skips: x86_64-windows d3d12/test_g: dxmt-vkd3d skipped=1, \
         dxmt-mullion skipped=4\n\
         \x20 2 tests only in the dxmt-vkd3d baseline, 1 only in the dxmt-mullion one\n"
    );
    let other = MULLION.replace("fex=0123456789ab", "fex=fedcba987654");
    let warned =
        compare(&baseline(DXMT), &baseline(&other)).text(Dxgi::DxmtVkd3d, Dxgi::DxmtMullion);
    assert!(
        warned.starts_with(
            "d3d12: warning: other builds: dxmt-vkd3d -> dxmt-mullion: fex 0123456789ab -> \
             fedcba987654\n"
        ),
        "{warned}"
    );
}

#[test]
fn the_report_reads_the_baselines_of_both_trees() {
    let dir = Scratch::new("compare", "report");
    fs::create_dir_all(dir.join("dxmt-mullion")).unwrap();
    fs::write(dir.join("d3d12.txt"), DXMT).unwrap();
    fs::write(dir.join("ddraw.txt"), DXMT.replace("d3d12]", "ddraw7]")).unwrap();
    fs::write(dir.join("dxmt-mullion/d3d12.txt"), on_mullion(MULLION)).unwrap();
    let all = report(&dir, Dxgi::DxmtVkd3d, Dxgi::DxmtMullion, &[]).unwrap();
    assert!(all.starts_with("d3d12: 4 tests on both trees"), "{all}");
    assert!(!all.contains("ddraw"), "{all}");
    let named = report(
        &dir,
        Dxgi::DxmtMullion,
        Dxgi::DxmtVkd3d,
        &[String::from("d3d12")],
    )
    .unwrap();
    assert!(
        named.contains("2 pass on dxmt-mullion only, 2 on dxmt-vkd3d only"),
        "{named}"
    );
    let missing = report(
        &dir,
        Dxgi::DxmtVkd3d,
        Dxgi::DxmtMullion,
        &[String::from("ddraw")],
    );
    assert!(
        missing
            .unwrap_err()
            .contains("dxmt-mullion/ddraw.txt: record it first")
    );
    let twice = report(&dir, Dxgi::DxmtVkd3d, Dxgi::DxmtVkd3d, &[]);
    assert!(twice.unwrap_err().contains("names dxmt-vkd3d twice"));
    let none = report(&dir, Dxgi::DxmtVkd3d, Dxgi::Wined3d, &[]);
    assert!(none.is_err());
}

/// A baseline whose header names another tree than its directory's is an
/// error, as it is for `run`.
#[test]
fn the_report_refuses_a_baseline_of_another_tree() {
    let dir = Scratch::new("compare", "other-tree");
    fs::create_dir_all(dir.join("dxmt-mullion")).unwrap();
    fs::write(dir.join("d3d12.txt"), DXMT).unwrap();
    fs::write(dir.join("dxmt-mullion/d3d12.txt"), DXMT).unwrap();
    let error = report(&dir, Dxgi::DxmtVkd3d, Dxgi::DxmtMullion, &[]).unwrap_err();
    assert!(
        error.contains("dxmt-mullion/d3d12.txt: a baseline of the default tree"),
        "{error}"
    );
    fs::write(dir.join("d3d12.txt"), on_mullion(MULLION)).unwrap();
    fs::write(dir.join("dxmt-mullion/d3d12.txt"), on_mullion(MULLION)).unwrap();
    let error = report(
        &dir,
        Dxgi::DxmtMullion,
        Dxgi::DxmtVkd3d,
        &[String::from("d3d12")],
    )
    .unwrap_err();
    assert!(
        error.contains("d3d12.txt: a baseline of dxgi=dxmt-mullion, not of the default tree"),
        "{error}"
    );
}
