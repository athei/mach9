//! `deqp-vk record` and `run` against `stub-deqp-vk.sh`, a shell script that
//! prints what deqp-vk prints, with cases that lose the device and make the
//! cases other processes run at the time lose theirs or fail.

use std::{
    ffi::OsString,
    fs,
    path::{Path, PathBuf},
    sync::atomic::AtomicBool,
    time::Duration,
};

use conformance::{
    deqp::{
        expected::{Expected, Status},
        groups::Groups,
        run::{self, Options},
    },
    diff::Verdict,
    exec::Limits,
    resume::Mode,
    runner::Conclusion,
    session::Failure,
    validation::Layers,
};
use scratch::Scratch;

#[path = "../src/scratch.rs"]
mod scratch;

const GROUPS: &str = "[[group]]\nname = \"g\"\ncases = [\"dEQP-VK.g.*\"]\n";

/// What a test changes in how the stub runs.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Setup {
    /// A `MESA_DIST`, nothing else.
    Plain,
    /// The Vulkan stack is a bundle, not a `MESA_DIST`.
    Bundle,
    /// The probe names a driver outside the stack.
    ForeignDriver,
    /// The probe names a driver in a sibling of the stack whose name starts
    /// with the stack's.
    SiblingDriver,
    /// The probe names a manifest in a sibling of the manifest directory
    /// whose name starts with its name.
    SiblingManifest,
    /// The canary fails.
    CanaryFails,
    /// The idle limit [`STALL_IDLE`].
    ShortIdle,
    /// The interrupt flag is set from the start.
    Stopped,
    /// Under the validation layers.
    Validation,
    /// Under the validation layers, which the loader does not insert.
    NoLayer,
    /// Each process dies by SIGSEGV after its last case.
    ExitCrash,
    /// The first process dies by SIGSEGV after its last case.
    ExitCrashOnce,
    /// Each process prints nothing after its last case, with the idle limit
    /// [`STALL_IDLE`].
    ExitHang,
}

const PLAIN: Setup = Setup::Plain;

/// The idle limit of a run that expects no stall, far past the stub's longest
/// silence there: the 5 s a victim waits for a lost device.
const IDLE: Duration = Duration::from_secs(30);

/// The idle limit of a run with a case or a process that stalls; the others
/// of the run print at once.
const STALL_IDLE: Duration = Duration::from_secs(3);

/// The test's directory, with the expected results and the stub's state in
/// it.
fn scratch(name: &str) -> Scratch {
    let dir = Scratch::new("deqp", name);
    fs::create_dir_all(dir.join("expected")).unwrap();
    fs::create_dir_all(dir.join("state")).unwrap();
    dir
}

/// The Vulkan stack in `root`, a full bundle or a `MESA_DIST`, and the path
/// its driver has.
fn vulkan(root: &Path, bundle: bool) -> (PathBuf, PathBuf) {
    let dir = root.join(if bundle { "wine" } else { "mesa" });
    let lib = if bundle {
        dir.join("lib/external")
    } else {
        dir.join("lib")
    };
    fs::create_dir_all(&lib).unwrap();
    fs::create_dir_all(dir.join("share/vulkan/icd.d")).unwrap();
    fs::write(lib.join("libvulkan.1.dylib"), "").unwrap();
    if bundle {
        let tests = dir.join("lib/wine/tests");
        fs::create_dir_all(&tests).unwrap();
        fs::write(tests.join("VERSION"), "wine-11.21\n").unwrap();
        fs::write(
            tests.join("COMPONENTS"),
            "mesa=aaaaaaaaaaaa\nvulkan-loader=bbbbbbbbbbbb\ndxmt=dddddddddddd\n",
        )
        .unwrap();
    } else {
        fs::write(dir.join("COMMIT"), "aaaaaaaaaaaa\n").unwrap();
        fs::write(dir.join("LOADER_COMMIT"), "bbbbbbbbbbbb\n").unwrap();
    }
    let driver = std::path::absolute(lib.join("libvulkan_kosmickrisp.dylib")).unwrap();
    (dir, driver)
}

