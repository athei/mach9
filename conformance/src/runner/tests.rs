use compatdb_core::{Dxgi, OpenGl};

use super::*;
use crate::{model::MULLION, scratch::Scratch};

const PASS: &str = include_str!("../../tests/fixtures/output/pass.txt");

fn config() -> Config {
    Config::builtin().unwrap()
}

fn suites(names: &[&str]) -> Vec<String> {
    names.iter().map(|name| (*name).to_owned()).collect()
}

fn function(name: &str) -> Key {
    Key::Function(name.to_owned())
}

/// A config with an exe `both` built for the two x86 legs and an exe `old`
/// built for i386 only, which no exe of the built-in config is.
fn one_leg_config() -> Config {
    Config::parse(
        "[[exe]]\nname = \"both\"\ndir = \"dlls/both/tests\"\n\n[[exe.unit]]\nname = \"both\"\n\n\
         [[exe]]\nname = \"old\"\ndir = \"dlls/old/tests\"\npe_dirs = [\"i386-windows\"]\n\n\
         [[exe.unit]]\nname = \"old\"\n",
    )
    .unwrap()
}

#[test]
fn a_plan_takes_every_leg_an_exe_is_built_for() {
    let config = one_leg_config();
    let plans = plan(&config, &suites(&["both", "old"]), None, None).unwrap();
    let got: Vec<(&str, Vec<PeDir>, bool)> = plans
        .iter()
        .map(|plan| {
            (
                plan.exe.name.as_str(),
                plan.legs.clone(),
                matches!(plan.scope, Scope::All),
            )
        })
        .collect();
    assert_eq!(
        got,
        [
            ("both", vec![PeDir::I386, PeDir::X86_64], true),
            ("old", vec![PeDir::I386], true),
        ]
    );
    assert_eq!(
        plans[0].scope_text(),
        "legs=i386-windows,x86_64-windows only=all"
    );
}

#[test]
fn a_leg_narrows_the_scope_unless_it_is_the_only_one() {
    let config = one_leg_config();
    let plans = plan(&config, &suites(&["all"]), Some(PeDir::X86_64), None).unwrap();
    assert!(plans.iter().all(|plan| plan.exe.name != "old"));
    assert!(plans.iter().all(|plan| plan.legs == [PeDir::X86_64]));
    assert!(matches!(plans[0].scope, Scope::Leg(PeDir::X86_64)));
    let old = plan(&config, &suites(&["old"]), Some(PeDir::I386), None).unwrap();
    assert!(matches!(old[0].scope, Scope::All));
    let all = plan(&config, &suites(&["all", "both"]), None, None).unwrap();
    assert_eq!(all.len(), config.exes.len());
}

/// Whether each test process of a sequence, given by whether its executable
/// has `fresh_prefix`, gets a fresh prefix first, from a session that just
/// started.
fn renewals(fresh_prefix: &[bool]) -> Vec<bool> {
    let mut prefix = PrefixUse::Unused;
    fresh_prefix
        .iter()
        .map(|&fresh| {
            let renew = prefix.needs_fresh(fresh);
            prefix = PrefixUse::after(fresh);
            renew
        })
        .collect()
}

#[test]
fn a_test_that_changes_the_prefix_runs_in_a_fresh_one_and_so_does_the_next() {
    assert_eq!(
        renewals(&[false, false, true, true, false, false]),
        [false, false, true, true, true, false]
    );
    assert_eq!(renewals(&[true, true]), [false, true]);
    assert_eq!(renewals(&[false, false]), [false, false]);
}

#[test]
fn only_user32_and_mullion_change_the_prefix() {
    let config = config();
    let fresh: Vec<&str> = config
        .exes
        .iter()
        .filter(|exe| exe.fresh_prefix)
        .map(|exe| exe.name.as_str())
        .collect();
    assert_eq!(fresh, ["user32", MULLION]);
}

/// Every key `wine-tests.toml` marks `needs_activation` has a baseline line
/// on each leg, so a name no test function has is found here.
#[test]
fn the_marked_keys_need_the_activation_and_their_listing_does_not() {
    let config = config();
    let mut marked = 0;
    for exe in &config.exes {
        let path = baseline_path(&baseline::dir(), &exe.name);
        for unit in &exe.units {
            for name in &unit.needs_activation {
                marked += 1;
                let (selection, key) = if name == "*" {
                    (Select::Whole, Key::Whole)
                } else {
                    (Select::Key(name), function(name))
                };
                assert!(needs_activation(exe, &unit.name, selection));
                assert!(!needs_activation(exe, &unit.name, Select::List));
                let recorded = Baseline::load(&path, &exe.name).unwrap().unwrap();
                for &leg in &exe.pe_dirs {
                    let id = TestId {
                        leg,
                        unit: unit.name.clone(),
                        key: key.clone(),
                    };
                    assert!(recorded.entries.contains_key(&id), "{} {id}", exe.name);
                }
            }
        }
    }
    assert!(marked > 0);
    let d3d11 = config.exes.iter().find(|exe| exe.name == "d3d11").unwrap();
    assert!(!needs_activation(
        d3d11,
        "d3d11",
        Select::Key("test_create_device")
    ));
}

/// The executable whose controller check a selection runs before it starts.
fn controller_check(config: &Config, names: &[&str], only: Option<&str>) -> Option<String> {
    let plans = plan(config, &suites(names), None, only).unwrap();
    needs_no_controller(&plans).map(|exe| exe.name.clone())
}

#[test]
fn only_a_selection_with_dinput_checks_for_controllers() {
    let config = config();
    let flagged: Vec<&str> = config
        .exes
        .iter()
        .filter(|exe| exe.no_game_controller)
        .map(|exe| exe.name.as_str())
        .collect();
    assert_eq!(flagged, ["dinput"]);
    assert_eq!(
        controller_check(&config, &["ddraw", "d3d11", "user32"], None),
        None
    );
    assert_eq!(
        controller_check(&config, &["d3d11", "dinput"], None).as_deref(),
        Some("dinput")
    );
    assert_eq!(
        controller_check(&config, &["all"], None).as_deref(),
        Some("dinput")
    );
    assert_eq!(
        controller_check(&config, &["dinput"], Some("device8/*")).as_deref(),
        Some("dinput")
    );
    let x86 = plan(&config, &suites(&["all"]), Some(PeDir::X86_64), None).unwrap();
    assert_eq!(
        needs_no_controller(&x86).map(|exe| exe.name.as_str()),
        Some("dinput")
    );
}

#[test]
fn only_dinput_and_ws2_32_have_an_aarch64_leg() {
    let config = config();
    let plans = plan(&config, &suites(&["all"]), Some(PeDir::Aarch64), None).unwrap();
    let names: Vec<&str> = plans.iter().map(|plan| plan.exe.name.as_str()).collect();
    assert_eq!(names, ["dinput", "ws2_32"]);
    assert!(matches!(plans[0].scope, Scope::Leg(PeDir::Aarch64)));
    let dinput = plan(&config, &suites(&["dinput"]), None, None).unwrap();
    assert_eq!(dinput[0].legs, [PeDir::I386, PeDir::X86_64, PeDir::Aarch64]);
}

#[test]
fn only_selects_keys_of_one_exe_on_each_leg() {
    let config = config();
    let plans = plan(
        &config,
        &suites(&["d3d11"]),
        None,
        Some("d3d11/test_create_device,d3d11/test_device_interfaces"),
    )
    .unwrap();
    let Scope::Tests(ids) = &plans[0].scope else {
        panic!("not a scope of tests");
    };
    assert_eq!(ids.len(), 4);
    assert!(ids.contains(&TestId {
        leg: PeDir::I386,
        unit: String::from("d3d11"),
        key: function("test_create_device"),
    }));
    assert_eq!(
        plans[0].scope_text(),
        "legs=i386-windows,x86_64-windows only=d3d11/test_create_device,d3d11/test_device_interfaces"
    );
    let ddraw = plan(&config, &suites(&["ddraw"]), None, Some("d3d/*")).unwrap();
    assert!(ddraw[0].runs_unit("d3d"));
    assert!(!ddraw[0].runs_unit("ddraw7"));
}

#[test]
fn only_runs_a_unit_s_keys_in_listing_order() {
    let config = config();
    let d3d12 = config.exes.iter().find(|exe| exe.name == "d3d12").unwrap();
    let only = parse_only(
        "d3d12/test_ordinals,d3d12/test_create_device,d3d12/test_interfaces",
        d3d12,
    )
    .unwrap();
    let listed = suites(&[
        "test_interfaces",
        "test_create_device",
        "test_draw",
        "test_ordinals",
    ]);
    assert_eq!(
        select_listed(&listed, &only, "d3d12").unwrap(),
        [
            function("test_interfaces"),
            function("test_create_device"),
            function("test_ordinals"),
        ]
    );
}

#[test]
fn only_takes_no_key_of_another_unit() {
    let only = BTreeSet::from([
        (String::from("ddraw7"), function("test_coop_level")),
        (String::from("ddraw4"), function("test_surface")),
        (String::from("ddraw4"), function("test_clipper")),
    ]);
    let listed = suites(&["test_surface", "test_coop_level", "test_clipper"]);
    assert_eq!(
        select_listed(&listed, &only, "ddraw4").unwrap(),
        [function("test_surface"), function("test_clipper")]
    );
}

#[test]
fn only_with_a_key_the_listing_lacks_is_an_error() {
    let only = BTreeSet::from([
        (String::from("d3d12"), function("test_gone")),
        (String::from("d3d12"), function("test_ordinals")),
    ]);
    let listed = suites(&["test_ordinals", "test_interfaces"]);
    assert_eq!(
        select_listed(&listed, &only, "d3d12"),
        Err(&function("test_gone"))
    );
}

