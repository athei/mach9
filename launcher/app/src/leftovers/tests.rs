use std::{
    cell::Cell,
    collections::VecDeque,
    process::{Command, Stdio},
};

use super::*;

/// The process that sweeps in the tests.
const OWN: libc::pid_t = 10;

/// The coalition [`OWN`] is in, one of the app's.
const OWN_COALITION: u64 = 100;

/// Another coalition of the app: an earlier start.
const EARLIER: u64 = 90;

/// A coalition of another app.
const FOREIGN: u64 = 7;

/// What a sweep that ends nothing has killed.
const NOBODY: [libc::pid_t; 0] = [];

const fn live(pid: libc::pid_t, coalition: u64) -> Process {
    Process {
        pid,
        coalition,
        helper: None,
    }
}

/// A helper whose responsible process is `responsible`.
fn helper_of(pid: libc::pid_t, coalition: u64, responsible: libc::pid_t) -> Process {
    Process {
        pid,
        coalition,
        helper: Some(Helper {
            version: pid * 1000,
            responsible,
            name: String::from("MTLCompilerService"),
        }),
    }
}

/// A helper as macOS shows it once the process it was started for has ended.
fn left(pid: libc::pid_t, coalition: u64) -> Process {
    helper_of(pid, coalition, pid)
}

/// A system made of process lists: each look takes the next one, and the
/// last one stays.
struct Fake {
    lists: VecDeque<io::Result<Vec<Process>>>,
    /// What each kill returns, `Ok(true)` when it runs out.
    kills: VecDeque<io::Result<bool>>,
    killed: Vec<libc::pid_t>,
    asked: Vec<u64>,
    /// The app's coalitions.
    app: Vec<u64>,
    /// The processes that run the launcher, the log pumps among them.
    launchers: Vec<libc::pid_t>,
}

impl Fake {
    fn new(lists: impl IntoIterator<Item = Vec<Process>>) -> Self {
        Self {
            lists: lists.into_iter().map(Ok).collect(),
            kills: VecDeque::new(),
            killed: Vec::new(),
            asked: Vec::new(),
            app: vec![OWN_COALITION, EARLIER],
            launchers: vec![OWN],
        }
    }

    fn sweep(&mut self, sweeper: Sweeper) -> Sweep {
        sweep(self, OWN, sweeper).unwrap()
    }
}

impl System for Fake {
    fn processes(&mut self) -> io::Result<Vec<Process>> {
        if self.lists.len() > 1 {
            return self.lists.pop_front().unwrap();
        }
        match self.lists.front().unwrap() {
            Ok(list) => Ok(list
                .iter()
                .filter(|process| !self.killed.contains(&process.pid))
                .cloned()
                .collect()),
            Err(e) => Err(io::Error::new(e.kind(), e.to_string())),
        }
    }

    fn is_app(&mut self, coalition: u64) -> bool {
        self.asked.push(coalition);
        self.app.contains(&coalition)
    }

    fn runs_launcher(&mut self, pid: libc::pid_t) -> bool {
        self.launchers.contains(&pid)
    }

    fn kill(&mut self, helper: &Process) -> io::Result<bool> {
        let outcome = self.kills.pop_front().unwrap_or(Ok(true));
        if matches!(outcome, Ok(true)) {
            self.killed.push(helper.pid);
        }
        outcome
    }
}

/// A clock that moves only when it is slept on.
struct FakeClock {
    now: Instant,
    slept: Duration,
}

impl FakeClock {
    fn new() -> Self {
        Self {
            now: Instant::now(),
            slept: Duration::ZERO,
        }
    }
}

impl Clock for FakeClock {
    fn now(&self) -> Instant {
        self.now + self.slept
    }

    fn sleep(&mut self, time: Duration) {
        self.slept += time;
    }
}

#[test]
fn the_pump_ends_what_its_game_and_earlier_starts_left() {
    let mut mac = Fake::new([vec![
        live(OWN, OWN_COALITION),
        left(20, OWN_COALITION),
        left(21, OWN_COALITION),
        left(22, EARLIER),
    ]]);
    let swept = mac.sweep(Sweeper::Pump);
    // By coalition, the earlier one first.
    assert_eq!(mac.killed, [22, 20, 21]);
    assert_eq!(swept.ended.len(), 3);
    assert!(!swept.busy);
}