/// A `deqp-vk` dist in `root`, the stub as deqp-vk with `cases` as its
/// mustpass.
fn deqp(root: &Path, cases: &[&str]) -> PathBuf {
    let deqp = root.join("deqp");
    fs::create_dir_all(deqp.join("vulkan")).unwrap();
    let stub = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/stub-deqp-vk.sh");
    fs::copy(stub, deqp.join("deqp-vk")).unwrap();
    let mut mustpass = String::from("dEQP-VK.info.device_properties\n");
    for case in cases {
        mustpass.push_str(case);
        mustpass.push('\n');
    }
    fs::write(deqp.join("mustpass.txt"), mustpass).unwrap();
    fs::write(deqp.join("COMMIT"), "cccccccccccc\n").unwrap();
    deqp
}

/// Validation layers staged in `root` as built from the commit `eeee`.
fn layers(root: &Path) -> Layers {
    let dir = root.join("layers");
    let manifests = dir.join("share/vulkan/explicit_layer.d");
    fs::create_dir_all(&manifests).unwrap();
    fs::create_dir_all(dir.join("lib")).unwrap();
    fs::write(dir.join("lib/libVkLayer_khronos_validation.dylib"), "").unwrap();
    fs::write(manifests.join("VkLayer_khronos_validation.json"), "{}").unwrap();
    fs::write(dir.join("COMMIT"), "eeee\n").unwrap();
    Layers::open(&dir, "eeee").unwrap()
}

fn try_execute(
    root: &Path,
    mode: Mode,
    cases: &[&str],
    setup: Setup,
) -> Result<Conclusion, Failure> {
    try_execute_groups(root, mode, cases, setup, GROUPS)
}

fn try_execute_groups(
    root: &Path,
    mode: Mode,
    cases: &[&str],
    setup: Setup,
    groups: &str,
) -> Result<Conclusion, Failure> {
    let (vulkan, driver) = vulkan(root, setup == Setup::Bundle);
    let options = Options {
        mode,
        groups: Vec::new(),
        cases: Vec::new(),
        vulkan,
        deqp: deqp(root, cases),
        state: root.join("deqp-state"),
        expected: root.join("expected"),
        jobs: 3,
        batch: 1,
        limits: Limits {
            idle: if matches!(setup, Setup::ShortIdle | Setup::ExitHang) {
                STALL_IDLE
            } else {
                IDLE
            },
            total: Duration::from_secs(60),
        },
        validation: matches!(setup, Setup::Validation | Setup::NoLayer).then(|| layers(root)),
    };
    let driver = match setup {
        Setup::ForeignDriver => PathBuf::from("/opt/homebrew/lib/libMoltenVK.dylib"),
        Setup::SiblingDriver => {
            let stack = std::path::absolute(&options.vulkan).unwrap();
            let stack = stack.display();
            PathBuf::from(format!("{stack}.new/lib/libvulkan_kosmickrisp.dylib"))
        }
        _ => driver,
    };
    let mut env = vec![
        (OsString::from("PATH"), OsString::from("/bin:/usr/bin")),
        (
            OsString::from("STUB_STATE"),
            root.join("state").into_os_string(),
        ),
        (OsString::from("STUB_DRIVER"), driver.into_os_string()),
    ];
    if setup == Setup::CanaryFails {
        env.push((OsString::from("STUB_CANARY_FAILS"), OsString::from("1")));
    }
    if setup == Setup::NoLayer {
        env.push((OsString::from("STUB_NO_LAYER"), OsString::from("1")));
    }
    if setup == Setup::SiblingManifest {
        let icd = std::path::absolute(options.vulkan.join("share/vulkan/icd.d")).unwrap();
        env.push((
            OsString::from("STUB_ICD_DIR"),
            OsString::from(format!("{}.old", icd.display())),
        ));
    }
    let exit = match setup {
        Setup::ExitCrash => Some("crash"),
        Setup::ExitCrashOnce => Some("once"),
        Setup::ExitHang => Some("hang"),
        _ => None,
    };
    if let Some(exit) = exit {
        env.push((OsString::from("STUB_EXIT"), OsString::from(exit)));
    }
    let groups = Groups::parse(groups).unwrap();
    let stop = AtomicBool::new(setup == Setup::Stopped);
    run::execute(&groups, &options, &env, &stop)
}

fn execute(root: &Path, mode: Mode, cases: &[&str]) -> Conclusion {
    try_execute(root, mode, cases, PLAIN).unwrap()
}