#[test]
fn bad_selections_are_errors() {
    let config = config();
    for (names, leg, only, expected) in [
        (&[][..], None, None, "no suite given"),
        (
            &["d3d13"][..],
            None,
            None,
            "unknown suite \"d3d13\"; the suites are ddraw",
        ),
        (
            &["d3d11", "dxgi"][..],
            None,
            Some("d3d11/test_a"),
            "--only needs exactly one suite",
        ),
        (
            &["all"][..],
            None,
            Some("d3d11/test_a"),
            "--only needs exactly one suite",
        ),
        (
            &["d3d12"][..],
            None,
            Some("test_ordinals"),
            "is not <unit>/<key>",
        ),
        (
            &["d3d12"][..],
            None,
            Some("d3d12/test_a,"),
            "\"\" is not <unit>/<key>",
        ),
        (
            &["d3d12"][..],
            None,
            Some("d3d11/test_a"),
            "d3d12 has no unit \"d3d11\"",
        ),
        (
            &["d3d12"][..],
            None,
            Some("d3d12/test a"),
            "\"test a\" is not a key",
        ),
        (
            &["d3d12"][..],
            None,
            Some("d3d12/*"),
            "d3d12 has keys of its own",
        ),
        (
            &["ddraw"][..],
            None,
            Some("d3d/test_a"),
            "select it as d3d/*",
        ),
    ] {
        let error = plan(&config, &suites(names), leg, only)
            .err()
            .unwrap_or_default();
        assert!(error.contains(expected), "{names:?} {only:?}: {error}");
    }
    let error = plan(
        &one_leg_config(),
        &suites(&["old"]),
        Some(PeDir::X86_64),
        None,
    )
    .err()
    .unwrap_or_default();
    assert!(
        error.contains("old is not built for x86_64-windows"),
        "{error}"
    );
}

fn expect(dxgi: Option<Dxgi>, opengl: Option<OpenGl>, wined3d: Option<Wined3d>) -> Expect {
    Expect {
        dxgi,
        opengl,
        wined3d,
    }
}

/// The pass fixture's d3d11 process has DXMT, Mesa's EGL and an unset
/// wined3d renderer, which is GL.
#[test]
fn the_expected_implementations_are_checked() {
    let exe = "d3d11_test.exe";
    check_expect(&expect(None, None, None), PASS, exe).unwrap();
    check_expect(
        &expect(Some(Dxgi::DxmtVkd3d), Some(OpenGl::Egl), Some(Wined3d::Gl)),
        PASS,
        exe,
    )
    .unwrap();
    for (expected, error) in [
        (
            expect(Some(Dxgi::Wined3d), None, None),
            "d3d11_test.exe runs with dxgi = dxmt-vkd3d, not wined3d",
        ),
        (
            expect(None, Some(OpenGl::Cgl), None),
            "d3d11_test.exe runs with opengl = egl, not cgl",
        ),
        (
            expect(None, None, Some(Wined3d::Vulkan)),
            "d3d11_test.exe runs with wined3d = gl, not vulkan",
        ),
    ] {
        assert_eq!(
            check_expect(&expected, PASS, exe).err().unwrap_or_default(),
            error
        );
    }
    let error = check_expect(
        &expect(Some(Dxgi::DxmtVkd3d), None, None),
        PASS,
        "d3d12_test.exe",
    )
    .err()
    .unwrap_or_default();
    assert_eq!(
        error,
        "cannot tell the dxgi of d3d12_test.exe: no compatdb block for the process"
    );
    let vulkan = PASS.replace(
        "wined3d = unset (upstream:",
        "wined3d = vulkan, WINE_COMPATDB line 1 (was",
    );
    let error = check_expect(&expect(None, None, Some(Wined3d::Gl)), &vulkan, exe)
        .err()
        .unwrap_or_default();
    assert_eq!(error, "d3d11_test.exe runs with wined3d = vulkan, not gl");
}

/// Every test process has to run with the built-in `emulate_modeset`,
/// whatever its `expect` asks for; a missing hook or line fails the check.
#[test]
fn every_test_process_has_emulate_modeset_on() {
    let exe = "d3d11_test.exe";
    let none = expect(None, None, None);
    check_expect(&none, PASS, exe).unwrap();
    let with = |line: &str| {
        PASS.replace(
            "compatdb:   emulate_modeset = true, built-in",
            &format!("compatdb:   {line}"),
        )
    };
    for (line, error) in [
        (
            "emulate_modeset = false, WINE_COMPATDB line 1",
            "d3d11_test.exe runs with emulate_modeset = false, not true",
        ),
        (
            "emulate_modeset = unset (upstream: the registry's EmulateModeset, otherwise off: a \
             mode change switches the display), reset by WINE_COMPATDB line 1",
            "d3d11_test.exe runs with emulate_modeset = unset, not true",
        ),
        (
            "emulate_modeset = true, built-in: ntdll lacks set_compat_emulate_modeset, ignored",
            "cannot tell the emulate_modeset of d3d11_test.exe: ",
        ),
    ] {
        let got = check_expect(&none, &with(line), exe)
            .err()
            .unwrap_or_default();
        assert!(got.starts_with(error), "{line}: {got}");
    }
    let without = PASS.replace("compatdb:   emulate_modeset = true, built-in\n", "");
    assert_eq!(
        check_expect(&none, &without, exe).err().unwrap_or_default(),
        "cannot tell the emulate_modeset of d3d11_test.exe: a process of it has no compatdb \
         line for the setting"
    );
}

#[test]
fn exit_codes_follow_the_conclusion() {
    for (conclusion, code, line) in [
        (Conclusion::Run(Verdict::Match), 0, "conformance: match"),
        (
            Conclusion::Run(Verdict::Stale),
            1,
            "conformance: stale baseline",
        ),
        (
            Conclusion::Run(Verdict::Unstable),
            1,
            "conformance: unstable keys",
        ),
        (
            Conclusion::Run(Verdict::Regression),
            1,
            "conformance: regression",
        ),
        (
            Conclusion::Record { unstable: 0 },
            0,
            "conformance: recorded a stable baseline",
        ),
        (
            Conclusion::Record { unstable: 2 },
            1,
            "conformance: unstable keys: 2 were written",
        ),
    ] {
        assert_eq!(conclusion.exit_code(), code, "{conclusion:?}");
        assert!(conclusion.last_line().starts_with(line), "{conclusion:?}");
    }
    assert_eq!(Failure::Setup(String::from("x")).exit_code(), 2);
    assert_eq!(Failure::Interrupted.exit_code(), 130);
}

const fn outcome(status: Status, failed: u32) -> Outcome {
    Outcome {
        status,
        failed,
        sites: failed,
        todo_succeeded: 0,
        skipped: 0,
        unexplained: 0,
    }
}

const OK: Outcome = outcome(Status::Ok, 0);
const FAIL: Outcome = outcome(Status::Fail, 2);
const WORSE: Outcome = outcome(Status::Fail, 4);

/// The ids of three invocations, in the order they started.
const RUN_A: &str = "20261126-010000";
const RUN_B: &str = "20261126-010500";
const RUN_C: &str = "20261126-011000";

fn ran(outcome: Outcome, run: &str) -> Ran {
    Ran {
        outcome,
        run: run.to_owned(),
    }
}

fn id(leg: PeDir, key: &str) -> TestId {
    TestId {
        leg,
        unit: String::from("d3d12"),
        key: function(key),
    }
}

fn header() -> Header {
    Header::parse("wine-11.21", "dxmt=8c0b5f1\n").unwrap()
}

fn baseline(entries: &[(&TestId, Outcome)]) -> Baseline {
    Baseline {
        exe: String::from("d3d12"),
        dxgi: None,
        header: header(),
        entries: map(entries),
    }
}

fn map(entries: &[(&TestId, Outcome)]) -> BTreeMap<TestId, Outcome> {
    entries
        .iter()
        .map(|(id, outcome)| ((*id).clone(), *outcome))
        .collect()
}

fn triage(text: &str) -> Triage {
    Triage::parse(text, "triage.txt").unwrap()
}

fn decide(
    old: &Baseline,
    first: &[(&TestId, Outcome)],
    second: &[(&TestId, Outcome)],
    triage_text: &str,
) -> RunDecision {
    decide_run(
        "d3d12",
        old,
        &header(),
        map(first),
        &map(second),
        &Scope::All,
        &triage(triage_text),
    )
}

/// `run` runs again what gates and the run listed: a regression and a
/// stale key, not a match, a flaky change, a new key or a dropped key.
#[test]
fn run_runs_again_the_listed_keys_whose_change_gates() {
    let [worse, better, same, flaky, new, dropped] =
        ["test_a", "test_b", "test_c", "test_d", "test_e", "test_f"]
            .map(|key| id(PeDir::I386, key));
    let old = baseline(&[
        (&worse, OK),
        (&better, FAIL),
        (&same, OK),
        (&flaky, OK),
        (&dropped, OK),
    ]);
    let first = map(&[
        (&worse, FAIL),
        (&better, OK),
        (&same, OK),
        (&flaky, FAIL),
        (&new, OK),
    ]);
    let report = diff::diff(
        "d3d12",
        Some(&old),
        &header(),
        &first,
        &Scope::All,
        &triage("d3d12/d3d12/test_d flaky\n"),
    );
    assert_eq!(run_again(&report), [(worse, OK), (better, FAIL)]);
}

/// `run` runs its second runs in the order the first pass ran the keys,
/// not in name order.
#[test]
fn run_runs_the_keys_again_in_the_first_pass_s_order() {
    let [a, b, c] = ["test_a", "test_b", "test_c"].map(|key| id(PeDir::X86_64, key));
    let i386 = id(PeDir::I386, "test_c");
    let old = baseline(&[(&a, OK), (&b, OK), (&c, OK), (&i386, OK)]);
    let first = map(&[(&a, FAIL), (&b, OK), (&c, FAIL), (&i386, FAIL)]);
    let report = diff::diff(
        "d3d12",
        Some(&old),
        &header(),
        &first,
        &Scope::All,
        &triage(""),
    );
    let order = [i386.clone(), c.clone(), b, a.clone()];
    assert_eq!(run_again_in_order(&report, &order), [i386, c, a]);
}