#[test]
fn a_start_ends_what_earlier_starts_left() {
    let mut mac = Fake::new([vec![live(OWN, OWN_COALITION), left(20, EARLIER)]]);
    assert_eq!(mac.sweep(Sweeper::Launcher).ended, [left(20, EARLIER)]);
    assert_eq!(mac.killed, [20]);
}

/// The launcher that starts is a live process and can have helpers: neither
/// its own nor one that looks left is ended in its coalition.
#[test]
fn a_start_leaves_its_own_coalition_alone() {
    let mut mac = Fake::new([vec![
        live(OWN, OWN_COALITION),
        helper_of(20, OWN_COALITION, OWN),
        left(21, OWN_COALITION),
    ]]);
    assert_eq!(mac.sweep(Sweeper::Launcher), Sweep::default());
    assert_eq!(mac.killed, NOBODY);
}

/// Any live process protects its coalition: a game, a second one, the
/// wineserver, the pump of another start.
#[test]
fn a_live_process_protects_every_helper_of_its_coalition() {
    for sweeper in [Sweeper::Pump, Sweeper::Launcher] {
        let mut mac = Fake::new([vec![
            live(OWN, OWN_COALITION),
            live(30, EARLIER),
            left(20, EARLIER),
            helper_of(21, EARLIER, 30),
        ]]);
        let swept = mac.sweep(sweeper);
        assert_eq!(swept.busy, sweeper == Sweeper::Pump);
        assert_eq!(mac.killed, NOBODY, "{sweeper:?}");
    }
}

/// The second game's coalition is left alone, the ended one's is not.
#[test]
fn a_running_game_does_not_protect_another_start() {
    let mut mac = Fake::new([vec![
        live(OWN, OWN_COALITION),
        left(20, OWN_COALITION),
        live(30, EARLIER),
        helper_of(21, EARLIER, 30),
    ]]);
    let swept = mac.sweep(Sweeper::Pump);
    assert_eq!(mac.killed, [20]);
    assert!(swept.busy);
}

/// Two games started separately: the pump of the one that ends first does not
/// stay for the other, which has a pump of its own.
#[test]
fn a_pump_does_not_wait_for_a_game_with_a_pump_of_its_own() {
    let mut mac = Fake::new([vec![
        live(OWN, OWN_COALITION),
        left(20, OWN_COALITION),
        live(30, EARLIER),
        live(31, EARLIER),
        helper_of(21, EARLIER, 30),
    ]]);
    mac.launchers.push(31);
    let mut clock = FakeClock::new();
    assert!(sweep_until_quiet(&mut mac, OWN, || false, &mut clock, |_| ()).unwrap());
    assert_eq!(mac.killed, [20]);
    assert_eq!(clock.slept, SWEEP_INTERVAL);
}

/// Every pump runs in a coalition of the app. When launchd says otherwise,
/// its answers cannot be relied on, and nothing is ended.
#[test]
fn a_pump_whose_own_coalition_is_not_the_apps_reports_it() {
    let mut mac = Fake::new([vec![
        live(OWN, OWN_COALITION),
        left(20, OWN_COALITION),
        left(21, EARLIER),
    ]]);
    mac.app = vec![EARLIER];
    assert!(sweep(&mut mac, OWN, Sweeper::Pump).is_err());
    assert_eq!(mac.killed, NOBODY);
}

/// The Dock's plug-in host looks like a left helper in all but its
/// coalition, which is the Dock's.
#[test]
fn another_apps_coalition_is_left_alone() {
    let mut mac = Fake::new([vec![live(OWN, OWN_COALITION), left(20, FOREIGN)]]);
    assert_eq!(mac.sweep(Sweeper::Pump), Sweep::default());
    assert_eq!(mac.sweep(Sweeper::Launcher), Sweep::default());
    assert_eq!(mac.killed, NOBODY);
}

/// Launchd is asked about a coalition only when the answer matters, for a
/// start once nothing but left helpers is in it.
#[test]
fn a_start_asks_only_about_coalitions_of_left_helpers() {
    let mut mac = Fake::new([vec![
        live(OWN, OWN_COALITION),
        live(20, 1),
        live(21, 2),
        helper_of(23, 2, 21),
        left(22, FOREIGN),
    ]]);
    mac.sweep(Sweeper::Launcher);
    assert_eq!(mac.asked, [FOREIGN]);
}