fn statuses(root: &Path, cases: &[&str]) -> Vec<Status> {
    let expected = Expected::load(&root.join("expected/g.txt"), "g")
        .unwrap()
        .unwrap();
    assert_eq!(expected.cases, cases.len());
    cases.iter().map(|case| expected.status(case)).collect()
}

/// Write expected results in which every one of `cases` passes.
fn expect_all_pass(root: &Path, cases: &[&str]) {
    let expected = Expected {
        group: String::from("g"),
        components: [
            ("mesa", "aaaaaaaaaaaa"),
            ("vk-gl-cts", "cccccccccccc"),
            ("vulkan-loader", "bbbbbbbbbbbb"),
        ]
        .into_iter()
        .map(|(name, commit)| (name.to_owned(), commit.to_owned()))
        .collect(),
        cases: cases.len(),
        results: std::collections::BTreeMap::new(),
    };
    fs::write(root.join("expected/g.txt"), expected.to_text()).unwrap();
}

fn setup_error(result: Result<Conclusion, Failure>) -> String {
    match result {
        Err(Failure::Setup(message)) => message,
        other => panic!("expected a setup failure, got {other:?}"),
    }
}

#[test]
fn a_group_with_kk_debug_runs_its_cases_with_it_and_the_others_without() {
    let root = scratch("kk-debug");
    let groups = "[[group]]\nname = \"g\"\ncases = [\"dEQP-VK.g.*\"]\n[[group]]\nname = \
                  \"f\"\ncases = [\"dEQP-VK.g.*\"]\nkk_debug = \"force_icb\"\n";
    let cases = ["dEQP-VK.g.a.icb", "dEQP-VK.g.b.pass"];
    let recorded = try_execute_groups(&root, Mode::Record, &cases, PLAIN, groups).unwrap();
    assert!(
        matches!(recorded, Conclusion::Record { unstable: 0 }),
        "{recorded:?}"
    );
    let load = |group: &str| {
        Expected::load(&root.join(format!("expected/{group}.txt")), group)
            .unwrap()
            .unwrap()
    };
    let (plain, forced) = (load("g"), load("f"));
    assert_eq!(plain.status(cases[0]), Status::Fail);
    assert_eq!(forced.status(cases[0]), Status::Pass);
    assert_eq!(plain.status(cases[1]), Status::Pass);
    assert_eq!(forced.status(cases[1]), Status::Pass);
    let run = try_execute_groups(&root, Mode::Run, &cases, PLAIN, groups).unwrap();
    assert!(matches!(run, Conclusion::Run(Verdict::Match)), "{run:?}");
    for run in fs::read_dir(root.join("deqp-state/runs")).unwrap() {
        let dir = run.unwrap().path();
        assert!(dir.join("first").is_dir(), "{}", dir.display());
        assert!(
            dir.join("kk_debug-force_icb/first").is_dir(),
            "{}",
            dir.display()
        );
    }
}

#[test]
fn a_group_with_driconf_runs_its_cases_with_the_options_set() {
    let root = scratch("driconf");
    let groups = "[[group]]\nname = \"g\"\ncases = [\"dEQP-VK.g.*\"]\n[[group]]\nname = \
                  \"d\"\ncases = [\"dEQP-VK.g.*\"]\ndriconf = { \
                  kk_expose_device_local_only_memory_type = true }\n";
    let cases = ["dEQP-VK.g.a.dlo", "dEQP-VK.g.b.pass"];
    let recorded = try_execute_groups(&root, Mode::Record, &cases, PLAIN, groups).unwrap();
    assert!(
        matches!(recorded, Conclusion::Record { unstable: 0 }),
        "{recorded:?}"
    );
    let load = |group: &str| {
        Expected::load(&root.join(format!("expected/{group}.txt")), group)
            .unwrap()
            .unwrap()
    };
    let (plain, option) = (load("g"), load("d"));
    assert_eq!(plain.status(cases[0]), Status::Fail);
    assert_eq!(option.status(cases[0]), Status::Pass);
    assert_eq!(plain.status(cases[1]), Status::Pass);
    assert_eq!(option.status(cases[1]), Status::Pass);
    let run = try_execute_groups(&root, Mode::Run, &cases, PLAIN, groups).unwrap();
    assert!(matches!(run, Conclusion::Run(Verdict::Match)), "{run:?}");
    for run in fs::read_dir(root.join("deqp-state/runs")).unwrap() {
        let dir = run.unwrap().path();
        let option = dir.join("kk_expose_device_local_only_memory_type=true");
        assert!(option.join("first").is_dir(), "{}", dir.display());
        // The probe's test log keeps the memory types of each setting.
        let probe = |dir: &Path| fs::read_to_string(dir.join("probe.qpa")).unwrap();
        assert!(probe(&dir).contains("\tmemoryTypeCount = 1\n"));
        assert!(probe(&option).contains("\tmemoryTypeCount = 2\n"));
    }
}

