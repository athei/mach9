use objc2::runtime::AnyObject;
use objc2_foundation::NSDictionary;

use super::*;
use crate::scratch::Scratch;

/// The root entry's lines of `ioreg -n Root -d1`, cut down; the nested
/// dictionaries spell their keys without spaces around `=`.
const UNLOCKED: &str = r#"+-o Root  <class IORegistryEntry, id 0x100000100, retain 46>
    {
      "IOKitBuildVersion" = "Darwin Kernel Version 27.2.0"
      "IOConsoleLocked" = No
      "IOConsoleUsers" = ({"kCGSSessionOnConsoleKey"=Yes,"kCGSessionLoginDoneKey"=Yes})
    }
"#;

#[test]
fn the_lock_state_is_the_root_entrys_line() {
    assert_eq!(console_locked(UNLOCKED), Some(false));
    let locked = UNLOCKED.replace("\"IOConsoleLocked\" = No", "\"IOConsoleLocked\" = Yes");
    assert_eq!(console_locked(&locked), Some(true));
}

#[test]
fn no_lock_line_or_another_value_is_no_state() {
    let without = UNLOCKED.replace("      \"IOConsoleLocked\" = No\n", "");
    assert!(!without.contains("IOConsoleLocked"));
    assert_eq!(console_locked(&without), None);
    // A nested dictionary's key does not count.
    assert_eq!(
        console_locked("      \"IOConsoleUsers\" = ({\"IOConsoleLocked\"=Yes})\n"),
        None
    );
    assert_eq!(console_locked("      \"IOConsoleLocked\" = Maybe\n"), None);
}

#[test]
fn a_request_is_answered_only_for_another_process_of_the_prefix() {
    let prefix = "/root/build/conformance/prefix";
    assert!(answers(812, prefix, 100, prefix));
    assert!(!answers(100, prefix, 100, prefix), "the runner itself");
    assert!(!answers(0, prefix, 100, prefix), "no pid");
    assert!(!answers(-1, prefix, 100, prefix), "no pid");
    assert!(
        !answers(812, "/Users/me/.wine", 100, prefix),
        "another prefix"
    );
    assert!(!answers(812, "", 100, prefix), "no prefix");
}

#[test]
fn a_process_is_the_bundles_when_its_executable_lies_in_it() {
    let bundle = Path::new("/root/dist/wine");
    assert!(in_bundle(
        Path::new("/root/dist/wine/wine.app/Contents/MacOS/wine"),
        bundle
    ));
    assert!(!in_bundle(Path::new("/root/dist/wine2/bin/wine"), bundle));
    assert!(!in_bundle(
        Path::new("/System/Applications/Utilities/Terminal.app/Contents/MacOS/Terminal"),
        bundle
    ));
}

#[test]
fn an_active_runner_hands_over_a_pending_request_and_else_waits() {
    for front in [Front::Runner, Front::Bundle, Front::Other, Front::None] {
        assert_eq!(
            next_step(true, true, front, true),
            Step::HandOver,
            "{front:?}"
        );
        assert_eq!(next_step(true, true, front, false), Step::Wait, "{front:?}");
    }
}

#[test]
fn an_inactive_runner_takes_the_activation_from_any_other_application() {
    for pending in [false, true] {
        assert_eq!(next_step(true, false, Front::Other, pending), Step::Take);
        assert_eq!(next_step(true, false, Front::None, pending), Step::Take);
    }
}

/// Another runner and its test processes are [`Front::Other`]. The one
/// without the claim leaves them alone, so only one of the two ever takes.
#[test]
fn a_runner_without_the_claim_leaves_another_runner_alone() {
    for front in [Front::Runner, Front::Bundle, Front::Other, Front::None] {
        for active in [false, true] {
            assert_eq!(next_step(false, active, front, false), Step::Wait);
            assert_eq!(next_step(false, active, front, true), Step::Drop);
        }
    }
}

/// Each change of the active application is an event, and a turn ends at
/// the first event: 5000 turns in a second take five times.
#[test]
fn a_burst_of_events_takes_the_activation_once_per_pause() {
    let start = Instant::now();
    let mut pace = Pace::default();
    let mut steps = |step| {
        (0..5000)
            .filter(|turn| pace.allows(step, start + Duration::from_micros(turn * 200)))
            .count()
    };
    assert_eq!(steps(Step::Take), 5);
    assert_eq!(steps(Step::HandOver), 5, "a hand-over has its own pause");
    assert_eq!(steps(Step::Wait), 5000);
    assert_eq!(steps(Step::Drop), 5000);
}