/// macOS names a process that still runs as responsible, although no other
/// member of the coalition is known.
#[test]
fn a_helper_with_a_responsible_process_is_left_alone() {
    let mut mac = Fake::new([vec![
        live(OWN, OWN_COALITION),
        left(20, EARLIER),
        helper_of(21, EARLIER, 30),
    ]]);
    assert!(mac.sweep(Sweeper::Pump).busy);
    assert_eq!(mac.sweep(Sweeper::Launcher), Sweep::default());
    assert_eq!(mac.killed, NOBODY);
}

/// A list can miss a process that started while it was made, such as one
/// from Wine's double fork.
#[test]
fn a_live_process_in_the_second_list_protects_the_helpers() {
    let helpers = vec![live(OWN, OWN_COALITION), left(20, EARLIER)];
    let mut with_game = helpers.clone();
    with_game.push(live(30, EARLIER));
    let mut mac = Fake::new([helpers, with_game]);
    let swept = mac.sweep(Sweeper::Pump);
    assert_eq!(mac.killed, NOBODY);
    assert!(swept.busy);
}

/// Between the lists the helper ended, and its pid went to another helper.
#[test]
fn a_pid_in_other_hands_in_the_second_list_is_left_alone() {
    let mut reused = left(20, EARLIER);
    if let Some(helper) = &mut reused.helper {
        helper.version += 1;
    }
    let own = live(OWN, OWN_COALITION);
    let mut mac = Fake::new([vec![own.clone(), left(20, EARLIER)], vec![own, reused]]);
    assert_eq!(mac.sweep(Sweeper::Launcher), Sweep::default());
    assert_eq!(mac.killed, NOBODY);
}

#[test]
fn a_failed_list_ends_nothing() {
    let list = || vec![live(OWN, OWN_COALITION), left(20, EARLIER)];
    let failed = || Err(io::Error::other("no list"));
    for lists in [vec![failed()], vec![Ok(list()), failed()]] {
        let mut mac = Fake::new([]);
        mac.lists = lists.into();
        assert!(sweep(&mut mac, OWN, Sweeper::Launcher).is_err());
        assert_eq!(mac.killed, NOBODY);
    }
}

#[test]
fn a_helper_that_ended_by_itself_is_not_reported() {
    let mut mac = Fake::new([vec![left(20, EARLIER), left(21, EARLIER)]]);
    mac.kills = [Ok(false), Ok(true)].into();
    assert_eq!(mac.sweep(Sweeper::Launcher).ended, [left(21, EARLIER)]);
}

/// The wineserver stays for a while after the game. The pump waits for it,
/// ends the helpers once it is gone, and looks again before it exits.
#[test]
fn the_pump_waits_for_the_session_to_end() {
    let own = live(OWN, OWN_COALITION);
    let session = vec![
        own.clone(),
        live(30, OWN_COALITION),
        left(20, OWN_COALITION),
    ];
    let after = vec![own, left(20, OWN_COALITION)];
    let mut mac = Fake::new([session.clone(), session, after]);
    let mut clock = FakeClock::new();
    let mut reported = Vec::new();
    sweep_until_quiet(
        &mut mac,
        OWN,
        || false,
        &mut clock,
        |ended| {
            reported.extend_from_slice(ended);
        },
    )
    .unwrap();
    assert_eq!(reported, [left(20, OWN_COALITION)]);
    assert_eq!(clock.slept, 3 * SWEEP_INTERVAL);
}

/// A clock that also tells the SIGTERM check of [`stays`] what time it is.
struct SharedClock<'a>(FakeClock, &'a Cell<Duration>);
impl Clock for SharedClock<'_> {
    fn now(&self) -> Instant {
        self.0.now()
    }
    fn sleep(&mut self, time: Duration) {
        self.0.sleep(time);
        self.1.set(self.0.slept);
    }
}

/// How long the pump stays for a session that does not end, with
/// `sigterm_at` the time SIGTERM comes, if it does.
fn stays(sigterm_at: Option<Duration>) -> Duration {
    let mut mac = Fake::new([vec![
        live(OWN, OWN_COALITION),
        live(30, OWN_COALITION),
        left(20, OWN_COALITION),
    ]]);
    let slept = Cell::new(Duration::ZERO);
    let mut clock = SharedClock(FakeClock::new(), &slept);
    let got_sigterm = || sigterm_at.is_some_and(|at| slept.get() >= at);
    assert!(!sweep_until_quiet(&mut mac, OWN, got_sigterm, &mut clock, |_| ()).unwrap());
    assert_eq!(mac.killed, NOBODY);
    slept.get()
}