#[test]
fn a_case_that_lost_the_device_next_to_another_counts_alone() {
    let root = scratch("isolated");
    let cases = [
        "dEQP-VK.g.a.lose",
        "dEQP-VK.g.b.victim",
        "dEQP-VK.g.c.hurt",
        "dEQP-VK.g.d.pass",
        "dEQP-VK.g.e.fail",
    ];
    let recorded = execute(&root, Mode::Record, &cases);
    assert!(
        matches!(recorded, Conclusion::Record { unstable: 0 }),
        "{recorded:?}"
    );
    assert!(root.join("state/victim.lost").exists(), "no victim lost");
    assert!(root.join("state/hurt.failed").exists(), "no case was hurt");
    assert_eq!(
        statuses(&root, &cases),
        [
            Status::Crash,
            Status::Pass,
            Status::Pass,
            Status::Pass,
            Status::Fail
        ]
    );
    let run = execute(&root, Mode::Run, &cases);
    assert!(matches!(run, Conclusion::Run(Verdict::Match)), "{run:?}");
}

#[test]
fn a_crash_next_to_others_that_does_not_come_back_alone_is_unstable() {
    let root = scratch("unstable");
    let cases = ["dEQP-VK.g.a.crowd", "dEQP-VK.g.b.pass"];
    expect_all_pass(&root, &cases);
    let run = execute(&root, Mode::Run, &cases);
    assert!(matches!(run, Conclusion::Run(Verdict::Unstable)), "{run:?}");
    fs::remove_file(root.join("state/crowd.count")).unwrap();
    let recorded = execute(&root, Mode::Record, &cases);
    assert!(
        matches!(recorded, Conclusion::Record { unstable: 1 }),
        "{recorded:?}"
    );
    assert_eq!(statuses(&root, &cases), [Status::Crash, Status::Pass]);
}

#[test]
fn a_flaky_case_is_recorded_with_its_worst_result_and_its_better_ones_do_not_gate() {
    let root = scratch("flaky");
    fs::write(
        root.join("expected/triage.txt"),
        "dEQP-VK.g.a.flip flaky  # pass, then crash\n",
    )
    .unwrap();
    let cases = ["dEQP-VK.g.a.flip", "dEQP-VK.g.b.pass"];
    let recorded = execute(&root, Mode::Record, &cases);
    assert!(
        matches!(recorded, Conclusion::Record { unstable: 0 }),
        "{recorded:?}"
    );
    assert_eq!(statuses(&root, &cases), [Status::Crash, Status::Pass]);
    let run = execute(&root, Mode::Run, &cases);
    assert!(matches!(run, Conclusion::Run(Verdict::Match)), "{run:?}");
}

#[test]
fn a_case_that_fails_now_is_a_regression() {
    let root = scratch("regression");
    let cases = ["dEQP-VK.g.a.later", "dEQP-VK.g.b.pass"];
    let recorded = execute(&root, Mode::Record, &cases);
    assert!(
        matches!(recorded, Conclusion::Record { unstable: 0 }),
        "{recorded:?}"
    );
    fs::write(root.join("state/later.fails"), "").unwrap();
    let run = execute(&root, Mode::Run, &cases);
    assert!(
        matches!(run, Conclusion::Run(Verdict::Regression)),
        "{run:?}"
    );
    assert_eq!(run.exit_code(), 1);
}