/// `record` runs its second runs in the order the first pass ran the keys,
/// not in name order; a key the order lacks comes last.
#[test]
fn record_runs_the_keys_again_in_the_first_pass_s_order() {
    let [a, b, c, d] = ["test_a", "test_b", "test_c", "test_d"].map(|key| id(PeDir::I386, key));
    let old = baseline(&[(&a, OK), (&b, OK), (&c, OK), (&d, OK)]);
    let first = map(&[(&a, FAIL), (&b, FAIL), (&c, OK), (&d, FAIL)]);
    let order = [d.clone(), c, a.clone()];
    assert_eq!(to_confirm_in_order(Some(&old), &first, &order), [d, a, b]);
}

/// A key whose second run gives the baseline's outcome is unstable and no
/// regression; one whose second run gives its first outcome again stays a
/// regression.
#[test]
fn run_takes_a_second_run_at_the_baseline_s_outcome_as_unstable() {
    let a = id(PeDir::I386, "test_a");
    let b = id(PeDir::X86_64, "test_a");
    let old = baseline(&[(&a, OK), (&b, OK)]);

    let decided = decide(&old, &[(&a, FAIL), (&b, OK)], &[(&a, OK)], "");
    assert_eq!(decided.unstable, [(a.clone(), FAIL)]);
    assert_eq!(decided.verdict, Verdict::Unstable);
    assert_eq!(decided.report.changes.len(), 0);
    assert_eq!(Conclusion::Run(decided.verdict).exit_code(), 1);

    let decided = decide(&old, &[(&a, FAIL), (&b, OK)], &[(&a, FAIL)], "");
    assert_eq!(decided.unstable, []);
    assert_eq!(decided.verdict, Verdict::Regression);

    let decided = decide(&old, &[(&a, FAIL), (&b, OK)], &[(&a, WORSE)], "");
    assert_eq!(decided.unstable, []);
    assert_eq!(decided.verdict, Verdict::Regression);
    assert_eq!(decided.report.changes[0].run, Some(FAIL));

    let decided = decide(&old, &[(&a, OK), (&b, OK)], &[(&a, FAIL)], "");
    assert_eq!(decided.verdict, Verdict::Match);
    assert_eq!(Conclusion::Run(decided.verdict).exit_code(), 0);
}

/// Without a second outcome, as when the second run of a stale key is
/// still missing, the first stands; a stale key that comes back to the
/// baseline is unstable, and a regression elsewhere still decides.
#[test]
fn run_combines_unstable_and_other_changes() {
    let a = id(PeDir::I386, "test_a");
    let b = id(PeDir::I386, "test_b");
    let old = baseline(&[(&a, FAIL), (&b, OK)]);
    let decided = decide(&old, &[(&a, OK), (&b, OK)], &[], "");
    assert_eq!(decided.verdict, Verdict::Stale);
    let decided = decide(&old, &[(&a, OK), (&b, FAIL)], &[(&a, FAIL), (&b, FAIL)], "");
    assert_eq!(decided.unstable, [(a, OK)]);
    assert_eq!(decided.verdict, Verdict::Regression);
}

/// A state directory with a resume file holding one record, a baselines
/// directory with an old `d3d12.txt`, and a pending record of a new one.
struct Finish {
    dir: Scratch,
    state: State,
    baselines: PathBuf,
    pending: Pending,
    resume_file: PathBuf,
}

impl Finish {
    fn new(name: &str) -> Self {
        let dir = Scratch::new("finalize", name);
        let state = State::claim(&dir.join("state")).unwrap();
        let baselines = dir.join("baselines");
        fs::create_dir_all(&baselines).unwrap();
        let a = id(PeDir::I386, "test_a");
        let old = baseline(&[(&a, OK)]);
        fs::write(baselines.join("d3d12.txt"), old.to_text()).unwrap();
        let first = map(&[(&a, FAIL)]);
        let merge = decide_record(
            "d3d12",
            Some(&old),
            &header(),
            &first,
            &BTreeMap::new(),
            &Scope::All,
        )
        .unwrap();
        let pending = Pending {
            exe: String::from("d3d12"),
            legs: vec![PeDir::I386],
            all: true,
            path: baselines.join("d3d12.txt"),
            raw: state.baseline_raw("d3d12"),
            merge,
            runs: BTreeMap::from([(a, vec![String::from(RUN_A)])]),
        };
        let resume_file = state.resume().join("record-d3d12-i386-windows.txt");
        Self {
            dir,
            state,
            baselines,
            pending,
            resume_file,
        }
    }

    /// Open the resume file and append the first-pass record.
    fn resume(&self) -> Resume {
        let identity = Identity {
            mode: Mode::Record,
            exe: String::from("d3d12"),
            leg: PeDir::I386,
            digest: String::from("fnv1a64:0:0"),
            scope: String::from("legs=i386-windows only=all"),
            header: header(),
        };
        let mut opened = Resume::open(&self.state.resume(), &identity).unwrap();
        append(
            &mut opened.resume,
            Pass::First,
            "d3d12",
            &function("test_a"),
            &ran(FAIL, RUN_A),
        )
        .unwrap();
        opened.resume
    }

    fn baseline_text(&self) -> String {
        fs::read_to_string(self.baselines.join("d3d12.txt")).unwrap()
    }
}

/// A `baseline-raw/<exe>` that is a symbolic link fails the end of a
/// record before anything is discarded: the old baseline and the resume
/// file stay, and no temporary baseline is left.
#[test]
fn a_failing_end_of_a_record_keeps_the_old_baseline_and_the_resume_file() {
    let finish = Finish::new("fails");
    let old = finish.baseline_text();
    let resume = finish.resume();
    let target = finish.dir.join("elsewhere");
    fs::create_dir_all(&target).unwrap();
    fs::create_dir_all(finish.state.dir.join("baseline-raw")).unwrap();
    std::os::unix::fs::symlink(&target, finish.state.baseline_raw("d3d12")).unwrap();
    let run_dir = finish.state.runs().join(RUN_A);
    let result = finalize(
        &finish.state,
        &run_dir,
        std::slice::from_ref(&finish.pending),
        vec![resume],
    );
    let Err(Failure::Setup(message)) = result else {
        panic!("the end of the record did not fail");
    };
    assert!(message.contains("is a symbolic link"), "{message}");
    assert_eq!(finish.baseline_text(), old);
    assert!(!finish.baselines.join("d3d12.txt.new").exists());
    assert!(finish.resume_file.is_file());
}

/// Without a failure the new baseline is in place, the raw logs are
/// copied and the resume file is gone.
#[test]
fn the_end_of_a_record_writes_the_baseline_and_then_removes_the_resume_file() {
    let finish = Finish::new("writes");
    let resume = finish.resume();
    let run_dir = finish.state.runs().join(RUN_A);
    let log = run_dir.join("i386-windows/d3d12/d3d12/test_a.log");
    fs::create_dir_all(log.parent().unwrap()).unwrap();
    fs::write(&log, "a log\n").unwrap();
    finalize(
        &finish.state,
        &run_dir,
        std::slice::from_ref(&finish.pending),
        vec![resume],
    )
    .unwrap();
    assert_eq!(
        finish.baseline_text(),
        finish.pending.merge.baseline.to_text()
    );
    let copied = finish
        .state
        .baseline_raw("d3d12")
        .join("i386-windows/d3d12/test_a.log");
    assert_eq!(fs::read_to_string(copied).unwrap(), "a log\n");
    assert!(!finish.resume_file.exists());
}

/// The records of an interrupted leg split by pass: a second-pass record
/// is no first outcome, and a later record of a pass replaces an earlier.
#[test]
fn resume_records_split_by_pass() {
    let record = |pass, key: &str, outcome, run: &str| Record {
        pass,
        run: run.to_owned(),
        unit: String::from("d3d12"),
        key: function(key),
        outcome,
    };
    let (first, confirm) = split_records(vec![
        record(Pass::First, "test_a", FAIL, RUN_A),
        record(Pass::Confirm, "test_a", OK, RUN_A),
        record(Pass::First, "test_b", OK, RUN_A),
        record(Pass::Confirm, "test_c", FAIL, RUN_B),
        record(Pass::First, "test_b", WORSE, RUN_B),
    ]);
    let slot = |key: &str| (String::from("d3d12"), function(key));
    assert_eq!(
        first,
        BTreeMap::from([
            (slot("test_a"), ran(FAIL, RUN_A)),
            (slot("test_b"), ran(WORSE, RUN_B))
        ])
    );
    assert_eq!(
        confirm,
        BTreeMap::from([
            (slot("test_a"), ran(OK, RUN_A)),
            (slot("test_c"), ran(FAIL, RUN_B))
        ])
    );
}