#[test]
fn the_pump_gives_up_on_a_session_that_does_not_end() {
    assert_eq!(stays(None), SESSION_WAIT);
}

#[test]
fn sigterm_shortens_the_wait_of_the_pump() {
    assert_eq!(stays(Some(Duration::ZERO)), SIGTERM_WAIT);
    let late = Duration::from_secs(20);
    assert_eq!(stays(Some(late)), late + SIGTERM_WAIT);
    // It never makes the wait longer.
    let end = SESSION_WAIT.checked_sub(Duration::from_secs(1)).unwrap();
    assert_eq!(stays(Some(end)), SESSION_WAIT);
}

#[test]
fn only_services_of_the_system_volume_are_helpers() {
    let name = |path: &str| system_service_name(Path::new(path));
    let frameworks = "/System/Library/Frameworks";
    assert_eq!(
        name(&format!(
            "{frameworks}/Metal.framework/Versions/A/XPCServices/MTLCompilerService.xpc/\
             Contents/MacOS/MTLCompilerService"
        ))
        .as_deref(),
        Some("MTLCompilerService")
    );
    for other in [
        // Sparkle's, and any other an app brings.
        "/Applications/Mach9.app/Contents/Frameworks/Sparkle.framework/Versions/B/XPCServices/\
         Downloader.xpc/Contents/MacOS/Downloader",
        "/System/Volumes/Data/Users/me/Fake.xpc/Contents/MacOS/Fake",
        "/System/Applications/Calculator.app/Contents/MacOS/Calculator",
        "/System/Library/CoreServices/launchservicesd",
        "/Systems/A.xpc/Contents/MacOS/A",
        "/System/Library/A.xpc/Contents/Helpers/A",
    ] {
        assert_eq!(name(other), None, "{other}");
    }
}

/// The layouts of the kernel's structures: `proc_pidinfo` fills exactly the
/// given size, and the version is the one the audit token of a process
/// holds.
#[test]
fn reads_this_process_from_the_kernel() {
    let own = own_pid();
    let coalition = pid_info::<CoalitionInfo>(own, PROC_PIDCOALITIONINFO)
        .unwrap()
        .unwrap()
        .ids[0];
    assert_ne!(coalition, 0);
    let mut mac = Mac::new("app.mach9.test").unwrap();
    let processes = mac.processes().unwrap();
    let found = processes.iter().find(|process| process.pid == own);
    assert_eq!(found, Some(&live(own, coalition)));
    assert!(!mac.is_app(coalition));
}

/// The kernel takes the signal for a pid only with its version.
#[test]
fn a_signal_to_a_stale_pid_reaches_nobody() {
    let mut child = Command::new("/bin/sleep")
        .arg("30")
        .stdin(Stdio::null())
        .spawn()
        .unwrap();
    let pid = libc::pid_t::try_from(child.id()).unwrap();
    // The version changes with the exec, which spawn has waited for.
    let version = pid_version(pid).unwrap();
    let mut process = left(pid, EARLIER);
    let mut kill_with = |version| {
        process.helper.as_mut().unwrap().version = version;
        Mac::new("app.mach9.test").unwrap().kill(&process).unwrap()
    };
    assert!(!kill_with(version - 1));
    assert!(child.try_wait().unwrap().is_none());
    assert!(kill_with(version));
    child.wait().unwrap();
    assert!(!kill_with(version));
}

unsafe extern "C" {
    // `xpc/xpc.h` and `xpc/connection.h`.
    fn xpc_connection_create(name: *const c_char, queue: *mut c_void) -> *mut c_void;
    fn xpc_connection_set_event_handler(
        connection: *mut c_void,
        handler: &block2::Block<dyn Fn(*mut c_void)>,
    );
    fn xpc_connection_resume(connection: *mut c_void);
    fn xpc_connection_send_message(connection: *mut c_void, message: *mut c_void);
    fn xpc_dictionary_create(
        keys: *const *const c_char,
        values: *const *mut c_void,
        count: usize,
    ) -> *mut c_void;
}

/// The pid of the service `name` in this process's launchd domain, once it
/// runs. From the domain's description, since the service answers no message
/// that would tell its pid.
fn service_pid(name: &str) -> Option<libc::pid_t> {
    let domain = Command::new("/bin/launchctl")
        .args(["print", &format!("pid/{}", own_pid())])
        .output()
        .unwrap();
    String::from_utf8_lossy(&domain.stdout)
        .lines()
        .filter_map(|line| {
            let mut words = line.split_whitespace();
            let pid = words.next()?.parse().ok()?;
            (words.nth(1)? == name).then_some(pid)
        })
        .find(|&pid| pid > 0)
}