#[test]
fn a_case_that_prints_nothing_for_its_limit_is_a_stall() {
    let root = scratch("stall");
    let cases = ["dEQP-VK.g.a.hang", "dEQP-VK.g.b.pass"];
    let setup = Setup::ShortIdle;
    let recorded = try_execute(&root, Mode::Record, &cases, setup).unwrap();
    assert!(
        matches!(recorded, Conclusion::Record { unstable: 0 }),
        "{recorded:?}"
    );
    assert_eq!(statuses(&root, &cases), [Status::Stall, Status::Pass]);
}

/// The text of the first pass's log of batch 0.
fn first_batch_log(root: &Path) -> String {
    let runs = fs::read_dir(root.join("deqp-state/runs")).unwrap();
    let log = runs
        .map(|run| run.unwrap().path().join("first/batch-0.log"))
        .find(|log| log.is_file())
        .unwrap();
    fs::read_to_string(log).unwrap()
}

#[test]
fn a_process_that_crashes_after_its_last_case_crashes_that_case() {
    let root = scratch("exit-crash");
    let cases = ["dEQP-VK.g.a.pass", "dEQP-VK.g.b.pass"];
    expect_all_pass(&root, &cases);
    let run = try_execute(&root, Mode::Run, &cases, Setup::ExitCrash).unwrap();
    let text = first_batch_log(&root);
    assert!(text.contains("  Pass (Pass)"), "{text}");
    assert!(text.contains("killed by signal 11"), "{text}");
    assert!(
        matches!(run, Conclusion::Run(Verdict::Regression)),
        "{run:?}"
    );
    let recorded = try_execute(&root, Mode::Record, &cases, Setup::ExitCrash).unwrap();
    assert!(
        matches!(recorded, Conclusion::Record { unstable: 0 }),
        "{recorded:?}"
    );
    assert_eq!(statuses(&root, &cases), [Status::Crash, Status::Crash]);
}

#[test]
fn a_crash_after_the_last_case_that_does_not_come_back_alone_is_unstable() {
    let root = scratch("exit-crash-once");
    let cases = ["dEQP-VK.g.a.pass"];
    expect_all_pass(&root, &cases);
    let run = try_execute(&root, Mode::Run, &cases, Setup::ExitCrashOnce).unwrap();
    assert!(matches!(run, Conclusion::Run(Verdict::Unstable)), "{run:?}");
    fs::remove_file(root.join("state/exit.count")).unwrap();
    let recorded = try_execute(&root, Mode::Record, &cases, Setup::ExitCrashOnce).unwrap();
    assert!(
        matches!(recorded, Conclusion::Record { unstable: 1 }),
        "{recorded:?}"
    );
    assert_eq!(statuses(&root, &cases), [Status::Crash]);
}

#[test]
fn a_process_that_stalls_after_its_last_case_stalls_that_case() {
    let root = scratch("exit-hang");
    let cases = ["dEQP-VK.g.a.pass"];
    expect_all_pass(&root, &cases);
    let run = try_execute(&root, Mode::Run, &cases, Setup::ExitHang).unwrap();
    let text = first_batch_log(&root);
    assert!(text.contains("stall: no output for 3 s"), "{text}");
    assert!(
        matches!(run, Conclusion::Run(Verdict::Regression)),
        "{run:?}"
    );
}

#[test]
fn the_bundle_layout_runs_on_the_bundle_s_driver() {
    let root = scratch("bundle");
    let cases = ["dEQP-VK.g.a.pass", "dEQP-VK.g.b.fail"];
    let setup = Setup::Bundle;
    let recorded = try_execute(&root, Mode::Record, &cases, setup).unwrap();
    assert!(
        matches!(recorded, Conclusion::Record { unstable: 0 }),
        "{recorded:?}"
    );
    let text = fs::read_to_string(root.join("expected/g.txt")).unwrap();
    assert!(text.contains("# component: mesa=aaaaaaaaaaaa\n"), "{text}");
    assert!(!text.contains("dxmt"), "{text}");
    let run = try_execute(&root, Mode::Run, &cases, setup).unwrap();
    assert!(matches!(run, Conclusion::Run(Verdict::Match)), "{run:?}");
}

#[test]
fn the_probe_refuses_a_driver_outside_the_stack() {
    let root = scratch("foreign");
    let setup = Setup::ForeignDriver;
    let e = setup_error(try_execute(
        &root,
        Mode::Record,
        &["dEQP-VK.g.a.pass"],
        setup,
    ));
    assert!(e.contains("did not all run on the driver of"), "{e}");
}