/// `record` decides from the same old baseline whether the second pass
/// came from this invocation or from the resume file of an interrupted
/// one, and a stray second outcome of a key it does not confirm changes
/// nothing.
#[test]
fn record_decides_the_same_with_resumed_passes() {
    let a = id(PeDir::I386, "test_a");
    let b = id(PeDir::I386, "test_b");
    let c = id(PeDir::I386, "test_c");
    let old = baseline(&[(&a, OK), (&b, OK)]);
    let first = map(&[(&a, FAIL), (&b, OK), (&c, OK)]);
    let fresh = decide_record(
        "d3d12",
        Some(&old),
        &header(),
        &first,
        &map(&[(&a, WORSE), (&c, OK)]),
        &Scope::All,
    )
    .unwrap();
    assert_eq!(fresh.unstable, [(a, WORSE)]);
    assert_eq!(fresh.baseline.entries[&c], OK);

    let record = |pass, key: &str, outcome| Record {
        pass,
        run: String::from(RUN_A),
        unit: String::from("d3d12"),
        key: function(key),
        outcome,
    };
    let records = vec![
        record(Pass::First, "test_a", FAIL),
        record(Pass::Confirm, "test_a", WORSE),
        record(Pass::Confirm, "test_b", FAIL),
    ];
    let (_, confirm) = split_records(records);
    let mut second: BTreeMap<TestId, Outcome> = confirm
        .into_iter()
        .map(|((unit, key), ran)| {
            (
                TestId {
                    leg: PeDir::I386,
                    unit,
                    key,
                },
                ran.outcome,
            )
        })
        .collect();
    second.insert(c, OK);
    let resumed =
        decide_record("d3d12", Some(&old), &header(), &first, &second, &Scope::All).unwrap();
    assert_eq!(resumed.baseline, fresh.baseline);
    assert_eq!(resumed.unstable, fresh.unstable);
    assert_eq!(resumed.baseline.entries[&b], OK);
    assert_eq!(Conclusion::Record { unstable: 1 }.exit_code(), 1);
}

#[test]
fn only_run_takes_debug_channels() {
    assert_eq!(check_winedebug(Mode::Run, None), Ok(()));
    assert_eq!(check_winedebug(Mode::Record, None), Ok(()));
    assert_eq!(check_winedebug(Mode::Run, Some("+win,+event")), Ok(()));
    assert_eq!(
        check_winedebug(Mode::Record, Some("+win,+event")),
        Err(String::from(
            "record takes no --winedebug: a baseline is the result of the tests under the \
             default WINEDEBUG"
        ))
    );
    assert_eq!(
        check_winedebug(Mode::Run, Some("")),
        Err(String::from("--winedebug names no channel"))
    );
}

#[test]
fn a_traced_scope_differs_from_the_untraced_one() {
    let config = one_leg_config();
    let plans = plan(&config, &suites(&["old"]), None, None).unwrap();
    let scope = plans[0].scope_text();
    assert_eq!(traced_scope(scope.clone(), None), scope);
    assert_eq!(
        traced_scope(scope, Some("+win,+event")),
        "legs=i386-windows only=all winedebug=+win,+event"
    );
}

#[test]
fn a_scope_that_runs_skipped_keys_differs_from_one_that_skips_them() {
    let scope =
        |stalled, slow| skipped_scope(String::from("legs=x only=all"), AlsoRun { stalled, slow });
    assert_eq!(scope(false, false), "legs=x only=all");
    assert_eq!(scope(true, false), "legs=x only=all stalled");
    assert_eq!(scope(false, true), "legs=x only=all slow");
    assert_eq!(scope(true, true), "legs=x only=all stalled slow");
}

#[test]
fn a_scope_under_shader_validation_differs_from_one_without() {
    let scope = |shaders| shader_scope(String::from("legs=x only=all"), shaders);
    assert_eq!(scope(None), "legs=x only=all");
    assert_eq!(
        scope(Some(ShaderValidation::Full)),
        "legs=x only=all shader-validation=full"
    );
    assert_eq!(
        scope(Some(ShaderValidation::NoGlobalMemory)),
        "legs=x only=all shader-validation=no-global-memory"
    );
}

/// `--shader-validation` runs the mullion suite, alone or among others; a
/// record and a run without that suite refuse it.
#[test]
fn shader_validation_is_for_runs_of_the_mullion_suite() {
    let config = config();
    let check = |mode, shaders, names: &[&str]| {
        let plans = plan_on(&config, &suites(names), None, None, Some(Dxgi::DxmtMullion)).unwrap();
        check_shader_validation(mode, shaders, &plans)
    };
    for shaders in [ShaderValidation::Full, ShaderValidation::NoGlobalMemory] {
        assert_eq!(check(Mode::Run, Some(shaders), &[MULLION]), Ok(()));
        assert_eq!(check(Mode::Run, Some(shaders), &["all"]), Ok(()));
        let error = check(Mode::Record, Some(shaders), &[MULLION]).unwrap_err();
        assert!(error.contains("a baseline is the result"), "{error}");
        let error = check(Mode::Run, Some(shaders), &["d3d12"]).unwrap_err();
        assert!(error.contains("for the mullion suite"), "{error}");
    }
    assert_eq!(check(Mode::Record, None, &[MULLION]), Ok(()));
    assert_eq!(check(Mode::Run, None, &["d3d12"]), Ok(()));
}

/// The key `key` of the unit `unit` of `one_leg_config`'s `both` on `leg`.
fn both_id(leg: PeDir, unit: &str, key: Key) -> TestId {
    TestId {
        leg,
        unit: unit.to_owned(),
        key,
    }
}

const STALL: Outcome = outcome(Status::Stall, 5);

/// A baseline of `both` whose `test_a` stalls on both legs, whose `test_b`
/// passes, and whose whole unit `other` stalls.
fn stalled_baseline() -> Baseline {
    let entries = [
        (both_id(PeDir::I386, "both", function("test_a")), STALL),
        (both_id(PeDir::I386, "both", function("test_b")), OK),
        (both_id(PeDir::X86_64, "both", function("test_a")), STALL),
        (both_id(PeDir::X86_64, "other", Key::Whole), STALL),
    ];
    Baseline {
        exe: String::from("both"),
        dxgi: None,
        header: header(),
        entries: entries.into_iter().collect(),
    }
}

/// What [`skipped_keys`] takes from `old` for `plan`, with the triage text
/// `notes`.
fn skipped(
    old: &Baseline,
    plan: &Plan<'_>,
    stalled: bool,
    slow: bool,
    notes: &str,
) -> Vec<(TestId, Skip, Outcome)> {
    let also = AlsoRun { stalled, slow };
    skipped_keys(Some(old), plan, None, also, &triage(notes))
        .into_iter()
        .map(|(id, (skip, outcome))| (id, skip, outcome))
        .collect()
}