/// Whether this is a login session, without which launchd may start none of
/// the services of one. Otherwise says that `test` is skipped, straight to
/// stderr, since the harness hides what a passing test prints.
fn has_login_session(test: &str) -> bool {
    let manager = Command::new("/bin/launchctl")
        .arg("managername")
        .output()
        .unwrap();
    let manager = String::from_utf8_lossy(&manager.stdout).trim().to_owned();
    if manager == "Aqua" {
        return true;
    }
    let reason = format!("{test}: no login session (launchctl managername: {manager})");
    let mut stderr = io::stderr();
    writeln!(stderr, "\nSKIP: {reason}").unwrap();
    if std::env::var_os("GITHUB_ACTIONS").is_some() {
        writeln!(stderr, "::warning title=leftovers tests::skipped: {reason}").unwrap();
    }
    false
}

/// A real service that launchd starts for this process, as it does for a
/// game: it is recognised, this process protects it, and the signal ends it.
#[test]
fn a_real_service_is_a_helper_of_the_process_that_runs() {
    if !has_login_session("a_real_service_is_a_helper_of_the_process_that_runs") {
        return;
    }
    let name = "com.apple.ColorSyncXPCAgent";
    // SAFETY: loads a system framework, whose services launchd then knows for
    // this process. Then the calls of the header, in its order: the handler
    // is set before the connection is resumed, and XPC copies it. An empty
    // message makes launchd start the service. The connection is kept.
    unsafe {
        let framework = c"/System/Library/Frameworks/ColorSync.framework/ColorSync";
        assert!(!libc::dlopen(framework.as_ptr(), libc::RTLD_NOW).is_null());
        let connection = xpc_connection_create(
            c"com.apple.ColorSyncXPCAgent".as_ptr(),
            std::ptr::null_mut(),
        );
        xpc_connection_set_event_handler(connection, &block2::RcBlock::new(|_event| ()));
        xpc_connection_resume(connection);
        let message = xpc_dictionary_create(std::ptr::null(), std::ptr::null(), 0);
        xpc_connection_send_message(connection, message);
        xpc_release(message);
    }
    let begin = Instant::now();
    let mut mac = Mac::new("app.mach9.test").unwrap();
    let (processes, pid) = loop {
        assert!(
            begin.elapsed() < Duration::from_secs(30),
            "no {name} in 30 s"
        );
        // It is xpcproxy until its exec.
        if let Some(pid) = service_pid(name)
            && mac.helper(pid).is_some()
        {
            break (mac.processes().unwrap(), pid);
        }
        thread::sleep(Duration::from_millis(50));
    };

    let find = |pid| processes.iter().find(|process| process.pid == pid).unwrap();
    let (service, own) = (find(pid), find(own_pid()));
    assert_eq!(service.coalition, own.coalition);
    let helper = service.helper.as_ref().expect("not taken for a helper");
    assert_eq!(helper.name, name);
    assert_ne!(helper.responsible, pid);
    let mut every = Fake::new([]);
    every.app = processes.iter().map(|process| process.coalition).collect();
    for sweeper in [Sweeper::Pump, Sweeper::Launcher] {
        let choice = choose(&processes, own_pid(), sweeper, &mut every).unwrap();
        assert!(!choice.leftovers.contains(service), "{sweeper:?}");
    }

    assert!(mac.kill(service).unwrap());
    let begin = Instant::now();
    while pid_version(pid) == Some(helper.version) {
        assert!(
            begin.elapsed() < Duration::from_secs(5),
            "the service still runs 5 s after the signal"
        );
        thread::sleep(Duration::from_millis(10));
    }
}

/// A process that has ended has no information, and is no error.
#[test]
fn an_ended_process_is_no_error() {
    let mut child = Command::new("/usr/bin/true").spawn().unwrap();
    let pid = libc::pid_t::try_from(child.id()).unwrap();
    child.wait().unwrap();
    assert!(
        pid_info::<CoalitionInfo>(pid, PROC_PIDCOALITIONINFO)
            .unwrap()
            .is_none()
    );
}

#[test]
fn a_missing_function_is_an_error() {
    assert!(symbol(c"mach9_no_such_function").is_err());
}