#[test]
fn a_hand_over_may_follow_a_take_at_once() {
    let now = Instant::now();
    let mut pace = Pace::default();
    assert!(pace.allows(Step::Take, now));
    assert!(pace.allows(Step::HandOver, now));
    assert!(!pace.allows(Step::Take, now + PAUSE / 2));
    assert!(pace.allows(Step::Take, now + PAUSE));
}

/// The main thread of a runner in the claim tests, until `done`: it finds
/// the runner active as soon as it has the claim. After ten seconds it sets
/// `stop`, so that runners that wait for each other fail the test.
fn main_thread(shared: &Shared, done: &AtomicBool, stop: &AtomicBool) {
    let end = Instant::now() + Duration::from_secs(10);
    while !done.load(Ordering::SeqCst) {
        if Instant::now() >= end {
            stop.store(true, Ordering::SeqCst);
            return;
        }
        let held = shared.held.load(Ordering::SeqCst);
        shared.ready.store(held, Ordering::SeqCst);
        thread::sleep(Duration::from_millis(1));
    }
}

#[test]
fn one_runner_keeps_the_claim_from_start_to_end() {
    let scratch = Scratch::new("activation", "one");
    let files = scratch.join("claim");
    let stop = AtomicBool::new(false);
    let done = AtomicBool::new(false);
    let mut one = Claim::open(&files).unwrap();
    let shared = Arc::clone(&one.shared);
    assert!(one.is_held());
    thread::scope(|scope| {
        scope.spawn(|| main_thread(&shared, &done, &stop));
        for needs in [false, true, true, false] {
            one.before_test(needs, &stop).unwrap();
            assert!(one.is_held());
        }
        done.store(true, Ordering::SeqCst);
    });
    assert_eq!(shared.without.load(Ordering::SeqCst), 0);
}

/// Having the claim is not enough: the runner may have it without being
/// active yet, or have lost the activation since the last turn.
#[test]
fn a_test_that_needs_the_activation_waits_until_the_runner_is_active() {
    let scratch = Scratch::new("activation", "active");
    let stop = AtomicBool::new(false);
    let mut one = Claim::open(&scratch.join("claim")).unwrap();
    let shared = Arc::clone(&one.shared);
    assert!(one.is_held());
    shared.ready.store(true, Ordering::SeqCst);
    thread::scope(|scope| {
        let waiting = scope.spawn(|| {
            let start = Instant::now();
            one.before_test(true, &stop).unwrap();
            (start.elapsed(), one.waited())
        });
        let end = Instant::now() + Duration::from_secs(10);
        while shared.ready.load(Ordering::SeqCst) && Instant::now() < end {
            thread::sleep(Duration::from_millis(1));
        }
        assert!(
            !shared.ready.load(Ordering::SeqCst),
            "an earlier turn does not count"
        );
        assert!(!waiting.is_finished(), "no turn has found it active");
        shared.ready.store(true, Ordering::SeqCst);
        let (took, waited) = waiting.join().unwrap();
        assert!(took < START_LIMIT);
        assert!(waited > Duration::ZERO && waited <= took);
    });
}

/// `/tmp` is everyone's: a link there must not empty the file it names.
#[test]
fn the_claim_follows_no_link() {
    let scratch = Scratch::new("activation", "link");
    let target = scratch.join("target");
    std::fs::write(&target, "kept").unwrap();
    std::os::unix::fs::symlink(&target, scratch.join("claim.held")).unwrap();
    assert!(matches!(
        Claim::open(&scratch.join("claim")),
        Err(Failure::Setup(_))
    ));
    assert_eq!(std::fs::read_to_string(&target).unwrap(), "kept");
}