/// A passing key, a stalled key, a new key and a whole unit, each marked
/// slow.
const SLOW: &str = "\
both/both/test_a slow
both/both/test_b slow
both/both/test_new slow
both/other/* slow
";

/// A key the triage marks `slow` is taken from the baseline whatever its
/// status, until `--slow` runs it; `--stalled` does not. A key without a
/// baseline line and a whole unit run.
#[test]
fn a_first_pass_skips_the_function_keys_the_triage_marks_slow() {
    let config = one_leg_config();
    let old = stalled_baseline();
    let all = plan(&config, &suites(&["both"]), None, None).unwrap();
    let test_a = |leg| both_id(leg, "both", function("test_a"));
    let slow = [
        (test_a(PeDir::I386), Skip::Slow, STALL),
        (
            both_id(PeDir::I386, "both", function("test_b")),
            Skip::Slow,
            OK,
        ),
        (test_a(PeDir::X86_64), Skip::Slow, STALL),
    ];
    assert_eq!(skipped(&old, &all[0], false, false, SLOW), slow);
    assert_eq!(skipped(&old, &all[0], true, false, SLOW), slow);
    assert_eq!(skipped(&old, &all[0], false, true, SLOW), []);
    assert_eq!(skipped(&old, &all[0], true, true, SLOW), []);

    assert_eq!(
        skipped(&old, &all[0], false, true, "both/both/test_b slow\n"),
        [
            (test_a(PeDir::I386), Skip::Stall, STALL),
            (test_a(PeDir::X86_64), Skip::Stall, STALL),
        ]
    );
}

#[test]
fn a_selection_runs_the_slow_keys_it_names() {
    let config = one_leg_config();
    let old = stalled_baseline();
    let only = plan(&config, &suites(&["both"]), None, Some("both/test_b")).unwrap();
    assert_eq!(skipped(&old, &only[0], false, false, SLOW), []);
}

/// The first pass takes the function keys whose baseline is `stall` from
/// the baseline, on the plan's legs; a passing key, a new key and a whole
/// unit run. `--stalled`, `--only`, a baseline of another tree and no
/// baseline skip nothing.
#[test]
fn a_first_pass_skips_the_function_keys_whose_baseline_stalls() {
    let config = one_leg_config();
    let old = stalled_baseline();
    let all = plan(&config, &suites(&["both"]), None, None).unwrap();
    let none = triage("");
    let keys = |old, plan, dxgi, stalled| {
        let also = AlsoRun {
            stalled,
            slow: false,
        };
        skipped_keys(old, plan, dxgi, also, &none)
    };
    let skipped = keys(Some(&old), &all[0], None, false);
    assert_eq!(
        skipped,
        BTreeMap::from([
            (
                both_id(PeDir::I386, "both", function("test_a")),
                (Skip::Stall, STALL)
            ),
            (
                both_id(PeDir::X86_64, "both", function("test_a")),
                (Skip::Stall, STALL)
            ),
        ])
    );
    assert_eq!(
        keys(Some(&old), &all[0], Some(Dxgi::DxmtVkd3d), false),
        skipped
    );

    let leg = plan(&config, &suites(&["both"]), Some(PeDir::I386), None).unwrap();
    assert_eq!(
        keys(Some(&old), &leg[0], None, false),
        BTreeMap::from([(
            both_id(PeDir::I386, "both", function("test_a")),
            (Skip::Stall, STALL)
        )])
    );

    assert!(keys(Some(&old), &all[0], None, true).is_empty());
    assert!(keys(None, &all[0], None, false).is_empty());
    let only = plan(&config, &suites(&["both"]), None, Some("both/test_a")).unwrap();
    assert!(keys(Some(&old), &only[0], None, false).is_empty());
    assert!(keys(Some(&old), &all[0], Some(Dxgi::DxmtMullion), false).is_empty());
    let other_tree = Baseline {
        dxgi: Some(Dxgi::DxmtMullion),
        ..stalled_baseline()
    };
    assert!(keys(Some(&other_tree), &all[0], None, false).is_empty());
}

/// A skipped key's baseline outcome as its first result matches in `run`
/// and runs no second time, and `record` writes its line again unchanged,
/// also over a new build; a key that stalls for the first time still runs
/// again in both.
#[test]
fn a_skipped_key_matches_and_keeps_its_baseline_line() {
    let config = one_leg_config();
    let old = stalled_baseline();
    let plans = plan(&config, &suites(&["both"]), None, None).unwrap();
    let triage = triage("");
    let mut first: BTreeMap<TestId, Outcome> =
        skipped_keys(Some(&old), &plans[0], None, AlsoRun::default(), &triage)
            .into_iter()
            .map(|(id, (_, outcome))| (id, outcome))
            .collect();
    first.insert(both_id(PeDir::I386, "both", function("test_b")), OK);
    first.insert(both_id(PeDir::X86_64, "other", Key::Whole), STALL);

    let decided = decide_run(
        "both",
        &old,
        &header(),
        first.clone(),
        &BTreeMap::new(),
        &Scope::All,
        &triage,
    );
    assert_eq!(decided.verdict, Verdict::Match);
    assert_eq!(run_again(&decided.report), []);
    assert_eq!(decided.report.matched, 4);

    let newer = Header::parse("wine-11.22", "dxmt=8c0b5f1\n").unwrap();
    let merge = decide_record(
        "both",
        Some(&old),
        &newer,
        &first,
        &BTreeMap::new(),
        &Scope::All,
    )
    .unwrap();
    assert!(merge.changed.is_empty() && merge.added.is_empty() && merge.dropped.is_empty());
    assert_eq!(merge.baseline.entries, old.entries);
    assert!(
        merge
            .baseline
            .to_text()
            .contains("\ntest_a stall failed=5 sites=5 todo_succeeded=0 skipped=0\n")
    );

    let first_stall = both_id(PeDir::I386, "both", function("test_b"));
    let mut stalls_now = first.clone();
    stalls_now.insert(first_stall.clone(), STALL);
    assert_eq!(
        to_confirm_in_order(Some(&old), &stalls_now, &[]),
        std::slice::from_ref(&first_stall)
    );
    let decided = decide_run(
        "both",
        &old,
        &header(),
        stalls_now,
        &BTreeMap::new(),
        &Scope::All,
        &triage,
    );
    assert_eq!(decided.verdict, Verdict::Regression);
    assert_eq!(run_again(&decided.report), [(first_stall, OK)]);
}

#[test]
fn the_summary_counts_the_skipped_keys_per_suite() {
    let counts = |stalled, slow| SkipCounts { stalled, slow };
    let skipped = [
        (String::from("mullion"), counts(26, 4)),
        (String::from("d3d11"), counts(0, 0)),
        (String::from("vkd3d-proton"), counts(1, 0)),
        (String::from("dxgi"), counts(0, 2)),
    ];
    assert_eq!(
        skipped_summary(&skipped),
        "conformance: mullion: 26 keys not run: their baseline is stall; --stalled runs them\n\
         conformance: mullion: 4 keys not run: the triage marks them slow; --slow runs them\n\
         conformance: vkd3d-proton: 1 keys not run: their baseline is stall; --stalled runs \
         them\n\
         conformance: dxgi: 2 keys not run: the triage marks them slow; --slow runs them\n"
    );
    assert_eq!(skipped_summary(&[]), "");
}

/// The log of `d3d11/test_a` on `x86_64` in the directory of the invocation
/// `run`, written with `text`.
fn write_log(state: &State, run: &str, text: &str) -> PathBuf {
    let log = state
        .runs()
        .join(run)
        .join(PeDir::X86_64.as_str())
        .join("d3d11/d3d11/test_a.log");
    fs::create_dir_all(log.parent().unwrap()).unwrap();
    fs::write(&log, text).unwrap();
    log
}

fn test_a() -> TestId {
    TestId {
        leg: PeDir::X86_64,
        unit: String::from("d3d11"),
        key: function("test_a"),
    }
}

/// An invocation of `mode` is interrupted after `test_a` (A), one of the
/// other mode runs `test_a` (B) with its own resume file, and the first
/// resumes (C): the log of `test_a` is A's, in both orders. With `record`
/// first, B's log would land in `baseline-raw/`; with `run --validation`
/// first, the scan would read the log of a record without the layers.
#[test]
fn a_resumed_test_takes_the_log_of_the_invocation_that_ran_it() {
    let dir = Scratch::new("runner", "resumed-log");
    let state = State::claim(&dir.join("state")).unwrap();
    let identity = |mode| Identity {
        mode,
        exe: String::from("d3d11"),
        leg: PeDir::X86_64,
        digest: String::from("fnv1a64:0:0"),
        scope: String::from("legs=x86_64-windows only=all"),
        header: header(),
    };
    for mode in [Mode::Record, Mode::Run] {
        let a = write_log(&state, RUN_A, "the run of A\n");
        let mut resume = Resume::open(&state.resume(), &identity(mode))
            .unwrap()
            .resume;
        append(
            &mut resume,
            Pass::First,
            "d3d11",
            &function("test_a"),
            &ran(OK, RUN_A),
        )
        .unwrap();
        drop(resume);
        write_log(&state, RUN_B, "the run of B, of the other mode\n");
        let opened = Resume::open(&state.resume(), &identity(mode)).unwrap();
        assert!(opened.discarded.is_none());
        let (first, _) = split_records(opened.records);
        let resumed = &first[&(String::from("d3d11"), function("test_a"))];
        assert_eq!(resumed, &ran(OK, RUN_A));
        let mut runs = Runs::new();
        add_run(&mut runs, &test_a(), resumed.run.clone());
        assert_eq!(
            logs_of(&state, "d3d11", &test_a(), &runs[&test_a()]),
            Logs {
                found: vec![a],
                missing: Vec::new()
            }
        );
        opened.resume.finish().unwrap();
    }
}

/// A key whose first pass is resumed from A and whose second pass runs in
/// C has a log in each: both are read, and `baseline-raw/` gets both, A's
/// first.
#[test]
fn a_key_whose_passes_ran_in_two_invocations_keeps_both_logs() {
    let dir = Scratch::new("runner", "two-invocations");
    let state = State::claim(&dir.join("state")).unwrap();
    let a = write_log(&state, RUN_A, "the first run, in A\n");
    let c = write_log(&state, RUN_C, "the second run, in C\n");
    let mut runs = Runs::new();
    add_run(&mut runs, &test_a(), String::from(RUN_A));
    add_run(&mut runs, &test_a(), String::from(RUN_C));
    add_run(&mut runs, &test_a(), String::from(RUN_C));
    assert_eq!(
        logs_of(&state, "d3d11", &test_a(), &runs[&test_a()]),
        Logs {
            found: vec![a, c],
            missing: Vec::new()
        }
    );
    let first = map(&[(&test_a(), FAIL)]);
    let merge = decide_record(
        "d3d11",
        None,
        &header(),
        &first,
        &BTreeMap::new(),
        &Scope::All,
    )
    .unwrap();
    let pending = Pending {
        exe: String::from("d3d11"),
        legs: vec![PeDir::X86_64],
        all: true,
        path: dir.join("d3d11.txt"),
        raw: state.baseline_raw("d3d11"),
        merge,
        runs,
    };
    copy_raw(&state, &state.runs().join(RUN_C), &pending).unwrap();
    let copied = state
        .baseline_raw("d3d11")
        .join("x86_64-windows/d3d11/test_a.log");
    assert_eq!(
        fs::read_to_string(copied).unwrap(),
        "the first run, in A\nthe second run, in C\n"
    );
}

/// A resumed key whose run directory was deleted by hand has a missing
/// log: the validation scan stops as an error, since it would not see the
/// key's messages, and a record copies the log it has.
#[test]
fn a_log_in_a_deleted_run_directory_is_missing() {
    let dir = Scratch::new("runner", "deleted-run");
    let state = State::claim(&dir.join("state")).unwrap();
    let a = write_log(&state, RUN_A, "the first run, in A\n");
    let c = write_log(&state, RUN_C, "the second run, in C\n");
    fs::remove_dir_all(state.runs().join(RUN_A)).unwrap();
    let mut runs = Runs::new();
    add_run(&mut runs, &test_a(), String::from(RUN_A));
    add_run(&mut runs, &test_a(), String::from(RUN_C));
    assert_eq!(
        logs_of(&state, "d3d11", &test_a(), &runs[&test_a()]),
        Logs {
            found: vec![c],
            missing: vec![a.clone()]
        }
    );
    let line = missing_log("d3d11", &test_a(), &a);
    assert!(line.contains("d3d11 x86_64-windows d3d11/test_a"), "{line}");
    assert!(line.contains(RUN_A), "{line}");
    let Err(Failure::Setup(message)) = validation_logs(&state, "d3d11", &runs) else {
        panic!("a missing log was not an error of the validation scan");
    };
    assert!(message.contains("1 logs"), "{message}");
    let mut kept = Runs::new();
    add_run(&mut kept, &test_a(), String::from(RUN_C));
    assert_eq!(validation_logs(&state, "d3d11", &kept).unwrap().len(), 1);
    let merge = decide_record(
        "d3d11",
        None,
        &header(),
        &map(&[(&test_a(), FAIL)]),
        &BTreeMap::new(),
        &Scope::All,
    )
    .unwrap();
    let pending = Pending {
        exe: String::from("d3d11"),
        legs: vec![PeDir::X86_64],
        all: true,
        path: dir.join("d3d11.txt"),
        raw: state.baseline_raw("d3d11"),
        merge,
        runs,
    };
    copy_raw(&state, &state.runs().join(RUN_C), &pending).unwrap();
    let copied = state
        .baseline_raw("d3d11")
        .join("x86_64-windows/d3d11/test_a.log");
    assert_eq!(
        fs::read_to_string(copied).unwrap(),
        "the second run, in C\n"
    );
}

#[test]
fn the_vkd3d_proton_suite_runs_when_named_where_the_tree_has_d3d12() {
    let config = config();
    let all = plan(&config, &suites(&["all"]), None, None).unwrap();
    assert!(
        all.iter()
            .all(|plan| plan.exe.name != crate::model::VKD3D_PROTON)
    );
    let named = |dxgi| plan_on(&config, &suites(&["vkd3d-proton"]), None, None, dxgi);
    let default = named(None).unwrap();
    assert_eq!(default[0].exe.program, Program::Vkd3dProton);
    assert_eq!(default[0].legs, [PeDir::X86_64]);
    let mullion = named(Some(Dxgi::DxmtMullion)).unwrap();
    assert_eq!(mullion[0].legs, [PeDir::X86_64]);
    assert!(matches!(mullion[0].scope, Scope::All));
    assert_eq!(mullion[0].expect.dxgi, Some(Dxgi::DxmtMullion));
    let error = named(Some(Dxgi::Wined3d)).err().unwrap();
    assert!(error.contains("needs D3D12"), "{error}");
    let only = plan(
        &config,
        &suites(&["vkd3d-proton"]),
        None,
        Some("d3d12/test_clear_render_target_view"),
    )
    .unwrap();
    assert!(matches!(&only[0].scope, Scope::Tests(tests) if tests.len() == 1));
}

#[test]
fn no_d3d12_suite_has_an_i386_leg_on_any_tree() {
    let config = config();
    for suite in ["d3d12", "vkd3d-proton"] {
        for dxgi in [None, Some(Dxgi::DxmtVkd3d), Some(Dxgi::DxmtMullion)] {
            let plans = plan_on(&config, &suites(&[suite]), None, None, dxgi).unwrap();
            assert_eq!(plans[0].legs, [PeDir::X86_64], "{suite} {dxgi:?}");
            let error = plan_on(&config, &suites(&[suite]), Some(PeDir::I386), None, dxgi)
                .err()
                .unwrap_or_default();
            assert!(error.contains(NO_32BIT_D3D12), "{suite} {dxgi:?}: {error}");
        }
    }
    let dxgi = plan(&config, &suites(&["dxgi"]), None, None).unwrap();
    assert_eq!(dxgi[0].legs, [PeDir::I386, PeDir::X86_64]);
}

#[test]
fn an_excluded_key_runs_on_no_leg_and_cannot_be_named() {
    let config = config();
    let ws2_32 = config.exes.iter().find(|exe| exe.name == "ws2_32").unwrap();
    let listed = || {
        ["test_select", "test_WSAConnectByName", "test_connect"]
            .map(String::from)
            .to_vec()
    };
    for leg in [PeDir::I386, PeDir::X86_64, PeDir::Aarch64] {
        assert_eq!(
            leg_keys(ws2_32, leg, "sock", listed()),
            ["test_select", "test_connect"]
        );
        assert_eq!(leg_keys(ws2_32, leg, "afd", listed()), listed());
    }
    let only = |text| plan(&config, &suites(&["ws2_32"]), None, Some(text));
    assert!(only("sock/test_connect").is_ok());
    let error = only("sock/test_connect,sock/test_WSAConnectByName")
        .err()
        .unwrap_or_default();
    assert!(
        error.contains("sock excludes it: it resolves and connects to winehq.org"),
        "{error}"
    );
}

#[test]
fn the_d3d12_keys_of_dxgi_do_not_run_on_i386() {
    let config = config();
    let dxgi = config.exes.iter().find(|exe| exe.name == "dxgi").unwrap();
    let listed = || {
        [
            "test_adapter_luid",
            "d3d10:test_swapchain_present",
            "d3d12:test_swapchain_present",
        ]
        .map(String::from)
        .to_vec()
    };
    assert_eq!(
        leg_keys(dxgi, PeDir::I386, "dxgi", listed()),
        ["test_adapter_luid", "d3d10:test_swapchain_present"]
    );
    assert_eq!(leg_keys(dxgi, PeDir::X86_64, "dxgi", listed()), listed());
    let only = |leg| {
        plan(
            &config,
            &suites(&["dxgi"]),
            leg,
            Some("dxgi/d3d12:test_swapchain_present,dxgi/test_adapter_luid"),
        )
    };
    let both = only(None).unwrap();
    let Scope::Tests(tests) = &both[0].scope else {
        panic!("not a selection");
    };
    let legs: Vec<(PeDir, String)> = tests
        .iter()
        .map(|test| (test.leg, test.key.to_string()))
        .collect();
    assert!(legs.contains(&(PeDir::X86_64, String::from("d3d12:test_swapchain_present"))));
    assert!(!legs.contains(&(PeDir::I386, String::from("d3d12:test_swapchain_present"))));
    assert!(legs.contains(&(PeDir::I386, String::from("test_adapter_luid"))));
    let error = plan(
        &config,
        &suites(&["dxgi"]),
        Some(PeDir::I386),
        Some("dxgi/d3d12:test_swapchain_present"),
    )
    .err()
    .unwrap_or_default();
    assert!(error.contains(NO_32BIT_D3D12), "{error}");
    assert_eq!(both[0].legs, [PeDir::I386, PeDir::X86_64]);
    let d3d12_only = plan(
        &config,
        &suites(&["dxgi"]),
        None,
        Some("dxgi/d3d12:test_swapchain_present"),
    )
    .unwrap();
    assert_eq!(d3d12_only[0].legs, [PeDir::X86_64]);
}

#[test]
fn vkd3d_proton_s_program_lists_and_selects_its_own_way() {
    let (args, env) = invocation(Program::Wine, "d3d11", Select::Key("test_clear"));
    assert_eq!(args, ["d3d11"]);
    assert_eq!(env, [("WT_ONLY", String::from("test_clear"))]);
    let (args, env) = invocation(Program::Wine, "d3d11", Select::List);
    assert_eq!(args, ["d3d11"]);
    assert_eq!(env, [("WT_LIST", String::from("1"))]);
    let (args, env) = invocation(Program::Vkd3dProton, "d3d12", Select::List);
    assert_eq!(args, ["--list-tests"]);
    assert!(env.iter().all(|(name, _)| *name != "VKD3D_TEST_MATCH"));
    let (args, env) = invocation(Program::Vkd3dProton, "d3d12", Select::Key("test_clear"));
    assert_eq!(args, Vec::<String>::new());
    assert!(env.contains(&("VKD3D_TEST_MATCH", String::from("test_clear"))));
    assert!(env.contains(&("VKD3D_SHADER_CACHE_PATH", String::from("0"))));
    assert!(env.contains(&("VKD3D_TEST_DEBUG", String::from("1"))));
}

#[test]
fn the_vkd3d_proton_suite_s_header_names_its_programs() {
    let dir = Scratch::new("runner", "vkd3d-proton-header");
    fs::write(dir.join("COMMIT"), "1c2521d9\n").unwrap();
    let tests = Vkd3dProtonTests::open(&dir).unwrap();
    let config = config();
    let plans = plan(&config, &suites(&["d3d12", "vkd3d-proton"]), None, None).unwrap();
    let bundle = Header::parse("wine-11.22\n", "fex=abc\n").unwrap();
    let wine = plan_header(&plans[0], &bundle, Some(&tests), None);
    assert_eq!(wine, bundle);
    let vkd3d = plan_header(&plans[1], &bundle, Some(&tests), None);
    assert_eq!(
        vkd3d.components.get(layout::VKD3D_PROTON_TESTS_COMPONENT),
        Some(&String::from("1c2521d9"))
    );
}

#[test]
fn the_mullion_suite_runs_on_the_dxmt_mullion_tree_only() {
    let config = config();
    let named = |dxgi| plan_on(&config, &suites(&["mullion"]), None, None, dxgi);
    for dxgi in [None, Some(Dxgi::DxmtVkd3d), Some(Dxgi::Wined3d)] {
        let error = named(dxgi).err().unwrap_or_default();
        assert!(
            error.contains("add --dxgi dxmt-mullion"),
            "{dxgi:?}: {error}"
        );
        let all = plan_on(&config, &suites(&["all"]), None, None, dxgi).unwrap();
        assert!(all.iter().all(|plan| plan.exe.name != MULLION), "{dxgi:?}");
    }
    let plans = named(Some(Dxgi::DxmtMullion)).unwrap();
    assert_eq!(plans[0].exe.program, Program::Mullion);
    assert_eq!(plans[0].legs, [PeDir::Aarch64]);
    assert_eq!(plans[0].expect.dxgi, Some(Dxgi::DxmtMullion));
    let error = plan_on(
        &config,
        &suites(&["mullion"]),
        Some(PeDir::X86_64),
        None,
        Some(Dxgi::DxmtMullion),
    )
    .err()
    .unwrap_or_default();
    assert!(error.contains("not built for x86_64-windows"), "{error}");
    let only = plan_on(
        &config,
        &suites(&["mullion"]),
        None,
        Some("native_metal3/d3d12_clear"),
        Some(Dxgi::DxmtMullion),
    )
    .unwrap();
    assert!(matches!(&only[0].scope, Scope::Tests(tests) if tests.len() == 1));
    let all = plan_on(
        &config,
        &suites(&["all"]),
        Some(PeDir::X86_64),
        None,
        Some(Dxgi::DxmtMullion),
    )
    .unwrap();
    assert!(all.iter().all(|plan| plan.exe.name != MULLION));
}

#[test]
fn the_mullion_suite_s_tests_are_the_bundle_s_mullion() {
    let dir = Scratch::new("runner", "mullion-header");
    fs::write(dir.join("COMMIT"), "9b78f8fe\n").unwrap();
    fs::write(dir.join("TESTS"), "d3d12_clear 600 /t/d3d12_clear.exe\n").unwrap();
    for file in [
        "src/tests/run.py",
        "src/tests/compilers.py",
        "arm64x/meson-info/intro-tests.json",
    ] {
        let path = dir.join(file);
        fs::create_dir_all(path.parent().unwrap()).unwrap();
        fs::write(path, "").unwrap();
    }
    let tests = MullionTests::open(&dir).unwrap();
    let config = config();
    let plans = plan_on(
        &config,
        &suites(&["d3d12", "mullion"]),
        None,
        None,
        Some(Dxgi::DxmtMullion),
    )
    .unwrap();
    let bundle = Header::parse("wine-11.22\n", "mullion=9b78f8fe\n").unwrap();
    assert_eq!(plan_header(&plans[0], &bundle, None, Some(&tests)), bundle);
    let mullion = plan_header(&plans[1], &bundle, None, Some(&tests));
    assert_eq!(
        mullion.components.get(layout::MULLION_TESTS_COMPONENT),
        Some(&String::from("9b78f8fe"))
    );
    assert_eq!(check_mullion_commit(&tests.commit, &bundle), Ok(()));
    let other = Header::parse("wine-11.22\n", "mullion=4a1038d8\n").unwrap();
    let error = check_mullion_commit(&tests.commit, &other)
        .err()
        .unwrap_or_default();
    assert!(error.contains("MULLION_REF=4a1038d8"), "{error}");
    let none = Header::parse("wine-11.22\n", "fex=abc\n").unwrap();
    assert!(check_mullion_commit(&tests.commit, &none).is_err());
}

#[test]
fn a_tree_takes_the_suites_on_dxgi_and_expects_itself() {
    let config = config();
    let plans = plan_on(
        &config,
        &suites(&["all"]),
        None,
        None,
        Some(Dxgi::DxmtMullion),
    )
    .unwrap();
    let names: Vec<&str> = plans.iter().map(|plan| plan.exe.name.as_str()).collect();
    assert_eq!(
        names,
        ["d3d12", "dxgi", "mullion"],
        "dxmt-mullion differs from the default in D3D12 alone"
    );
    assert!(
        plans
            .iter()
            .all(|plan| plan.expect.dxgi == Some(Dxgi::DxmtMullion))
    );
    let error = plan_on(
        &config,
        &suites(&["ddraw"]),
        None,
        None,
        Some(Dxgi::DxmtMullion),
    )
    .err()
    .unwrap();
    assert!(
        error.contains("ddraw does not run on a DXGI-family tree"),
        "{error}"
    );
    let error = plan_on(
        &config,
        &suites(&["d3d11"]),
        None,
        None,
        Some(Dxgi::DxmtMullion),
    )
    .err()
    .unwrap();
    assert!(error.contains("d3d11 has no D3D12 test"), "{error}");
    let dxgi = &plans[1];
    assert_eq!(dxgi.exe.name, "dxgi");
    assert!(!dxgi.legs.contains(&PeDir::I386), "{:?}", dxgi.legs);
    let error = plan_on(
        &config,
        &suites(&["dxgi"]),
        Some(PeDir::I386),
        None,
        Some(Dxgi::DxmtMullion),
    )
    .err()
    .unwrap();
    assert!(error.contains("no i386-windows leg"), "{error}");
    let default = plan(&config, &suites(&["d3d11", "ddraw"]), None, None).unwrap();
    assert_eq!(default[0].expect.dxgi, Some(Dxgi::DxmtVkd3d));
    assert_eq!(default[1].expect, default[1].exe.expect);
}

#[test]
fn the_tree_is_part_of_the_resume_scope() {
    assert_eq!(
        dxgi_scope(String::from("legs=x only=all"), None),
        "legs=x only=all"
    );
    assert_eq!(
        dxgi_scope(String::from("legs=x only=all"), Some(Dxgi::DxmtMullion)),
        "legs=x only=all dxgi=dxmt-mullion"
    );
    assert_eq!(
        dxgi_scope(String::from("legs=x only=all"), Some(Dxgi::DxmtVkd3d)),
        "legs=x only=all"
    );
}

#[test]
fn a_d3d12_suite_runs_where_the_tree_has_d3d12() {
    let config = config();
    let d3d12 = |dxgi, leg| plan_on(&config, &suites(&["d3d12"]), leg, None, Some(dxgi));
    let mullion = d3d12(Dxgi::DxmtMullion, None).unwrap();
    assert_eq!(mullion[0].legs, [PeDir::X86_64]);
    assert!(matches!(mullion[0].scope, Scope::All));
    let dxmt = d3d12(Dxgi::DxmtVkd3d, None).unwrap();
    assert_eq!(dxmt[0].legs, [PeDir::X86_64]);
    let error = d3d12(Dxgi::Wined3d, None).err().unwrap();
    assert!(error.contains("needs D3D12"), "{error}");
    let names = |dxgi, leg| -> Vec<String> {
        plan_on(&config, &suites(&["all"]), leg, None, Some(dxgi))
            .unwrap()
            .iter()
            .map(|plan| plan.exe.name.clone())
            .collect()
    };
    assert!(!names(Dxgi::Wined3d, None).contains(&String::from("d3d12")));
    assert!(names(Dxgi::DxmtMullion, None).contains(&String::from("d3d12")));
    let i386 = names(Dxgi::DxmtVkd3d, Some(PeDir::I386));
    assert!(!i386.contains(&String::from("d3d12")));
    assert!(i386.contains(&String::from("d3d11")));
    assert_eq!(
        names(Dxgi::DxmtMullion, Some(PeDir::I386)),
        Vec::<String>::new()
    );
}

#[test]
fn a_tree_s_raw_logs_and_triage_have_a_directory_of_their_own() {
    let dir = Scratch::new("runner", "tree-dirs");
    let state = State::claim(&dir.join("state")).unwrap();
    assert_eq!(
        state.baseline_raw_on("d3d11", Some(Dxgi::DxmtMullion)),
        state.dir.join("baseline-raw/dxmt-mullion/d3d11")
    );
    assert_eq!(
        state.baseline_raw_on("d3d11", Some(Dxgi::DxmtVkd3d)),
        state.baseline_raw("d3d11")
    );
    let empty = dir.join("baselines");
    assert!(
        load_triage(&empty, Some(Dxgi::Wined3d))
            .unwrap()
            .notes
            .is_empty()
    );
    assert!(load_triage(&empty, Some(Dxgi::DxmtVkd3d)).is_err());
    assert!(load_triage(&empty, None).is_err());
}

/// The options of a `run` of d3d12 on the tree `dxgi` in `dir`.
fn tree_options(dir: &Path, dxgi: Option<Dxgi>) -> Options {
    Options {
        mode: Mode::Run,
        suites: suites(&["d3d12"]),
        leg: None,
        only: None,
        also_run: AlsoRun::default(),
        bundle: dir.join("bundle"),
        state: dir.join("state"),
        baselines: baseline::dxgi_dir(&dir.join("baselines"), dxgi),
        limits: Limits {
            idle: std::time::Duration::from_secs(1),
            total: std::time::Duration::from_secs(1),
        },
        winedebug: None,
        shader_validation: None,
        validation: None,
        known: dir.join("baselines").join(validation::KNOWN_FILE),
        dxgi,
        vkd3d_proton_tests: dir.join("vkd3d-proton-tests"),
        mullion_tests: dir.join("mullion-tests"),
        mullion_compilers: dir.join("mullion-compilers"),
    }
}

/// `--dxgi` gives every Wine process one `WINE_COMPATDB`, the `*` rule of
/// its tree, in place of the caller's; without it there is none.
#[test]
fn run_env_gives_every_process_the_rule_of_the_tree() {
    let dir = Scratch::new("runner", "run-env");
    let state = State::claim(&dir.join("state")).unwrap();
    let caller = || {
        vec![
            (
                OsString::from("WINE_COMPATDB"),
                OsString::from("exe=game.exe;dxgi=wined3d"),
            ),
            (OsString::from("HOME"), OsString::from("/h")),
        ]
    };
    let rules = |env: &[(OsString, OsString)]| -> Vec<OsString> {
        env.iter()
            .filter(|(name, _)| name == "WINE_COMPATDB")
            .map(|(_, value)| value.clone())
            .collect()
    };
    for (dxgi, want) in [
        (Dxgi::DxmtMullion, "exe=*;dxgi=dxmt-mullion"),
        (Dxgi::DxmtVkd3d, "exe=*;dxgi=dxmt-vkd3d"),
    ] {
        let env = run_env(&tree_options(&dir, Some(dxgi)), &state, caller());
        assert_eq!(rules(&env), [OsString::from(want)], "{dxgi}");
        assert!(env.contains(&(OsString::from("HOME"), OsString::from("/h"))));
    }
    let env = run_env(&tree_options(&dir, None), &state, caller());
    assert_eq!(rules(&env), Vec::<OsString>::new());
}

/// `--validation` on a tree that draws through Metal only ends with its
/// line and 0 after the checks of a run, a bad mode or selection still
/// fails with 2, and every other invocation runs.
#[test]
fn validation_on_a_tree_without_vulkan_is_skipped() {
    let config = config();
    let skip = |mode, validation, names: &[&str], dxgi| {
        skip_validation(&config, mode, validation, &suites(names), None, None, dxgi)
    };
    let Some(Ok(line)) = skip(Mode::Run, true, &["d3d12"], Some(Dxgi::DxmtMullion)) else {
        panic!("validation on dxmt-mullion was not skipped");
    };
    assert!(
        line.starts_with("conformance: validation skipped: dxgi=dxmt-mullion "),
        "{line}"
    );
    for (mode, names) in [(Mode::Record, &["d3d12"][..]), (Mode::Run, &["nosuch"][..])] {
        let Some(Err(failure)) = skip(mode, true, names, Some(Dxgi::DxmtMullion)) else {
            panic!("a bad invocation was skipped: {names:?}");
        };
        assert_eq!(failure.exit_code(), 2, "{failure}");
    }
    assert!(skip(Mode::Run, false, &["d3d11"], Some(Dxgi::DxmtMullion)).is_none());
    assert!(skip(Mode::Run, true, &["d3d11"], None).is_none());
    assert!(skip(Mode::Run, true, &["d3d11"], Some(Dxgi::DxmtVkd3d)).is_none());
    assert!(skip(Mode::Run, true, &["d3d11"], Some(Dxgi::Wined3d)).is_none());
}

/// A record on dxmt-mullion writes its baseline, which names the tree and its
/// `record` command, and its raw logs under the tree's `baseline-raw`,
/// leaving the default tree's alone; `--dxgi dxmt-vkd3d` records the
/// default tree's.
#[test]
fn a_record_on_a_tree_writes_the_tree_s_baseline_and_raw_logs() {
    let dir = Scratch::new("runner", "tree-record");
    let state = State::claim(&dir.join("state")).unwrap();
    let base = dir.join("baselines");
    let config = config();
    let a = id(PeDir::X86_64, "test_a");
    let log = state
        .runs()
        .join(RUN_A)
        .join("x86_64-windows/d3d12/d3d12/test_a.log");
    fs::create_dir_all(log.parent().unwrap()).unwrap();
    fs::write(&log, "a log\n").unwrap();
    let pending = |dxgi, baselines: &Path| {
        let plans = plan_on(&config, &suites(&["d3d12"]), None, None, dxgi).unwrap();
        let merge = decide_record(
            "d3d12",
            None,
            &header(),
            &map(&[(&a, FAIL)]),
            &BTreeMap::new(),
            &Scope::All,
        )
        .unwrap();
        let runs = BTreeMap::from([(a.clone(), vec![String::from(RUN_A)])]);
        Pending::new(&state, baselines, dxgi, &plans[0], merge, runs)
    };
    let default = pending(Some(Dxgi::DxmtVkd3d), &base);
    assert_eq!(default.raw, state.baseline_raw("d3d12"));
    assert_eq!(default.merge.baseline.dxgi, None);

    let mullion = pending(Some(Dxgi::DxmtMullion), &base.join("dxmt-mullion"));
    assert_eq!(
        mullion.raw,
        state.dir.join("baseline-raw/dxmt-mullion/d3d12")
    );
    finalize(
        &state,
        &state.runs().join(RUN_A),
        std::slice::from_ref(&mullion),
        Vec::new(),
    )
    .unwrap();
    let text = fs::read_to_string(&mullion.path).unwrap();
    assert!(
        text.contains("record --dxgi dxmt-mullion d3d12`: do not edit.\n# dxgi: dxmt-mullion\n"),
        "{text}"
    );
    let written = Baseline::load(&mullion.path, "d3d12").unwrap().unwrap();
    assert_eq!(written.dxgi, Some(Dxgi::DxmtMullion));
    assert_eq!(written.entries, map(&[(&a, FAIL)]));
    let copied = mullion.raw.join("x86_64-windows/d3d12/test_a.log");
    assert_eq!(fs::read_to_string(copied).unwrap(), "a log\n");
    assert!(!base.join("d3d12.txt").exists());
    assert!(!state.baseline_raw("d3d12").exists());
}

/// `run` and a partial `record` take only a baseline of the tree of
/// `--dxgi`; a full `record` replaces whatever baseline is there.
#[test]
fn a_run_refuses_the_baseline_of_another_tree() {
    let config = config();
    let path = Path::new("/b/d3d12.txt");
    let default = baseline(&[]);
    let mut mullion = baseline(&[]);
    mullion.dxgi = Some(Dxgi::DxmtMullion);
    let check = |mode, only: Option<&str>, dxgi, old: Option<&Baseline>| {
        let plans = plan_on(&config, &suites(&["d3d12"]), None, only, dxgi).unwrap();
        check_old(mode, &plans[0], &header(), dxgi, path, old)
    };
    let partial = Some("d3d12/test_create_device");
    for mode in [Mode::Run, Mode::Record] {
        let only = if matches!(mode, Mode::Run) {
            None
        } else {
            partial
        };
        assert_eq!(check(mode, only, None, Some(&default)), Ok(()));
        assert_eq!(
            check(mode, only, Some(Dxgi::DxmtVkd3d), Some(&default)),
            Ok(())
        );
        assert_eq!(
            check(mode, only, Some(Dxgi::DxmtMullion), Some(&mullion)),
            Ok(())
        );
        let error = check(mode, only, Some(Dxgi::DxmtMullion), Some(&default)).unwrap_err();
        assert!(
            error.contains(
                "a baseline of the default tree, dxgi=dxmt-vkd3d, not of dxgi=dxmt-mullion"
            ),
            "{error}"
        );
        let error = check(mode, only, None, Some(&mullion)).unwrap_err();
        assert!(error.contains("a baseline of dxgi=dxmt-mullion"), "{error}");
    }
    assert_eq!(
        check(Mode::Record, None, Some(Dxgi::DxmtMullion), Some(&default)),
        Ok(())
    );
    assert_eq!(check(Mode::Record, partial, None, None), Ok(()));
    let error = check(Mode::Run, None, None, None).unwrap_err();
    assert!(error.contains("no baseline /b/d3d12.txt"), "{error}");
    let mut other_build = baseline(&[]);
    other_build.header = Header::parse("wine-11.22", "dxmt=8c0b5f1\n").unwrap();
    let error = check(Mode::Record, partial, None, Some(&other_build)).unwrap_err();
    assert!(error.starts_with("d3d12: "), "{error}");
}

/// vkd3d-proton's program runs from a copy too, alone in its directory as
/// in its dist, under its own name, and apart from the Wine tests' copies;
/// the dist stays as it was.
#[test]
fn vkd3d_proton_s_program_runs_from_a_copy_alone_in_its_directory() {
    let dir = Scratch::new("runner", "vkd3d-proton-copy");
    let dist = dir.join("dist");
    fs::create_dir_all(dist.join("x86_64-windows")).unwrap();
    fs::write(dist.join("COMMIT"), "1c2521d9\n").unwrap();
    let tests = Vkd3dProtonTests::open(&dist).unwrap();
    let program = tests.test_exe(PeDir::X86_64);
    fs::write(&program, "d3d12 tests").unwrap();
    let wine_test = dir.join("d3d12_test.exe");
    fs::write(&wine_test, "wine tests").unwrap();
    let state = State::claim(&dir.join("state")).unwrap();
    layout::fresh_dir(&state.work(), layout::WORK_TREE).unwrap();

    let copy = place_test(&state, "vkd3d-proton", PeDir::X86_64, &program).unwrap();
    let wine_copy = place_test(&state, "d3d12", PeDir::X86_64, &wine_test).unwrap();
    assert_eq!(
        copy,
        state
            .work()
            .join("tests/vkd3d-proton/x86_64-windows/vkd3d-proton_test.exe")
    );
    assert_eq!(fs::read_to_string(&copy).unwrap(), "d3d12 tests");
    assert_eq!(fs::read_to_string(&wine_copy).unwrap(), "wine tests");
    let beside: Vec<_> = fs::read_dir(copy.parent().unwrap())
        .unwrap()
        .map(|entry| entry.unwrap().file_name())
        .collect();
    assert_eq!(beside, ["vkd3d-proton_test.exe"]);
    let in_dist: Vec<_> = fs::read_dir(dist.join("x86_64-windows"))
        .unwrap()
        .map(|entry| entry.unwrap().file_name())
        .collect();
    assert_eq!(in_dist, ["vkd3d-proton_test.exe"]);

    let error = place_test(
        &state,
        "vkd3d-proton",
        PeDir::I386,
        &dir.join("missing.exe"),
    );
    assert!(matches!(error, Err(Failure::Setup(message)) if message.starts_with("cannot copy ")));
}

/// The failure a run of each ending gets from a change to `wine.app`.
fn sealed_failure(result: Result<u8, Failure>, stopping: bool) -> Result<u8, String> {
    match sealed(result, Err(String::from("changed")), stopping) {
        Ok(value) => Ok(value),
        Err(Failure::Setup(message)) => Err(message),
        Err(Failure::Interrupted) => Err(String::from("interrupted")),
    }
}

#[test]
fn a_run_that_changed_wine_app_fails_whatever_it_gave() {
    for stopping in [false, true] {
        assert_eq!(
            sealed_failure(Ok(0), stopping),
            Err(String::from("changed")),
            "stopping {stopping}"
        );
        assert_eq!(
            sealed_failure(Err(Failure::Setup(String::from("a step failed"))), stopping),
            Err(String::from("changed")),
            "stopping {stopping}"
        );
        assert_eq!(
            sealed_failure(Err(Failure::Interrupted), stopping),
            Err(String::from("interrupted")),
            "stopping {stopping}"
        );
    }
}

#[test]
fn a_run_that_left_wine_app_alone_keeps_its_ending() {
    assert!(matches!(sealed(Ok(7), Ok(()), true), Ok(7)));
    assert!(matches!(
        sealed::<u8>(Err(Failure::Interrupted), Ok(()), true),
        Err(Failure::Interrupted)
    ));
    assert!(matches!(
        sealed::<u8>(Err(Failure::Setup(String::from("a step"))), Ok(()), false),
        Err(Failure::Setup(message)) if message == "a step"
    ));
}