#[test]
fn the_probe_refuses_a_driver_or_manifest_in_a_sibling_with_the_same_prefix() {
    let root = scratch("sibling-driver");
    let e = setup_error(try_execute(
        &root,
        Mode::Record,
        &["dEQP-VK.g.a.pass"],
        Setup::SiblingDriver,
    ));
    assert!(e.contains("did not all run on the driver of"), "{e}");
    assert!(e.contains("mesa.new/lib"), "{e}");
    let root = scratch("sibling-manifest");
    let e = setup_error(try_execute(
        &root,
        Mode::Record,
        &["dEQP-VK.g.a.pass"],
        Setup::SiblingManifest,
    ));
    assert!(e.contains("did not take its drivers from"), "{e}");
    assert!(e.contains("icd.d.old"), "{e}");
}

#[test]
fn a_device_that_does_not_work_again_stops_the_run() {
    let root = scratch("recover");
    let setup = Setup::CanaryFails;
    let e = setup_error(try_execute(
        &root,
        Mode::Record,
        &["dEQP-VK.g.a.lose", "dEQP-VK.g.b.pass"],
        setup,
    ));
    assert!(e.contains("the device did not work again"), "{e}");
}

#[test]
fn a_process_that_runs_nothing_stops_the_run() {
    let root = scratch("silent");
    let e = setup_error(try_execute(
        &root,
        Mode::Record,
        &["dEQP-VK.g.a.silent"],
        PLAIN,
    ));
    assert!(e.contains("without running any of its 1 cases"), "{e}");
}

#[test]
fn a_new_validation_message_fails_the_run_and_a_known_one_does_not() {
    let root = scratch("validation");
    let cases = ["dEQP-VK.g.a.vuid", "dEQP-VK.g.b.pass"];
    expect_all_pass(&root, &cases);
    let run = try_execute(&root, Mode::Run, &cases, Setup::Validation).unwrap();
    assert!(
        matches!(
            run,
            Conclusion::Validated {
                verdict: Verdict::Match,
                new: 1
            }
        ),
        "{run:?}"
    );
    assert_eq!(run.exit_code(), 1);
    let runs: Vec<PathBuf> = fs::read_dir(root.join("deqp-state/runs"))
        .unwrap()
        .map(|run| run.unwrap().path())
        .collect();
    let detail = fs::read_to_string(runs[0].join("validation-messages.txt")).unwrap();
    assert!(
        detail.starts_with("new error VUID-vkCmdDraw-None-08600 deqp-vk dEQP-VK.g.a.vuid: 1 times"),
        "{detail}"
    );
    fs::write(
        root.join("expected/validation.txt"),
        "dEQP-VK.g.* VUID-vkCmdDraw-None-08600 issue=9\n",
    )
    .unwrap();
    let run = try_execute(&root, Mode::Run, &cases, Setup::Validation).unwrap();
    assert!(
        matches!(
            run,
            Conclusion::Validated {
                verdict: Verdict::Match,
                new: 0
            }
        ),
        "{run:?}"
    );
    assert_eq!(run.exit_code(), 0);
}

#[test]
fn an_instance_without_the_validation_layer_stops_the_run() {
    let root = scratch("no-layer");
    let cases = ["dEQP-VK.g.a.pass"];
    expect_all_pass(&root, &cases);
    let e = setup_error(try_execute(&root, Mode::Run, &cases, Setup::NoLayer));
    assert!(e.contains("ran without VK_LAYER_KHRONOS_validation"), "{e}");
}

#[test]
fn record_refuses_the_validation_layers() {
    let root = scratch("record-validation");
    let e = setup_error(try_execute(
        &root,
        Mode::Record,
        &["dEQP-VK.g.a.pass"],
        Setup::Validation,
    ));
    assert!(e.contains("record takes no --validation"), "{e}");
}

#[test]
fn an_interrupted_run_stops_with_the_interrupt() {
    let root = scratch("interrupted");
    let setup = Setup::Stopped;
    let result = try_execute(&root, Mode::Record, &["dEQP-VK.g.a.pass"], setup);
    assert!(matches!(result, Err(Failure::Interrupted)), "{result:?}");
    assert_eq!(Failure::Interrupted.exit_code(), 130);
}