#[test]
fn a_second_runner_starts_without_the_claim_and_has_it_after_the_first() {
    let scratch = Scratch::new("activation", "second");
    let files = scratch.join("claim");
    let stop = AtomicBool::new(false);
    let mut one = Claim::open(&files).unwrap();
    let mut two = Claim::open(&files).unwrap();
    assert!(!two.is_held());
    one.before_test(false, &stop).unwrap();
    two.before_test(false, &stop).unwrap();
    assert!(one.is_held() && !two.is_held());
    assert_eq!(two.shared.without.load(Ordering::SeqCst), 1);
    drop(one);
    two.before_test(false, &stop).unwrap();
    assert!(two.is_held());
    assert_eq!(two.shared.without.load(Ordering::SeqCst), 1);
}

/// The first runner keeps the claim through its test process and lets go
/// before the next; the second keeps it as long as its tests need it.
#[test]
fn a_test_that_needs_the_activation_waits_for_the_other_runners_process() {
    let scratch = Scratch::new("activation", "needs");
    let files = scratch.join("claim");
    let stop = AtomicBool::new(false);
    let done = AtomicBool::new(false);
    let mut one = Claim::open(&files).unwrap();
    let mut two = Claim::open(&files).unwrap();
    let shared = Arc::clone(&two.shared);
    let probe = File::create(files.with_extension("wanted")).unwrap();
    thread::scope(|scope| {
        let waiting = scope.spawn(|| {
            two.before_test(true, &stop).unwrap();
            two
        });
        scope.spawn(|| main_thread(&shared, &done, &stop));
        while !stop.load(Ordering::SeqCst) && probe.try_lock_shared().is_ok() {
            probe.unlock().unwrap();
            thread::sleep(Duration::from_millis(1));
        }
        assert!(one.is_held(), "its test process still runs");
        assert!(!shared.held.load(Ordering::SeqCst));
        one.before_test(false, &stop).unwrap();
        assert!(!one.is_held());
        let mut two = waiting.join().unwrap();
        assert!(two.is_held());
        done.store(true, Ordering::SeqCst);
        one.before_test(false, &stop).unwrap();
        assert!(!one.is_held(), "the second still needs it");
        two.before_test(false, &stop).unwrap();
        assert!(two.is_held(), "nobody else wants it");
    });
}

/// Both need the activation: the one that has the claim and finds the other
/// waiting lets go instead of waiting with it.
#[test]
fn two_runners_that_need_the_activation_do_not_wait_for_each_other() {
    let scratch = Scratch::new("activation", "both");
    let files = scratch.join("claim");
    let stop = AtomicBool::new(false);
    let one = Claim::open(&files).unwrap();
    let two = Claim::open(&files).unwrap();
    let running = AtomicUsize::new(0);
    thread::scope(|scope| {
        for mut claim in [one, two] {
            let (stop, running) = (&stop, &running);
            scope.spawn(move || {
                let shared = Arc::clone(&claim.shared);
                let done = AtomicBool::new(false);
                thread::scope(|scope| {
                    scope.spawn(|| main_thread(&shared, &done, stop));
                    for needs in [true, true, false, true] {
                        claim.before_test(needs, stop).unwrap();
                        if needs {
                            assert!(claim.is_held());
                            assert_eq!(running.fetch_add(1, Ordering::SeqCst), 0);
                            thread::sleep(Duration::from_millis(5));
                            running.fetch_sub(1, Ordering::SeqCst);
                        }
                    }
                    drop(claim);
                    done.store(true, Ordering::SeqCst);
                });
            });
        }
    });
}

#[test]
fn a_stop_request_ends_the_wait_for_the_claim() {
    let scratch = Scratch::new("activation", "stop");
    let files = scratch.join("claim");
    let _one = Claim::open(&files).unwrap();
    let mut two = Claim::open(&files).unwrap();
    let stopped = two.before_test(true, &AtomicBool::new(true));
    assert!(matches!(stopped, Err(Failure::Interrupted)));
}

#[test]
fn the_summary_warns_when_the_runner_took_the_activation_back_too_often() {
    assert_eq!(
        summary(419, 419, 0),
        "conformance: handed the activation to 419 Wine processes, took it back 419 times"
    );
    assert_eq!(
        summary(0, 3, 12),
        "conformance: handed the activation to 0 Wine processes, took it back 3 times; another \
         conformance run had it for 12 test processes of this run"
    );
    assert!(!summary(1, 12, 0).contains("warning"));
    assert!(summary(1, 13, 0).contains("\nconformance: warning: "));
    assert!(!summary(108, 116, 0).contains("warning"));
    assert!(summary(263, 8060, 0).contains("warning"));
}

/// While a Wine process of the bundle is active, it answers the requests
/// itself.
#[test]
fn an_inactive_runner_leaves_an_active_wine_process_alone() {
    assert_eq!(next_step(true, false, Front::Bundle, false), Step::Wait);
    assert_eq!(next_step(true, false, Front::Bundle, true), Step::Drop);
}

/// Frontmost but not active: between a take-back and the activation, or
/// while a hand-over completes. A request from then waits for the turn
/// that finds the runner active, or a Wine process frontmost.
#[test]
fn a_frontmost_inactive_runner_keeps_a_request() {
    assert_eq!(next_step(true, false, Front::Runner, false), Step::Wait);
    assert_eq!(next_step(true, false, Front::Runner, true), Step::Wait);
    assert_eq!(next_step(true, true, Front::Runner, true), Step::HandOver);
}

#[test]
fn ctrl_c_and_command_q_stop_the_run() {
    let control = NSEventModifierFlags::Control;
    let command = NSEventModifierFlags::Command;
    assert!(stops_run(control, "c"));
    assert!(stops_run(command, "q"));
    assert!(!stops_run(command, "c"), "copy");
    assert!(!stops_run(control, "q"));
    assert!(!stops_run(command | NSEventModifierFlags::Option, "q"));
    assert!(!stops_run(NSEventModifierFlags::empty(), "c"));
    assert!(!stops_run(control, "x"));
}

/// A `WineAppWillActivateNotification` as winemac posts it, with `info` as
/// its user info.
fn note(info: &[(&NSString, &AnyObject)]) -> Retained<NSNotification> {
    let keys: Vec<&NSString> = info.iter().map(|(key, _)| *key).collect();
    let values: Vec<&AnyObject> = info.iter().map(|(_, value)| *value).collect();
    let info = NSDictionary::<NSString, AnyObject>::from_slices(&keys, &values);
    // SAFETY: a dictionary with string keys is one with object keys; the
    // notification only reads it.
    let info = unsafe { Retained::cast_unchecked::<NSDictionary>(info) };
    // SAFETY: the name is a string, the object is none and the user info a
    // dictionary, the types `notificationWithName:object:userInfo:` takes.
    unsafe {
        NSNotification::notificationWithName_object_userInfo(
            ns_string!("WineAppWillActivateNotification"),
            None,
            Some(&info),
        )
    }
}

#[test]
fn a_request_has_the_pid_and_the_prefix() {
    let pid = NSNumber::new_i32(812);
    let prefix = ns_string!("/root/build/conformance/prefix");
    let config = ns_string!("");
    let full = note(&[
        (ns_string!("ActivatingAppPID"), &pid),
        (ns_string!("ActivatingAppPrefix"), prefix),
        (ns_string!("ActivatingAppConfigDir"), config),
    ]);
    assert_eq!(
        request(&full),
        Some((812, String::from("/root/build/conformance/prefix")))
    );
}

#[test]
fn a_request_without_a_key_or_of_another_type_is_none() {
    let pid = NSNumber::new_i32(812);
    let prefix = ns_string!("/root/build/conformance/prefix");
    let without_pid = note(&[(ns_string!("ActivatingAppPrefix"), prefix)]);
    assert_eq!(request(&without_pid), None);
    let without_prefix = note(&[(ns_string!("ActivatingAppPID"), &pid)]);
    assert_eq!(request(&without_prefix), None);
    let pid_as_string = note(&[
        (ns_string!("ActivatingAppPID"), ns_string!("812")),
        (ns_string!("ActivatingAppPrefix"), prefix),
    ]);
    assert_eq!(request(&pid_as_string), None);
    let prefix_as_number = note(&[
        (ns_string!("ActivatingAppPID"), &pid),
        (ns_string!("ActivatingAppPrefix"), &pid),
    ]);
    assert_eq!(request(&prefix_as_number), None);
    // SAFETY: as in `note`, without user info.
    let bare = unsafe {
        NSNotification::notificationWithName_object_userInfo(
            ns_string!("WineAppWillActivateNotification"),
            None,
            None,
        )
    };
    assert_eq!(request(&bare), None);
}
